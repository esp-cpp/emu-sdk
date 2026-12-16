# emu-sdk

Game cores as separately built files. A core (NES, Game Boy, ...) is built once, against this SDK. The result is one
file, `<core>.core`, which goes on the SD card. It runs on any firmware that implements the SDK's version, whatever
else changed in that firmware since.

Without the SDK, a core is linked into the firmware (esp-box-emu, tab5-emu). Its code calls the rest of the firmware
at that link's addresses, so every firmware build needs its own copy of every core.

| | |
|---|---|
| `include/emu/sdk.hpp` | The API: what a core implements (`emu::sdk::Core`) and the firmware services it calls (video, audio, input, timer, memory, stats, console, host) |
| `include/emu/core_file.h` | The core file's format |
| `abi/emu.abi`, `abi/libc.abi` | Everything a core may import from the firmware: the API's services (mangled names) and the C library functions that need the firmware's state |
| `core/` | Linked into every core: the runtime (`crt.cpp`) and the target's linker script |
| `cmake/emu_core.cmake`, `cmake/toolchain-<target>.cmake` | Building a core: a plain CMake project, no ESP-IDF |
| `tools/mkcore.py` | Links a core, generates its import stubs, writes the core file |
| `host/loader.cpp`, `include/emu/loader.hpp` | The firmware side: loading and starting a core file (this repo as an ESP-IDF component) |
| `cmake/emu_host.cmake`, `tools/gen_exports.py` | The firmware's export table |
| `tools/abi.py` | Keeps `abi/emu.abi` in step with `sdk.hpp` |

## How it works

**Loading.** A core is linked at the target's *core window*: a fixed virtual address range that no firmware uses
(ESP32-P4: `0x4A000000`, above the 32 MB of PSRAM the heap maps). To load a core, the firmware does this:
1. It reads the core's image into heap pages (PSRAM, 64 KB-aligned) and zeroes its `.bss`.
2. It resolves the core's imports by name against its export table.
3. It maps the pages at the window and calls the core's entry point. The entry point runs the core's static
   constructors and returns its `CoreInfo`.

When the game ends, the firmware unmaps the pages and gives them back to the heap. The core's addresses never depend on
the firmware's link, and the core holds no memory while it isn't running.

**Imports.** A core calls the firmware through *import stubs*, three instructions each. A stub loads the address the
loader wrote into the import's slot, then jumps to it. `mkcore.py` generates them:
- **Firmware imports:** everything the core calls that `abi/*.abi` lists. These are the SDK's services, plus the C
  library functions that need the firmware's state: the heap, files and stdio, `errno`, time, and the functions with
  thread-local state in picolibc (`rand`, `strtok`, ...).
- **Linked into the core:** everything else, from the toolchain's own libraries. That covers string and memory
  functions, math, `qsort`, libstdc++'s containers and libgcc.
- **Nothing else:** anything that neither the firmware exports nor the libraries provide is a build error that names
  it.

A firmware that lacks an import refuses the core and names the missing function. The firmware's export table
references every symbol in `abi/*.abi`, so a firmware that doesn't implement one of them fails to link.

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

The core implements `emu::sdk::Core`, describes itself with a `CoreInfo`, and names it with `EMU_SDK_CORE(info)`.
It calls the firmware through `emu::sdk::*` and the C library. The toolchain is ESP-IDF's (`riscv32-esp-elf-gcc` on
the `PATH`, or `EMU_SDK_TOOLCHAIN_DIR`).

## In a firmware

This repo is an ESP-IDF component (the loader). The firmware also does the following:
1. It implements the services of `sdk.hpp` (e.g. tab5-emu's `main/sdk_host.cpp`).
2. In that component's `CMakeLists.txt`, it adds the export table:
   `include(<emu-sdk>/cmake/emu_host.cmake)` and `emu_sdk_host_exports(${COMPONENT_LIB})`.
3. It loads a core with `emu::sdk::loader::load(path, ...)` and drives the `Core` it returns (e.g. tab5-emu's
   `main/sdk_cart.hpp`).

A firmware that ships cores can build them with itself: after `project()` in its `CMakeLists.txt`,
`emu_sdk_build_core(nes SOURCE_DIR <the core's project> OUTPUT nes_core_file)` (`cmake/emu_host.cmake`) builds that
project as an external project, with the toolchain file of the build's target. Where the files go on the card is the
firmware's choice: tab5-emu ships them with its other core files.
