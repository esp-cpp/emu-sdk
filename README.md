# emu-sdk

Game cores as separately built files. A core (NES, Game Boy, ...) is built once, against this SDK. The result is one
file, `<core>.core`, which goes on the SD card. It runs on any firmware that implements the SDK's version, whatever
else changed in that firmware since.

Without the SDK, a core is linked into the firmware (esp-box-emu, tab5-emu). Its code calls the rest of the firmware
at that link's addresses, so every firmware build needs its own copy of every core.

| | |
|---|---|
| `include/emu/sdk.hpp` | The API: what a core implements (`emu::sdk::Core`) and the firmware services it calls (video, audio, input, timer, memory, stats, console, host, tasks, semaphores, settings) |
| `include/emu/fast.h` | Placing a core's hot code and data in internal RAM |
| `include/emu/core_file.h` | The core file's format |
| `abi/emu.abi`, `abi/libc.abi` | Everything a core may import from the firmware: the API's services (mangled names) and the C library functions that need the firmware's state |
| `core/` | Linked into every core: the runtime (`crt.cpp`), the target's linker script and, on the ESP32-S3, a `longjmp` (below) |
| `cmake/emu_core.cmake`, `cmake/toolchain-<target>.cmake` | Building a core: a plain CMake project, no ESP-IDF |
| `tools/mkcore.py` | Links a core, generates its import stubs, writes the core file |
| `host/`, `include/emu/loader.hpp`, `include/emu/core_settings.hpp`, `include/emu/core_types.hpp` | The firmware side (this repo as an ESP-IDF component): loading and starting a core file, the services that are the same on every firmware, a core's settings, which core plays which files |
| `cmake/emu_host.cmake`, `tools/gen_exports.py`, `tools/core_symbols.py` | The firmware's export table, and building the cores it ships |
| `tools/abi.py` | Keeps `abi/emu.abi` in step with `sdk.hpp` |

## How it works

**Loading.** A core is linked at the target's *core window*: a fixed virtual address range that no firmware uses.
- **ESP32-P4:** `0x4A000000`, 16 MB, above the 32 MB of PSRAM the heap maps.
- **ESP32-S3:** MMU pages 320-383, 4 MB. An S3 MMU page serves the instruction bus and the data bus alike, so the
  window has two views. The code runs at `0x43400000`, and the data is linked at the data bus's view of the same pages
  (`0x3D400000` + its offset, `core/esp32s3.ld`).

To load a core, the firmware does this:
1. It reads the core's image into heap pages (PSRAM, 64 KB-aligned): one block if the heap has one that large, else
   several, for the blocks that stay after other games cut the PSRAM up. On the P4 the pages reach a whole MB of the
   window: the P4 fetches ahead of branches it has not resolved, into the rest of the MB a core's code is in, and a fetch
   from an unmapped page is an MSPI error ESP-IDF aborts for.
2. It maps the pages at the window, where they follow each other, and zeroes the core's `.bss` there.
3. It resolves the core's imports by name against its export table.
4. It calls the core's entry point, which runs the core's static constructors and returns its `CoreInfo`.

When the game ends, the firmware unmaps the pages and gives them back to the heap. The core's addresses never depend on
the firmware's link, and the core holds no memory while it isn't running.

**Imports.** A core calls the firmware through *import stubs*, three instructions each. A stub loads the address the
loader wrote into the import's slot, then jumps to it (on Xtensa it uses `a9`, which the callee's `entry` overwrites
anyway). `mkcore.py` generates them:
- **Firmware imports:** everything the core calls that `abi/*.abi` lists. These are the SDK's services, plus the C
  library functions that need the firmware's state: the heap, files and stdio, `errno`, time, and the functions with
  thread-local state in picolibc (`rand`, `strtok`, ...).
- **Linked into the core:** everything else, from the toolchain's own libraries. That covers string and memory
  functions, math, `qsort`, libstdc++'s containers and libgcc.
- **`longjmp` on the ESP32-S3:** ESP-IDF's version (`core/longjmp_esp32s3.c`), not the library's, which another task
  must not interrupt in one place: the registers of a function that is over were then written to wherever its stack
  pointer was. ESP-IDF puts it into every firmware for that reason.
- **Nothing else:** anything that neither the firmware exports nor the libraries provide is a build error that names
  it.

A firmware that lacks an import refuses the core and names the missing function. The firmware's export table
references every symbol in `abi/*.abi`, so a firmware that doesn't implement one of them fails to link.

**Fast sections (1.1).** A core runs from PSRAM through the cache. Code and data that the cache can't hold well, such
as a renderer's inner loops and the tables it reads for every pixel, run faster from internal RAM, like a firmware's
`IRAM_ATTR` functions and `.bss`. A core marks them in one of two ways:
- single functions and variables: `EMU_SDK_FAST_CODE`, `EMU_SDK_FAST_DATA` or `EMU_SDK_FAST_BSS`
  (`include/emu/fast.h`);
- whole sources: `emu_sdk_add_core(... FAST_CODE_SOURCES ... FAST_DATA_SOURCES ...)`;
- functions by their names, for sources that are not the port's own: `FAST_CODE_FUNCTIONS`.

The firmware's internal RAM is whatever its heap has free, at an address no link can know. So the fast sections are
linked at placeholder addresses (`core/<target>.ld`), and the link keeps its relocations (`--emit-relocs`). From them,
`mkcore.py` writes a record for every reference to or from a fast section. Each record says where the reference is and
whether it is absolute or pc-relative (a RISC-V `lui` / `auipc`, a 32-bit address). `mkcore.py` checks every record
against the linked bytes, and a reference it can't adjust fails the build and says where it is. An example is a near
jump between the image and fast code.

At load, the loader handles the fast sections as follows:
- **Placement:** they go in fast internal RAM, not the RTC / LP SRAM, data first. The loader keeps a reserve of that
  RAM free for the firmware (`loader::set_internal_reserve()`, 16 KB by default).
- **Fallback:** what doesn't fit goes after `.bss` in the core window, so a core runs everywhere, only slower.
- **Relocation:** the loader adds the distance each section moved to every recorded reference. RISC-V moves are
  multiples of 4 KB, so only the `lui` / `auipc` of a pair changes.
- **Caches:** on the ESP32-P4, internal RAM goes through the L1 cache, so the loader writes the code back and
  invalidates it before it runs.
- **Unloading:** the memory goes back to the heap with the rest of the core.

Fast code needs internal RAM that is writable and executable, so it runs there only with ESP-IDF's memory protection off
(`CONFIG_ESP_SYSTEM_MEMPROT=n`). With protection on, it stays in PSRAM and the fast data still moves.

**1.2.** `LaunchInfo::scratch` / `scratch_size`: the firmware's big buffer for game files (4 MB), handed to a core
whose game the firmware didn't read into it. Cores that read their own files (MSX disks, Doom's WAD) keep their memory
pool there. `input::haptic(effect)` plays a haptic effect on a board that has a motor.

**1.3: threads, and espp in cores.**
- **Tasks:** `task::start()` can put a task's stack in PSRAM (a big one, for an interpreter); `task::suspend()`,
  `resume()` and `kill()`; `sync::mutex()` is a recursive mutex.
- **C++ threading:** `std::thread`, `std::mutex`, `std::condition_variable` and `std::call_once` work in a core.
  libstdc++ builds them on POSIX threads, and the firmware exports its own (ESP-IDF's, `abi/libc.abi`).
  `task::thread_config()` sets a thread's name, stack (size; PSRAM or internal RAM), FreeRTOS priority and CPU, as
  ESP-IDF's `esp_pthread_set_cfg()` does.
- **The firmware cleans up after a core** (`host/threads.cpp`): when the game ends it ends or frees what the core left:
  - threads still running (deleted, with a message), and finished ones never joined;
  - thread-specific keys, whose destructors are the core's code;
  - mutexes and condition variables (`std::mutex` never destroys its own, and before 1.6 a core's static destructors never ran);
  - priorities the core changed on the game's task.
- **espp in a core:** `emu_sdk_add_core(... ESPP task timer logger)` builds those espp components into the core, with
  what they need (`base_component`, `logger`, `format`), so code written for the firmwares uses espp's own `Task`,
  `Timer` and `Logger`.
  - **Where espp comes from:** `EMU_SDK_ESPP_DIR`, either espp's `components/` folder or a project's
    `managed_components/`. A firmware's build passes its own.
  - **What they build on:** `compat/`'s ESP-IDF headers (`esp_pthread.h`, `esp_task_wdt.h`, `esp_log_timestamp.h`,
    FreeRTOS's task calls).
  - **fmt:** it builds without `std::locale` (`{:L}`) and without throwing `std::system_error`
    (`compat/espp/fmt_config.h`). Either would link half of libstdc++.
  - **Not available:** `HighResolutionTimer` (it needs `esp_timer`'s callback timers) and `std::error_code`'s
    categories.

**1.4.** `input::buttons_latched()`: the buttons, plus every press since the last call, so a tap shorter than the
core's polling still counts (the firmwares latch presses where their inputs arrive). `host::end_game()`: the game
ended on its own (a PICO-8 cart that ran to its end), and the firmware goes back to its game list; it learns of it
from `loader::game_ended()`.

**1.5.** Touch: `input::touch()` is a finger to use as a pointer, in the core's own frame (optionally one that isn't
on the touch gamepad's controls); `input::touch_buttons()` is what the touch gamepad holds; `input::touch_pointer_only()`
turns the touch gamepad off while a game's own menu takes the finger. The touch gamepad's layout is the firmware's
choice. The core runtime's `operator new` / `delete` are weak, so a core may replace them.

**1.6.** `memory::alloc_code()` / `sync_code()`: memory for code a core writes and then runs (a recompiler's),
where the firmware can run it (the ESP32-P4 with memory protection off; null elsewhere). `CoreInfo::scratch_bytes`: the
scratch block a core wants, when it wants more than the default 4 MB (the firmware gives what it can). And a core's
static destructors and atexit handlers run when it is unloaded, after `stop()`, as a program's do at exit: before,
memory a static object held (from the firmware's heap) stayed taken for good.

**1.14.** `memory::map_at()` / `unmap()`: a block of PSRAM at an address of the core's choice as well, for a game whose
pointers only work at certain ones (The Phantom Menace on the ESP32-S3: its 2 MB of RAM at a multiple of 2 MB, in the
first 4 of 16). And ESP32-S3 cores get a `longjmp` that another task may interrupt: one that uses it (PICO-8's Lua does)
should be built again. A core built with 1.14 needs a firmware with SDK 1.14.

**1.13.** `Core::state_error()`: why a save state was refused, in words for the player (the firmware shows them; a core
that has none gets general ones). A core built with it needs a firmware with SDK 1.13.

**1.12.** `memory::arena_free_bytes()`: an arena's free bytes without `arena_info()`'s walk of every block. Compat's
`multi_heap_free_size()` uses it: Jedi Knight asks every frame, and the walk, under the arena's lock, took 4% of its
frame rate. libgcc's double-precision and 64-bit division helpers (`__adddf3`, `__divdi3`, ...) are the firmware's
(on the ESP32-P4, rvfplib's in its ROM), not the libgcc a core would link.

**1.11.** For Jedi Knight's port. Touch controls of a core's own: `input::set_touch_layout()` (up to two sticks and
sixteen round buttons, in the screen's pixels: `video::screen()`), `set_touch_mode()` (the firmware's touch gamepad,
the core's layout, or a pointer only) and `touch_controls()` (the sticks' deflections, the buttons held), with the
player's `touch_look_percent()`; the USB gamepad's own buttons (`input::pad_buttons()`) and more of it
(`input::pad()`: its d-pad alone when it is a hat switch, its shoulders alone, whether it has triggers). Video:
`video::display_size()` (the shape the player's display setting scales, for frames that change it: 4:3 menus, 16:9
play), an 8-bit overlay larger than the frames (`overlay_size()`, `push_frame_overlay()`: a HUD at the screen's
resolution over a smaller 3D view) and `wait_frame()`. `memory::block_size()` (compat's
`heap_caps_get_allocated_size()`; `MALLOC_CAP_CACHE_ALIGNED`). The core runtime gets the C locale only
(`setlocale()`, `localeconv()`), `scandir()` / `alphasort()` over the firmware's `opendir()`, and a weak
`std::random_device` stand-in, so that a `std::runtime_error` (a JSON library's) no longer pulls in libc's
thread-local errno.

**1.10.** `sync::count()`: what a semaphore holds, without taking it (compat's `uxSemaphoreGetCount()`), for a
task that spins on one before it sleeps on it. And `emu_sdk_ship_cores()` passes a core's project the settings the
firmware's build gives it in `EMU_SDK_CORE_ARGS_<name>` (The Phantom Menace's: the disc image it is recompiled from).
`task::start_static()` takes a control block in the core's own memory too (a `StaticTask_t` in its .bss): FreeRTOS
only takes internal RAM, so the firmware uses a block of its own for it.

**1.9.** For ports written with FreeRTOS's and ESP-IDF's calls (the PlayStation games, Jedi Knight): compat's
FreeRTOS tasks (`xTaskCreate*` with or without caps or a static stack, `vTaskDelete`, `vTaskSuspend` / `vTaskResume`,
`vTaskDelayUntil`, notifications, `eTaskGetState`, `xTaskGetHandle`; a task is an SDK task with its FreeRTOS handle,
`task::native_handle()`), queues, mutex holders, `portENTER_CRITICAL` (the SDK's `sync::critical_enter()` on a
`sync::Spinlock`, laid out as ESP-IDF's `portMUX_TYPE`), `esp_timer` timers (a task each), `esp_app_get_description()`
(its `app_elf_sha256` from the core file's CRC, `host::core_id()`). `task::suspend()` takes the calling task too.
`video::fill16()`: a rectangle of an RGB565 image filled on the board's 2D engine (the P4's PPA). `LaunchInfo::save_dir`:
the firmware's folder for a game's own files (a memory card). A core may have 16 tasks (8 before) and 32 semaphores.

**1.8.** Input from a board's USB host: `input::devices()` (what is plugged in: `kKeyboard`, `kMouse`, `kSticks`),
`input::keyboard()` (the keys held, a bitmap over USB HID usage IDs), `input::take_mouse()` (the motion since the last
call, and the buttons held) and `input::sticks()` (a gamepad's analog sticks). A firmware without them reports nothing
plugged in. Arenas: `memory::arena_create()` over a block of the core's own, then `arena_alloc()`, `arena_realloc()`,
`arena_free()`, `arena_size()`, `arena_info()` and `arena_destroy()` (the firmware's allocator, ESP-IDF's multi_heap,
locked for every task of the core; compat: `<multi_heap.h>` on them). compat: the Tab5's `keyboard_state()`, `take_mouse_motion()`, `usb_keyboard_present()`,
`usb_mouse_present()` and `gamepad_axes()`. Build: `emu_sdk_add_core(... REDEFINE_SYMS <file>)` renames symbols
(`objcopy --redefine-syms`) in the core's own objects, never in the SDK's: a port whose `malloc` and `new` go to its own
allocator (ScummVM's PSRAM arena) keeps compat's and the runtime's on the firmware's.

**1.7.** `CoreInfo::per_game_settings`: which of a core's settings are each game's own (bit `i`: `settings[i]`). The
firmware keeps a value per game for them, in the same file as `key@game=value` (`core_settings::open()` takes the game's
name); a game the player never set gets the default.

**compat/ (porting the firmwares' cores).** Each built-in core's `port/` glue is written against the firmwares' `BoxEmu`,
their `statistics`, `shared_memory` and `pool_allocator` components, espp's `Task`, and a few ESP-IDF and FreeRTOS calls.
`compat/` implements those, and FreeRTOS's semaphores and mutexes (`freertos/semphr.h`), on the SDK's services, so
the glue builds into a core file unchanged:
`emu_sdk_add_core(... COMPAT)`. It also defines `ESP_PLATFORM`, which the glue picks its ESP code paths by. Without
`ESPP`, `compat/espp-lite` stands in for the little of espp's `Task` and `fmt::print` the ports use.

**Settings (1.1).** A core lists its options in `CoreInfo::settings`. Each setting has a key, a label, and a kind:
one of several choices, a toggle, or a number in a range. The firmware shows them in its pause menu while a game runs,
and keeps the player's values in a file per core (`include/emu/core_settings.hpp`). The core reads a value with
`settings::value(index)`. When the player changes one, the firmware calls `Core::settings_changed()` before
`paused(false)`.

## ABI rules

The API is C++ and versioned: `EMU_SDK_VERSION_MAJOR.MINOR`, with everything in the inline namespace
`emu::sdk::v1`. The namespace is part of every mangled name, so a later `v2` can be exported next to `v1`.

**What keeps a core file working on later firmware:**
- **Append only within a major version:** add new functions, new virtual functions at the end of `Core`, and new
  fields at the end of the size-prefixed structs (`LaunchInfo`, `CoreInfo`). Never change, remove or reorder anything.
  `tools/abi.py` refuses a symbol that disappeared.
- **No firmware type crosses the boundary:**
  - Use fixed-width integers, and enums with a fixed underlying type and explicit values.
  - Structs have their layout pinned by `static_assert`s.
  - Pass pointers plus sizes.
  - Don't use `std::string`, `std::vector` or `std::function`, exceptions or RTTI.
- **No inline firmware code:** inline code in `sdk.hpp` may only call `sdk.hpp`'s own functions. A core compiled with
  a firmware's header code, such as an inline singleton accessor or an inline destructor, would freeze that code into
  the core.
- **Whoever allocates frees.**
- **Version checks at load:** the core file records the SDK version it was built against. The loader refuses another
  major version, or a newer minor version than the firmware implements. The firmware calls a virtual function added
  after 1.0 only for a core whose `CoreInfo::sdk_version` includes it.
- **Pinned toolchain:** cores build with the firmware's toolchain major version (GCC 15, picolibc). The C library's
  types (`FILE`, `struct stat`, `time_t`), libstdc++ and the mangled names come from it. On ESP's GCC, `uint32_t` is
  `unsigned long`.
- **Per chip:** a line of `abi/*.abi` tagged `@<chip>` is only for that chip. A few mangled names differ between chips
  (a `va_list` is a pointer on RISC-V and a struct on Xtensa), and on the S3 atomics are library calls (the firmware's,
  as its compare-and-swap does not work on PSRAM). `tools/abi.py` checks one chip's compiler at a time: run it for
  each.

**Firmware changes that break a core file:**

| Caught at load (the loader names the missing function) | Not caught: the core misbehaves |
|---|---|
| Removing or renaming a service, or changing its parameters | Changing a service's return type (not part of the mangled name) |
| | Changing an `sdk.hpp` struct's layout or an enum's values |
| | Inserting or reordering virtual functions in `Core` |
| | Changing what a service means: pixel or audio format, buffer lifetimes, which task calls what, units |
| | Changing the core window's address or size, or the memory a core may use |
| | A toolchain major version, or flags that change the ABI (float ABI, enum size) |

**Firmware changes that are safe:** anything inside the firmware, including its own classes, headers, layout,
components and toolchain minor versions. Adding new services is also safe.

## Building a core

```cmake
cmake_minimum_required(VERSION 3.20)
project(nes-core C CXX ASM)
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")
emu_sdk_add_core(nes
  VERSION "${version}"
  SOURCES ...
  INCLUDE_DIRS ...
  OPTIONS ...)
```

```sh
cmake -S . -B build -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
cmake --build build    # build/nes.core, nes.elf (symbols), nes.map, nes.imports.txt
```

For the ESP32-S3, use `cmake/toolchain-esp32s3.cmake` (`xtensa-esp32s3-elf-gcc`). A core file runs on one chip: its
header names it, and the loader refuses another.

**The same sources give the same core file**, byte for byte, in every folder and on every computer (with the same
toolchain). Save states that hold a core's memory as it is (the PlayStation games') depend on it: they load only in the
very core that wrote them (`host::core_id()`, the image's CRC, which the build prints).
- **Names of source files:** `__FILE__` starts from the firmware's project folder (`EMU_SDK_SOURCE_ROOT`; on its own,
  from the folder above the core's project), not from the computer's root. `mkcore.py` warns of a core that names a
  folder of the computer all the same. The `.elf`'s debug information keeps the full names.
- **The version:** `VERSION` goes into the core file's header, outside the image. A core that gives its version in
  `CoreInfo::version` too has another image after every commit, even one that only changes its README: leave it empty
  there if its save states depend on the image.
- **Date and time:** leave `__DATE__` and `__TIME__` out.

The core implements `emu::sdk::Core`, describes itself with a `CoreInfo`, and names it with `EMU_SDK_CORE(info)`.
It calls the firmware through `emu::sdk::*` and the C library. The toolchain is ESP-IDF's (`riscv32-esp-elf-gcc` on
the `PATH`, or `EMU_SDK_TOOLCHAIN_DIR`).

## In a firmware

This repo is an ESP-IDF component. It has the loader, and the services that are the same on every ESP-IDF
firmware (`host/services.cpp`):
- timer, memory allocation, console, and `host` (except `unlocked`);
- tasks, semaphores and mutexes; the loader deletes any a core leaves behind before it unmaps the core;
- POSIX threads (1.3, `host/threads.cpp`): ESP-IDF's, with the wrappers that track what a core leaves;
- the atomics cores call (`host/atomics.c`, from flash);
- `settings::value()`, from the store `include/emu/core_settings.hpp` keeps for the loaded core.

They are weak symbols, so a firmware may define its own. The firmware also does the following:
1. It implements its board's services: `video`, `audio`, `input`, `stats`, `memory::pool_*` and `host::unlocked`
   (e.g. tab5-emu's `main/sdk_host.cpp`).
2. In that component's `CMakeLists.txt`, it adds the export table:
   `include(<emu-sdk>/cmake/emu_host.cmake)` and `emu_sdk_host_exports(${COMPONENT_LIB})`.
3. It loads a core with `emu::sdk::loader::load(path, ...)` and drives the `Core` it returns (e.g. tab5-emu's
   `main/sdk_cart.hpp`).
4. It opens the core's settings (`core_settings::open(info, path)`) and shows them in its menu. It closes them before
   it unloads the core, because their labels are the core's.

**Which core plays which file** is a table, `cores.csv` (`include/emu/core_types.hpp`):

```
[consoles]
# key, name, short name
genesis, Sega Genesis, Genesis

[files]
# file, core, console, options
.md, genesis, genesis, load
```

`CoreTypes` puts the firmware's own table and the player's, on the SD card, together. The card's lines come first, so a
new core needs its core file and a line there, and no new firmware. `find()` says for a game's file which core plays it,
the console to list it under, and whether the firmware reads the file for it (`load`).

A firmware that ships cores builds them with itself: after `project()` in its `CMakeLists.txt`,
`emu_sdk_ship_cores(OUTPUT files CORES nes <the core's project> ...)` (`cmake/emu_host.cmake`):
- builds each project as an external project, with the toolchain file of the build's target;
- gives the firmware's link each file's size (`emu_sdk_core_size_<name>`) and CRC (`emu_sdk_core_crc_<name>`, so the
  firmware's ELF changes whenever a core it ships does).

Where the files go on the card is the firmware's choice: tab5-emu and esp-box-emu ship them with their other core files.

## Tests

- **Without a board:** `tools/run_tests.py` (with ESP-IDF's toolchains on the `PATH`) runs, for each chip:
  - the ABI check;
  - the export table;
  - the self-test core, built and its header checked (`--espp <espp's components/>` builds espp's `Task`, `Timer`
    and `Logger` into it, and checks them on the board);
  - the self-test core once more, from a copy of the SDK in another folder: the same file;
  - cores that must not build: one calling a firmware function outside the ABI, one with a thread-local variable.

  And once, with this machine's own compiler: `test/core_types`, what `cores.csv` says of which file.

  CI (`.github/workflows/test.yml`) runs it on every pull request, and keeps the self-test core files as an artifact.
- **On a board:** `test/selftest` is a core that calls every service and every kind of import a core can make,
  and checks the results from inside the core: heap, stdio and files, `errno`, time, the C library's per-thread
  state, atomics on the core's memory, static constructors and guards, libstdc++. Put `selftest.core` in place
  of a core file the firmware loads, for example `nes.core`, and start a game of that console. The console shows
  a line per check and `selftest: N checks, M failed`, which also go to `emu_sdk_selftest.txt` next to the game
  (a console over USB may drop lines; delete the file afterwards). The screen shows green stripes if every check
  passed, red if one failed. It also prints a line for each call the firmware makes into it: pause menu, reset, save
  and load states, stop.
