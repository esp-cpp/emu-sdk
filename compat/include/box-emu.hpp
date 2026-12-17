// emu-sdk compat: the part of the firmwares' BoxEmu (esp-box-emu's
// box-emu.hpp, tab5-emu's alias of it) that the cores' port/ glue uses, on
// the emulator SDK's services, so the glue builds unchanged into a core file.
// Also the little of fmt those ports print with.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <strings.h>

#include "emu/sdk.hpp"
#include "esp_attr.h" // (the firmware's BoxEmu brings these)
#include "esp_timer.h"
#include "format.hpp" // (espp's, or compat/espp-lite's)
#include "make_color.h" // (the firmwares' box-emu.hpp brings these too)
#include "pool_allocator.h"
#include "shared_memory.h"
#include "task.hpp"

#include "gamepad_state.hpp"

class BoxEmu {
public:
  static BoxEmu &get() {
    static BoxEmu box;
    return box;
  }

  GamepadState gamepad_state() const {
    // (the SDK's Button bits are GamepadState's, in the same order)
    GamepadState state;
    state.buttons = static_cast<uint16_t>(emu::sdk::input::buttons().bits & 0x3FFF);
    return state;
  }
  /// gamepad_state(), plus every button pressed since the last call (the
  /// firmware's latch: SDK 1.4's input::buttons_latched())
  GamepadState gamepad_state_latched() const {
    GamepadState s{};
    s.buttons = static_cast<uint16_t>(emu::sdk::input::buttons_latched().bits & 0x3FFF);
    return s;
  }

  // touch (1.5): the SDK reports a finger in the core's own frame, so
  // touch_pointer() is in frame pixels already and screen_to_frame() only
  // clamps (the firmwares' take screen coordinates)
  struct TouchPoint {
    uint8_t fingers{0}; ///< on the screen (2 or more: a right click)
    int x{0};
    int y{0};
  };
  TouchPoint touch_pointer(bool skip_gamepad = false) const {
    const auto t = emu::sdk::input::touch(skip_gamepad);
    return {t.fingers, t.x, t.y};
  }
  std::pair<int, int> screen_to_frame(int x, int y, int width, int height) const {
    return {x < 0 ? 0 : x >= width ? width - 1 : x, y < 0 ? 0 : y >= height ? height - 1 : y};
  }
  /// The buttons the touch gamepad holds (gamepad_state() has them too)
  GamepadState touch_gamepad_state() const {
    GamepadState s{};
    s.buttons = static_cast<uint16_t>(emu::sdk::input::touch_buttons().bits & 0x3FFF);
    return s;
  }
  // USB keyboard / mouse / sticks (1.8), as the Tab5's API has them
  /// The keys held: bit (usage & 7) of keys[usage >> 3] per USB HID usage
  struct KeyboardState {
    uint8_t keys[32];
  };
  KeyboardState keyboard_state() const {
    const auto k = emu::sdk::input::keyboard();
    KeyboardState s;
    memcpy(s.keys, k.keys, sizeof s.keys);
    return s;
  }
  struct MouseState {
    int dx{0}; ///< motion since the last take_mouse_motion()
    int dy{0};
    int wheel{0};
    uint8_t buttons{0}; ///< bit0 left, bit1 right, bit2 middle
  };
  /// Return and clear the motion since the last call; the buttons held now
  MouseState take_mouse_motion() {
    const auto m = emu::sdk::input::take_mouse();
    return {m.dx, m.dy, m.wheel, m.buttons};
  }
  bool usb_keyboard_present() const { return emu::sdk::input::devices() & emu::sdk::input::kKeyboard; }
  bool usb_mouse_present() const { return emu::sdk::input::devices() & emu::sdk::input::kMouse; }
  /// The gamepad's sticks, -32768..32767 (zeros without one)
  struct GamepadAxes {
    int16_t lx{0};
    int16_t ly{0};
    int16_t rx{0};
    int16_t ry{0};
  };
  GamepadAxes gamepad_axes() const {
    const auto a = emu::sdk::input::sticks();
    return {a.lx, a.ly, a.rx, a.ry};
  }

  /// Touch as a pointer only (a game's own menu) or with the touch gamepad
  struct TouchControls {
    enum class Mode { GAMEPAD, POINTER };
  };
  TouchControls::Mode touch_controls_mode() const { return touch_mode_; }
  void set_touch_controls_mode(TouchControls::Mode mode) {
    if (mode != touch_mode_) {
      touch_mode_ = mode;
      emu::sdk::input::touch_pointer_only(mode == TouchControls::Mode::POINTER);
    }
  }

  /// The player's sound off, or the core's own (mute(): a port silences
  /// itself while its own menu is up)
  bool is_muted() const { return muted_ || emu::sdk::audio::muted(); }
  /// (the firmware paces play_audio(): a port's own bound on its wait is moot)
  void audio_max_wait_ms(int) {}
  void mute(bool muted) { muted_ = muted; }
  void audio_sample_rate(int hz) {
    if (hz > 0) {
      rate_ = static_cast<uint32_t>(hz);
      emu::sdk::audio::sample_rate(rate_);
    }
  }
  /// The rate the core plays at: the one it set, else 48 kHz (the firmwares'
  /// own between games), which the firmware is then told too, so the two
  /// agree
  uint32_t audio_sample_rate() {
    if (!rate_) {
      audio_sample_rate(48000);
    }
    return rate_;
  }
  size_t play_audio(const uint8_t *data, size_t bytes) {
    constexpr size_t frame = 2 * sizeof(int16_t);
    if (muted_) {
      return bytes; // (dropped)
    }
    return emu::sdk::audio::play(reinterpret_cast<const int16_t *>(data), static_cast<uint32_t>(bytes / frame)) * frame;
  }

  /// The picture a frame buffer holds (the SDK's: video::kFrameBufferBytes
  /// of RGB565), which ports size their buffers by; not the board's panel
  static constexpr size_t lcd_width() { return 320; }
  static constexpr size_t lcd_height() { return emu::sdk::video::kFrameBufferBytes / 2 / 320; }

  /// The pixels a frame buffer holds (RGB565)
  static constexpr size_t FRAME_BUFFER_PIXELS = emu::sdk::video::kFrameBufferBytes / 2;
  uint8_t *frame_buffer0() const { return emu::sdk::video::frame_buffer(0); }
  uint8_t *frame_buffer1() const { return emu::sdk::video::frame_buffer(1); }
  void native_size(size_t width, size_t height, int pitch = -1) {
    emu::sdk::video::native_size(static_cast<uint32_t>(width), static_cast<uint32_t>(height), pitch);
  }
  void palette(const uint16_t *rgb565, size_t count = 256) {
    palette_ = rgb565;
    emu::sdk::video::palette(rgb565, rgb565 ? static_cast<uint32_t>(count) : 0);
  }
  /// The palette last set (null: RGB565 frames)
  const uint16_t *palette() const { return palette_; }
  bool frame_slot_free() const { return emu::sdk::video::frame_slot_free(); }
  bool frame_in_use(const void *frame) const { return emu::sdk::video::frame_in_use(frame); }
  /// Wait for the display to take a frame, up to `ms` (the SDK has no
  /// signal for it: a short sleep; callers poll frame_in_use())
  void wait_frame(uint32_t ms) { emu::sdk::timer::sleep_us(ms ? ms * 1000 : 1000); }
  void push_frame(const void *frame) { emu::sdk::video::push_frame(frame); }

  /// A haptic effect (SDK 1.2: the box's DRV2605; nothing on the Tab5)
  void play_haptic_effect(int effect) { emu::sdk::input::haptic(static_cast<uint32_t>(effect)); }

  /// Unlocked mode: the firmware stops pacing the game (SDK 1.1)
  void unlocked(bool unlocked) { emu::sdk::host::unlocked(unlocked); }

  /// The game the firmware starts (the core's start() hands it over): for
  /// romdata()
  void launch(const emu::sdk::LaunchInfo &game) {
    scratch_ = nullptr;
    scratch_size_ = 0;
    if (game.size >= offsetof(emu::sdk::LaunchInfo, scratch_size) + sizeof(game.scratch_size)) {
      scratch_ = game.scratch;
      scratch_size_ = game.scratch_size;
    }
  }
  /// The firmwares' big buffer for game files, which the ports that read
  /// their own files (MSX, Doom) keep a memory pool in: the firmware's
  /// scratch block (SDK 1.2), else kRomData bytes of the SDK's scratch pool
  /// (freed with it, shared_mem_clear())
  static constexpr size_t kRomData = 4 * 1024 * 1024;
  uint8_t *romdata() {
    if (!scratch_ || scratch_size_ < kRomData) {
      scratch_ = static_cast<uint8_t *>(shared_malloc(kRomData));
      scratch_size_ = scratch_ ? kRomData : 0;
    }
    return scratch_;
  }

  // the firmware's display-path counters (perf reports): not in the SDK
  uint32_t frames_dropped() const { return 0; }
  uint32_t frames_blitted() const { return 0; }
  uint32_t blit_cycles() const { return 0; }

private:
  uint32_t rate_ = 0; // (the core's statics start over with each load)
  bool muted_ = false;
  const uint16_t *palette_ = nullptr;
  TouchControls::Mode touch_mode_ = TouchControls::Mode::GAMEPAD;
  uint8_t *scratch_ = nullptr;
  size_t scratch_size_ = 0;
};
