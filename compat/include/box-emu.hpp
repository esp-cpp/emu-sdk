// emu-sdk compat: the part of the firmwares' BoxEmu (esp-box-emu's
// box-emu.hpp, tab5-emu's alias of it) that the cores' port/ glue uses, on
// the emulator SDK's services, so the glue builds unchanged into a core file.
// Also the little of fmt those ports print with.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>

#include "emu/sdk.hpp"
#include "esp_attr.h" // (the firmware's BoxEmu brings these)
#include "esp_timer.h"
#include "fmt_print.hpp"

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
  /// (the firmware latches presses between polls; the SDK reports the
  /// buttons as they are, polled every frame)
  GamepadState gamepad_state_latched() const { return gamepad_state(); }

  bool is_muted() const { return emu::sdk::audio::muted(); }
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
    return emu::sdk::audio::play(reinterpret_cast<const int16_t *>(data), static_cast<uint32_t>(bytes / frame)) * frame;
  }

  uint8_t *frame_buffer0() const { return emu::sdk::video::frame_buffer(0); }
  uint8_t *frame_buffer1() const { return emu::sdk::video::frame_buffer(1); }
  void native_size(size_t width, size_t height, int pitch = -1) {
    emu::sdk::video::native_size(static_cast<uint32_t>(width), static_cast<uint32_t>(height), pitch);
  }
  void palette(const uint16_t *rgb565, size_t count = 256) {
    emu::sdk::video::palette(rgb565, rgb565 ? static_cast<uint32_t>(count) : 0);
  }
  bool frame_slot_free() const { return emu::sdk::video::frame_slot_free(); }
  bool frame_in_use(const void *frame) const { return emu::sdk::video::frame_in_use(frame); }
  void push_frame(const void *frame) { emu::sdk::video::push_frame(frame); }

  /// Unlocked mode: the firmware stops pacing the game (SDK 1.1)
  void unlocked(bool unlocked) { emu::sdk::host::unlocked(unlocked); }

  // the firmware's display-path counters (perf reports): not in the SDK
  uint32_t frames_dropped() const { return 0; }
  uint32_t frames_blitted() const { return 0; }
  uint32_t blit_cycles() const { return 0; }

private:
  uint32_t rate_ = 0; // (the core's statics start over with each load)
};
