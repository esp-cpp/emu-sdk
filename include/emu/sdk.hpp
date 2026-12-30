#pragma once
// The emulator SDK's API: what a game core (a separately built file on the SD
// card, see README.md) and the firmware that runs it agree on.
//
// Two directions:
// - The core implements emu::sdk::Core and describes itself with a CoreInfo;
//   the firmware calls it through them.
// - The firmware implements the services below (video::, audio::, ...); the
//   core calls them. They are resolved by name when the core is loaded, so a
//   firmware that lacks one refuses the core with that name.
//
// Rules that keep a core file working on firmware built later (README.md,
// "ABI rules"):
// - Everything is in the inline namespace v1, which is part of every mangled
//   name. A later major version adds namespace v2 next to it.
// - Within v1, only add: new functions, new virtual functions at the end of
//   Core, new fields at the end of the size-prefixed structs. Never change or
//   remove anything, never reorder.
// - No firmware type crosses the boundary: fixed-width integers, enums with a
//   fixed underlying type and explicit values, structs whose layout is pinned
//   by static_asserts, pointers + sizes. No std::string / std::vector /
//   std::function, no exceptions, no RTTI.
// - Inline code here may only call the functions declared here.
// - Whoever allocates frees.

#include <cstdarg>
#include <cstddef>
#include <cstdint>

#define EMU_SDK_VERSION_MAJOR 1
#define EMU_SDK_VERSION_MINOR 14

namespace emu::sdk {
inline namespace v1 {

inline constexpr uint16_t kVersionMajor = EMU_SDK_VERSION_MAJOR;
inline constexpr uint16_t kVersionMinor = EMU_SDK_VERSION_MINOR;
/// (major << 16) | minor, as CoreInfo and host::version() carry it
inline constexpr uint32_t kVersion = (uint32_t{kVersionMajor} << 16) | kVersionMinor;

// ---------------------------------------------------------------------------
// Values that cross the boundary (layouts frozen within v1)
// ---------------------------------------------------------------------------

enum class Status : int32_t {
  Ok = 0,
  Error = 1,       ///< anything else (the core logged why)
  NoMemory = 2,
  NotFound = 3,    ///< a file the game needs
  Unsupported = 4, ///< the game needs something this core cannot do
};

/// Controller buttons, as bits of Buttons::bits (the values are the ABI)
enum class Button : uint32_t {
  A = 1u << 0,
  B = 1u << 1,
  X = 1u << 2,
  Y = 1u << 3,
  Select = 1u << 4,
  Start = 1u << 5,
  Up = 1u << 6,
  Down = 1u << 7,
  Left = 1u << 8,
  Right = 1u << 9,
  L = 1u << 10,  ///< left shoulder (a pad's L1 or L2)
  R = 1u << 11,  ///< right shoulder
  L2 = 1u << 12, ///< left trigger on its own (L is set too)
  R2 = 1u << 13, ///< right trigger on its own (R is set too)
};

struct Buttons {
  uint32_t bits;
  constexpr bool operator[](Button b) const { return (bits & static_cast<uint32_t>(b)) != 0; }
};
static_assert(sizeof(Buttons) == 4);

/// What the firmware tells the core about the game it starts. The firmware
/// fills `size` with sizeof(LaunchInfo) as it was built; fields are only ever
/// appended, and a core reads the ones its SDK version has.
struct LaunchInfo {
  uint32_t size;
  const char *rom_path;    ///< the game's file on the SD card
  const uint8_t *rom_data; ///< the file in memory (the firmware's), or null
  uint32_t rom_size;       ///< its bytes (0 with no rom_data)
  // -- 1.2 --
  /// A big block of the firmware's memory (its buffer for game files) the
  /// core may use while the game runs, when the firmware did not read the
  /// game into it: cores that read their own files (MSX disks, Doom's WAD)
  /// keep their memory pool there. Null (0 bytes) otherwise. The firmware
  /// takes it back when the game ends.
  uint8_t *scratch;
  uint32_t scratch_size;
  // -- 1.9 --
  /// The firmware's folder for the files a game keeps of its own (a memory
  /// card, battery RAM), e.g. "/sdcard/saves": a core names its files there
  /// as the firmware does (a PlayStation game's memory card:
  /// "<save_dir>/<the game's folder>_card1.mcd"). Null from an older firmware
  /// (size).
  const char *save_dir;
};
static_assert(sizeof(LaunchInfo) == 28 && offsetof(LaunchInfo, rom_size) == 12 && offsetof(LaunchInfo, scratch) == 16 &&
              offsetof(LaunchInfo, save_dir) == 24);

/// A picture in RGB565 (native endian), for screenshots and the pause menu
struct Frame {
  const uint16_t *pixels; ///< null: no picture
  uint16_t width;
  uint16_t height;
  uint32_t stride; ///< pixels from one row to the next
};
static_assert(sizeof(Frame) == 12 && offsetof(Frame, stride) == 8);

namespace settings {
/// What a setting's value is
enum class Kind : uint32_t {
  Choice = 0, ///< one of `choices`: the value is its index
  Toggle = 1, ///< off (0) or on (1)
  Number = 2, ///< min..max in steps of `step`
};
/// One of the core's settings (CoreInfo::settings), which the player changes
/// in the firmware's menu while a game runs. The firmware keeps the player's
/// value on the SD card for the core (by `key`) and hands it to the core:
/// settings::value(), and Core::settings_changed() when the player changed
/// one. -- 1.1 --
struct Setting {
  const char *key;   ///< what the value is saved under: keep it across versions, e.g. "cpu_clock"
  const char *label; ///< what the player reads, e.g. "68000 clock"
  Kind kind;
  int32_t default_value;
  int32_t min, max, step;     ///< Number
  const char *const *choices; ///< Choice: the values' names, e.g. {"Normal", "125%"}
  uint32_t choice_count;
};
static_assert(sizeof(Setting) == 36 && offsetof(Setting, choice_count) == 32);
} // namespace settings

/// RGB565 (native endian), the format of the frames and palettes the
/// firmware takes
constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// ---------------------------------------------------------------------------
// The core: implemented by the core, called by the firmware
// ---------------------------------------------------------------------------

/// One running game. The firmware calls it from one task (the one that runs
/// the game), in this order: start(), then run() / reset() / save_state() /
/// load_state() / frame() / paused() as the player plays, then stop().
///
/// Virtual functions are only ever appended (each says the minor version
/// that added it); the firmware calls one added after 1.0 only for a core
/// whose CoreInfo::sdk_version has it.
class Core {
public:
  // -- 1.0 --
  /// Start the game; anything but Ok and the firmware shows the launch error
  /// (the core has undone what it started: stop() only follows an Ok)
  virtual Status start(const LaunchInfo &game) noexcept = 0;
  /// Run one frame (or one turn of the game's main loop); pace itself
  virtual void run() noexcept = 0;
  virtual void reset() noexcept = 0;
  /// Write / read a save state (the firmware picks the file)
  virtual bool save_state(const char *path) noexcept = 0;
  virtual bool load_state(const char *path) noexcept = 0;
  /// The current picture (valid until the next run())
  virtual Frame frame() noexcept = 0;
  /// The pause menu opens (true) / closes (false)
  virtual void paused(bool paused) noexcept = 0;
  /// The game ends: stop every task, free everything. Afterwards the
  /// firmware unloads the core's code and data.
  virtual void stop() noexcept = 0;
  // -- 1.1 --
  /// The player changed one or more of the core's settings
  /// (CoreInfo::settings): read them again (settings::value()). Called
  /// before paused(false).
  virtual void settings_changed() noexcept {}
  // -- 1.13 --
  /// Why the save_state() or load_state() that just returned false did, as a
  /// sentence or two for the player (the core's memory, until the next call).
  /// Null: the firmware says it in general words.
  virtual const char *state_error() noexcept { return nullptr; }

protected:
  ~Core() = default; // the core owns it; the firmware never deletes it
};

/// What the core is. Returned by the core's entry point (EMU_SDK_CORE below);
/// `size` first, fields only ever appended.
struct CoreInfo {
  uint32_t size;        ///< sizeof(CoreInfo) as the core was built
  uint32_t sdk_version; ///< kVersion the core was built against
  const char *name;     ///< e.g. "nes"
  const char *version;  ///< the core's own version
  const char *save_extension; ///< appended to the save state's name, e.g. "_nes.sav"
  uint16_t display_width;     ///< the picture size the display settings scale
  uint16_t display_height;
  Core *core;
  // -- 1.1 --
  /// The core's settings for the player (static storage; null: none)
  const ::emu::sdk::settings::Setting *settings; // (qualified: the member is named settings too)
  uint32_t setting_count;
  // -- 1.6 --
  /// The scratch block the core wants (LaunchInfo::scratch, for a core whose
  /// game the firmware does not read), in bytes; 0: the firmware's default
  /// (4 MB). The firmware gives what it can: LaunchInfo::scratch_size says.
  uint32_t scratch_bytes;
  // -- 1.7 --
  /// Which settings are the game's own (bit i: settings[i]): the firmware
  /// keeps a value per game for them (one the player never chose for a game:
  /// the default). The others are the core's, for every game.
  uint32_t per_game_settings;
};
static_assert(sizeof(CoreInfo) == 44 && offsetof(CoreInfo, core) == 24 && offsetof(CoreInfo, settings) == 28 &&
              offsetof(CoreInfo, scratch_bytes) == 36 && offsetof(CoreInfo, per_game_settings) == 40);

// ---------------------------------------------------------------------------
// Firmware services: implemented by the firmware, called by the core
// ---------------------------------------------------------------------------

namespace video {
/// Two frame buffers the firmware owns, kFrameBufferBytes each, for the core
/// to draw into and push_frame() alternately
inline constexpr uint32_t kFrameBufferBytes = 320 * 240 * 2;
uint8_t *frame_buffer(uint32_t index) noexcept;
/// The size of the frames the core pushes; pitch in pixels (-1: the width)
void native_size(uint32_t width, uint32_t height, int32_t pitch) noexcept;
/// RGB565 palette for 8-bit frames (null: frames are RGB565). The firmware
/// reads it while frames are shown: keep it until stop() or the next call.
void palette(const uint16_t *rgb565, uint32_t count) noexcept;
/// Show a frame (kept until the next push); drops it if the display is
/// still busy with the previous one
void push_frame(const void *frame) noexcept;
/// True if a frame pushed now replaces nothing (skip drawing otherwise)
bool frame_slot_free() noexcept;
/// True while the display still reads `frame`
bool frame_in_use(const void *frame) noexcept;
// -- 1.9 --
/// Fill a rectangle of an RGB565 image with `color` on the board's 2D engine
/// (the P4's PPA), and wait for it: false if the board has none, or can't
/// for this image (fill it with the CPU then). `base`: memory from
/// memory::alloc() (not the core's own .bss); `stride` (pixels) and `rows`
/// the image's; the rectangle inside it.
bool fill16(void *base, uint32_t stride, uint32_t rows, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
            uint16_t color) noexcept;
// -- 1.11 --
/// The screen's size (landscape, pixels): the space touch layouts are in
/// (input::set_touch_layout())
struct Screen {
  uint16_t width;
  uint16_t height;
};
static_assert(sizeof(Screen) == 4);
Screen screen() noexcept;
/// The picture size the player's display setting scales from
/// (CoreInfo::display_width / height until then): for a core whose frames
/// change shape (a game's menus in 4:3, its play in 16:9)
void display_size(uint32_t width, uint32_t height) noexcept;
/// An 8-bit layer drawn over the frames, larger than them (a HUD at the
/// screen's resolution over a smaller 3D view): with the frames' palette,
/// index 0 transparent; only over 8-bit frames. 0 x 0: none (the default).
/// pitch in pixels (-1: the width).
void overlay_size(uint32_t width, uint32_t height, int32_t pitch) noexcept;
/// push_frame() with the overlay: only its rows row_begin..row_end-1 may
/// have anything to show (the others are not read). Both are kept until the
/// next push. A firmware without overlays shows the frame alone.
void push_frame_overlay(const void *frame, const void *overlay, uint32_t row_begin, uint32_t row_end) noexcept;
/// Wait until the display is done with every frame pushed (at most
/// timeout_us): false on the timeout
bool wait_frame(uint32_t timeout_us) noexcept;
} // namespace video

namespace audio {
/// The rate of the samples play() gets (the firmware resamples)
void sample_rate(uint32_t hz) noexcept;
/// Queue interleaved 16-bit stereo; returns the frames (sample pairs) queued
uint32_t play(const int16_t *stereo, uint32_t frames) noexcept;
// -- 1.1 --
/// True while the player has the sound off (a core may skip making it)
bool muted() noexcept;
} // namespace audio

namespace input {
/// Every controller and the touch gamepad, merged
Buttons buttons() noexcept;
// -- 1.2 --
/// Play a haptic effect: the board's (esp-box-emu's DRV2605 library effect
/// number, 1-123); nothing on a board without haptics
void haptic(uint32_t effect) noexcept;
// -- 1.4 --
/// buttons(), plus every button pressed since the last call: a tap shorter
/// than the core's polling (a PICO-8 cart polls once per 30 fps frame)
/// still counts. (The firmware latches presses where its inputs arrive.)
Buttons buttons_latched() noexcept;
// -- 1.5 --
/// A finger on the touch screen, used as a pointer
struct Touch {
  uint8_t fingers; ///< on the screen (0: none; 2 or more: a right click, for games that want one)
  uint8_t reserved;
  int16_t x; ///< where, in the core's frame (video::native_size()), clamped to it
  int16_t y;
};
static_assert(sizeof(Touch) == 6);
/// The finger to use as a pointer (fingers 0: none, or a board without a
/// touch screen); skip_gamepad: one that is not on the touch gamepad's
/// controls
Touch touch(bool skip_gamepad) noexcept;
/// The buttons the touch gamepad holds now (buttons() has them too): a core
/// whose own menu takes touch as a pointer drops them
Buttons touch_buttons() noexcept;
/// Touch only points while true (no touch gamepad: a game's own menu takes
/// the finger); false: the touch gamepad's controls too. False again when
/// the game ends.
void touch_pointer_only(bool on) noexcept;
// -- 1.8 --
/// What is plugged in now (Device bits; 0 on a board without USB host)
enum Device : uint32_t {
  kKeyboard = 1u << 0, ///< a USB keyboard: keyboard()
  kMouse = 1u << 1,    ///< a USB mouse: take_mouse()
  kSticks = 1u << 2,   ///< a gamepad with analog sticks: sticks()
};
uint32_t devices() noexcept;
/// The keys held: bit (usage & 7) of keys[usage >> 3] for each USB HID usage
/// ID (0x04 'a' ... 0x65, the modifiers at 0xE0-0xE7); every keyboard merged
struct Keyboard {
  uint8_t keys[32];
};
static_assert(sizeof(Keyboard) == 32);
Keyboard keyboard() noexcept;
/// A mouse's motion since the last take_mouse() (counts; every mouse merged)
/// and the buttons held now
struct Mouse {
  int16_t dx;
  int16_t dy;
  int16_t wheel;   ///< detents, positive away from the player
  uint8_t buttons; ///< bit 0 left, 1 right, 2 middle
  uint8_t reserved;
};
static_assert(sizeof(Mouse) == 8);
/// The motion is taken: the next call has only what came after
Mouse take_mouse() noexcept;
/// The analog sticks, -32768..32767 (0: centered, and without a gamepad)
struct Sticks {
  int16_t lx; ///< left stick, positive right
  int16_t ly; ///< positive down
  int16_t rx; ///< right stick
  int16_t ry;
};
static_assert(sizeof(Sticks) == 8);
Sticks sticks() noexcept;
// -- 1.11 --
/// The USB gamepads' own buttons: buttons() without the touch controls'
/// and without the keys a keyboard holds as buttons (a core that reads the
/// keyboard itself would get those twice)
Buttons pad_buttons() noexcept;
/// More of the USB gamepad than its buttons
struct Pad {
  uint8_t flags; ///< PadFlag bits
  /// its d-pad alone, with kHat (bit 0 up, 1 down, 2 left, 3 right): buttons()'
  /// directions carry the left stick too
  uint8_t hat;
  /// the shoulder buttons alone (bit 0 L1, bit 1 R1): buttons()' L / R are
  /// a shoulder or a trigger
  uint8_t shoulders;
  uint8_t reserved;
};
static_assert(sizeof(Pad) == 4);
enum PadFlag : uint8_t {
  kHat = 1u << 0,      ///< the d-pad is a hat switch, apart from the left stick
  kTriggers = 1u << 1, ///< it has L2 / R2 of its own (seen pressed since it was plugged in)
};
Pad pad() noexcept;

/// Touch controls of the core's own, which the firmware draws and tracks
/// (TouchMode::Custom): sticks and round buttons, in the screen's pixels
/// (video::screen()). The firmware shows them while no USB gamepad or
/// keyboard is plugged in.
struct TouchStick {
  int16_t x0, y0, x1, y1; ///< the region a finger starts the stick in (it centres where it lands)
  int16_t radius;         ///< full deflection this far out
  int16_t rest_x, rest_y; ///< where the idle stick is drawn
  uint8_t role;           ///< TouchRole
  uint8_t reserved;
  const char *label; ///< drawn on the idle stick (null: none)
};
static_assert(sizeof(TouchStick) == 20 || sizeof(void *) != 4);
enum TouchRole : uint8_t {
  kStickOther = 0,
  kStickMove = 1, ///< scaled by the player's move sensitivity (full deflection with less travel)
  kStickLook = 2, ///< not scaled: the core scales its turning by touch_look_percent()
};
/// TouchButton::action of the button that opens the pause menu
inline constexpr int8_t kTouchMenu = -2;
struct TouchButton {
  int16_t x, y; ///< centre
  int16_t r;    ///< radius
  int16_t hit_r; ///< a finger this close takes it (the nearest button wins); 0: r * 1.15
  int8_t action; ///< kTouchMenu, or -1: the core's (touch_controls())
  uint8_t reserved[3];
  /// UTF-8 text in the firmware's font (LVGL's symbols on the Tab5), or a
  /// shape: "#circle", "#cross", "#triangle", "#square"
  const char *label;
};
static_assert(sizeof(TouchButton) == 16 || sizeof(void *) != 4);
struct TouchLayout {
  uint32_t size; ///< sizeof(TouchLayout)
  uint8_t num_sticks;  ///< up to 2
  uint8_t num_buttons; ///< up to 16
  uint16_t reserved;
  TouchStick sticks[2];
  TouchButton buttons[16];
};
static_assert(sizeof(TouchLayout) == 304 || sizeof(void *) != 4);
/// What touch does
enum class TouchMode : uint32_t {
  Gamepad = 0, ///< the firmware's touch gamepad (the default; touch_pointer_only(false))
  Custom = 1,  ///< the core's layout (set_touch_layout()), read with touch_controls()
  Pointer = 2, ///< only a pointer (touch(); touch_pointer_only(true))
};
/// The core's layout for TouchMode::Custom. The firmware copies it, not its
/// labels: keep those until stop(). Gone when the game ends.
void set_touch_layout(const TouchLayout &layout) noexcept;
/// Gamepad again when the game ends
void set_touch_mode(TouchMode mode) noexcept;
/// What the fingers on the core's layout do
struct TouchControls {
  struct Stick {
    uint8_t active; ///< a finger holds it
    uint8_t reserved;
    int16_t x, y; ///< its deflection, -32767..32767 (+x right, +y down)
  } sticks[2];
  uint32_t buttons; ///< bit i: buttons[i] held
};
static_assert(sizeof(TouchControls) == 16);
TouchControls touch_controls() noexcept;
/// The player's touch look sensitivity, percent (100: as laid out)
uint32_t touch_look_percent() noexcept;
} // namespace input

namespace timer {
/// Microseconds since boot
int64_t now_us() noexcept;
/// Wait at least `us`: from the scheduler's tick (1 ms) up the CPU is given
/// away (rounded up to ticks), below it the wait is busy
void sleep_us(uint32_t us) noexcept;
} // namespace timer

namespace memory {
enum class Kind : uint32_t {
  Any = 0,      ///< PSRAM first
  Psram = 1,
  Internal = 2, ///< fast, scarce (the fast internal RAM; PSRAM when it is full, the RTC / LP SRAM last)
  Dma = 3,      ///< internal, DMA-capable
};
/// `align` 0: the allocator's (at least 4)
void *alloc(size_t bytes, Kind kind, size_t align) noexcept;
void free(void *p) noexcept;
/// The emulator scratch pool: zeroed allocations (PSRAM), all freed
/// together by pool_clear() (call it in stop())
void *pool_alloc(size_t bytes) noexcept;
void pool_clear() noexcept;
size_t pool_used() noexcept;
// -- 1.1 --
/// The bytes of a kind free now, and the largest block of them (the most
/// one alloc() can get); Kind::Any: PSRAM and internal together
size_t free_bytes(Kind kind) noexcept;
size_t largest_free(Kind kind) noexcept;
// -- 1.11 --
/// The bytes a block from alloc() (or the C library's malloc) can hold
size_t block_size(void *p) noexcept;
// -- 1.6 --
/// Memory for code the core writes and then runs (a recompiler's), at the
/// same address for both, aligned to `align`; free it with free(). Null
/// where the firmware cannot run such code (the ESP32-S3, where code memory
/// has another address for writing; a firmware with memory protection on).
void *alloc_code(size_t bytes, size_t align) noexcept;
/// After writing code: make the CPUs run what was written there (the data
/// cache written back, the range dropped from the instruction caches)
void sync_code(const void *code, size_t bytes) noexcept;
// -- 1.8 --
/// A heap of the core's own over a block the core owns (a game's arena,
/// given back whole when the game ends): the firmware's allocator (ESP-IDF's
/// multi_heap, TLSF), locked: any of the core's tasks may use it
struct Arena;
/// Null if the block is too small (the allocator keeps its records in it), or
/// the core has a few arenas already (8; arena_destroy() frees one)
Arena *arena_create(void *block, size_t bytes) noexcept;
/// The arena is done with (its allocations with it); the block is the core's
void arena_destroy(Arena *arena) noexcept;
/// `align`: 0 for the allocator's own (8)
void *arena_alloc(Arena *arena, size_t bytes, size_t align) noexcept;
void *arena_realloc(Arena *arena, void *p, size_t bytes) noexcept;
void arena_free(Arena *arena, void *p) noexcept;
/// What `p` (from this arena) can hold
size_t arena_size(Arena *arena, void *p) noexcept;
struct ArenaInfo {
  uint32_t free_bytes;
  uint32_t largest_free;
  uint32_t minimum_free; ///< the least free there has been
  uint32_t allocated_bytes;
  uint32_t allocated_blocks;
};
static_assert(sizeof(ArenaInfo) == 20);
ArenaInfo arena_info(Arena *arena) noexcept;
// -- 1.12 --
/// The bytes free in an arena: arena_info()'s free_bytes without its walk of
/// every block (that takes the arena's lock for as long as the walk; this is
/// cheap enough to call every frame)
size_t arena_free_bytes(Arena *arena) noexcept;
// -- 1.14 --
/// Shows a block of PSRAM (the core's scratch block, one from alloc()) at an
/// address of the core's choice as well, for a game whose pointers only work
/// at certain ones: until unmap(), or the core goes. The address, the block
/// and `bytes` are multiples of 64 KB. While it is there, use the block at
/// that address only (the caches do not know that both are the same memory),
/// and unmap() it before free().
/// Files: not straight into it. The SD card's driver does not know the address
/// as PSRAM, and would have its DMA read and write there. So read() and
/// write(), and fread() and fwrite() of more than a FILE's buffer holds, go
/// through memory from alloc(). (The same goes for a core's own variables on
/// the ESP32-S3.)
/// One block at a time, from one task: a former one goes, if this one can be.
/// False where the board cannot: the address is taken, or the chip has no such
/// second view (only the ESP32-S3 has, at 0x3C000000 to 0x3DFFFFFF, outside of
/// what the firmware and the core window use: 0x3D000000 to 0x3D3FFFFF is free
/// with 8 MB of PSRAM and a firmware of less than 8 MB).
bool map_at(void *address, void *block, size_t bytes) noexcept;
void unmap() noexcept;
} // namespace memory

namespace stats {
/// One frame took `us` (the firmware's fps / frame-time statistics). Call it
/// once for every frame the core runs: the firmware counts frames by it.
void frame_time(uint64_t us) noexcept;
void reset() noexcept;
} // namespace stats

namespace console {
enum class Level : uint32_t { Error = 1, Warn = 2, Info = 3, Debug = 4 };
/// printf-style, one line (no newline needed)
void print(Level level, const char *fmt, ...) noexcept __attribute__((format(printf, 2, 3)));
void vprint(Level level, const char *fmt, va_list args) noexcept;
} // namespace console

namespace host {
/// The SDK version the firmware implements ((major << 16) | minor)
uint32_t version() noexcept;
/// Stop with a message (the firmware's crash handling: backtrace, core dump)
[[noreturn]] void panic(const char *why) noexcept;
/// The firmware's stdin / stdout / stderr (0, 1, 2) as FILE* (opaque: only
/// for the C library functions the firmware exports); the core runtime
/// sets the core's own stdin / stdout / stderr from it
void *std_stream(int fd) noexcept;
// -- 1.1 --
/// The core runs unlocked (true): as fast as it can, e.g. while the player
/// fast-forwards; or at its console's own rate again (false). Meanwhile the
/// firmware stops pacing it (it does not wait for room for audio). Back to
/// false when the game ends.
void unlocked(bool unlocked) noexcept;
// -- 1.4 --
/// The game ended on its own (a PICO-8 cart that ran to its end, a game's
/// own quit): the firmware stops it (stop()) and goes back to its game list.
/// Returns at once; from any of the core's tasks.
void end_game() noexcept;
// -- 1.9 --
/// The loaded core file's image CRC-32 (its header's): one build of the core
/// told apart from another (what a save state of its statics may need)
uint32_t core_id() noexcept;
} // namespace host

// -- 1.1 --
namespace settings {
/// The value of the core's setting `index` (into CoreInfo::settings): the
/// player's, or its default. 0 for an index it does not have.
int32_t value(uint32_t index) noexcept;
} // namespace settings

namespace task {
/// A task the core started (opaque)
struct Task;
using Entry = void (*)(void *arg);
/// Start entry(arg) in a task of its own: `stack_bytes` of stack (internal
/// RAM), `priority` relative to the calling task's (0: the same, 1: above
/// it, -1: below it), on CPU `cpu` (0 or 1 on the two-core chips; -1:
/// either). Null if it could not. The task ends when entry returns: join()
/// every task before stop() returns (the firmware deletes any left, with a
/// message, before it unloads the core).
Task *start(const char *name, Entry entry, void *arg, uint32_t stack_bytes, int32_t priority, int32_t cpu) noexcept;
/// Wait until the task's entry has returned, then free it
void join(Task *task) noexcept;
/// Let the other ready tasks of the same priority run
void yield() noexcept;
/// The CPU the caller runs on (0 or 1)
int32_t cpu() noexcept;
// -- 1.3 --
/// start() with the stack in `stack`'s memory: Kind::Psram for a big stack
/// (an interpreter's), Kind::Internal (start()'s) for a fast one
Task *start(const char *name, Entry entry, void *arg, uint32_t stack_bytes, int32_t priority, int32_t cpu,
            memory::Kind stack) noexcept;
/// Stop a task where it is, and let it go on (a game that pauses its
/// threads); nothing for a task that ended. 1.9: the calling task too (it
/// waits for another's resume())
void suspend(Task *task) noexcept;
void resume(Task *task) noexcept;
/// Delete a task wherever it is, and free it (one that is stuck: a cart's
/// interpreter that does not return); what it held stays as it was
void kill(Task *task) noexcept;
// -- 1.9 --
/// The task's FreeRTOS handle (a TaskHandle_t; null for none): for the
/// firmware's calls that look at a task (pcTaskGetName, eTaskGetState, ...)
void *native_handle(Task *task) noexcept;
/// What a task's control block takes at most (FreeRTOS's StaticTask_t)
inline constexpr uint32_t kTaskControlBytes = 512;
/// start() on memory of the core's own, as FreeRTOS's static tasks: its stack
/// (`stack_bytes` at `stack`: memory::alloc()'s, PSRAM or internal RAM; not
/// the core's own .bss, which FreeRTOS does not take) and its control block
/// (`tcb`, kTaskControlBytes: from 1.10 a firmware puts it in internal RAM
/// of its own when `tcb` is not there, e.g. a core's .bss), for a port that
/// saves and restores its tasks' stacks (save states). Null if it could not
/// (the stack's memory refused). join() or kill() it before the memory goes.
Task *start_static(const char *name, Entry entry, void *arg, void *stack, uint32_t stack_bytes, void *tcb,
                   int32_t priority, int32_t cpu) noexcept;
/// Threads (1.3): std::thread, std::mutex, std::condition_variable and the
/// pthread_* calls under them are the firmware's POSIX threads (abi/libc.abi),
/// so C++ code (espp's Task, Timer, Logger: compat/) runs in a core as it
/// does in a firmware. The firmware keeps track of a core's threads: join
/// (or detach) each before stop() returns; one left running is deleted, with
/// a message, before the core is unloaded.
struct ThreadConfig {
  uint32_t size;        ///< sizeof(ThreadConfig)
  const char *name;     ///< (null: "pthread")
  uint32_t stack_bytes; ///< (0: the firmware's default, 3 KB)
  /// The FreeRTOS priority, as the firmwares' own ports give theirs (0: the
  /// firmware's default, 5), within the firmware's range. (task::start()'s is
  /// relative instead: these are what threading code written for the
  /// firmwares, espp's Task, already carries.)
  int32_t priority;
  int32_t cpu;         ///< 0 or 1; -1: either
  memory::Kind stack;  ///< Kind::Psram: a big stack; else the fast internal RAM
};
/// What the calling task's threads get from now on (ESP-IDF's
/// esp_pthread_set_cfg(), which compat/esp_pthread.h maps here); false if
/// `config` is not valid. Null: the firmware's defaults again.
bool thread_config(const ThreadConfig *config) noexcept;
} // namespace task

namespace sync {
/// A counting semaphore (opaque)
struct Semaphore;
/// No limit for take()
inline constexpr uint32_t kForever = UINT32_MAX;
/// Up to `max` counts (1: a binary semaphore), `initial` of them given. Null
/// if it could not. The firmware frees any left when the game ends.
Semaphore *semaphore(uint32_t max, uint32_t initial) noexcept;
void give(Semaphore *s) noexcept;
/// Take a count, waiting up to `timeout_us` (kForever: as long as it takes);
/// true if taken
bool take(Semaphore *s, uint32_t timeout_us) noexcept;
void destroy(Semaphore *s) noexcept;
// -- 1.3 --
/// A recursive mutex (opaque): the task that holds it may lock it again
/// (and unlocks it as often); a higher-priority task waiting for it lends the
/// holder its priority
struct Mutex;
/// Null if it could not. The firmware frees any left when the game ends.
Mutex *mutex() noexcept;
/// Lock it, waiting up to `timeout_us` (kForever: as long as it takes); true
/// if locked
bool lock(Mutex *m, uint32_t timeout_us) noexcept;
void unlock(Mutex *m) noexcept;
void destroy(Mutex *m) noexcept;
// -- 1.9 --
/// A spinlock for a few instructions (ESP-IDF's portMUX_TYPE, which it is
/// laid out as): critical_enter() turns the calling CPU's interrupts off and
/// takes it, critical_exit() gives it back. Hold it briefly; recursive.
struct Spinlock {
  uint32_t owner; ///< kSpinlockFree, or who holds it
  uint32_t count;
};
inline constexpr Spinlock kSpinlockFree = {0xB33FFFFFu, 0};
void critical_enter(Spinlock *lock) noexcept;
void critical_exit(Spinlock *lock) noexcept;
// -- 1.10 --
/// What a semaphore holds now (a waiting-free look: a spin that polls it)
uint32_t count(Semaphore *s) noexcept;
} // namespace sync

} // namespace v1
} // namespace emu::sdk

/// The core's entry point: `EMU_SDK_CORE(info)` in one source file of the
/// core, with `info` a CoreInfo (static storage). The core runtime calls it
/// after the core's static constructors.
#define EMU_SDK_CORE(info)                                                                                             \
  extern "C" const ::emu::sdk::CoreInfo *emu_sdk_core_info(void) { return &(info); }
