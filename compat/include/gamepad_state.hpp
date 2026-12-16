// emu-sdk compat: the firmwares' GamepadState (tab5-emu's, which esp-box-emu's
// is a part of): the buttons as bits, in the SDK's Button order
#pragma once

#include <cstdint>

struct GamepadState {
  enum class Button {
    ANY = -1,
    A = 0,
    B = 1,
    X = 2,
    Y = 3,
    SELECT = 4,
    START = 5,
    UP = 6,
    DOWN = 7,
    LEFT = 8,
    RIGHT = 9,
    L = 10,
    R = 11,
    L2 = 12,
    R2 = 13
  };

  union {
    struct {
      int a : 1;
      int b : 1;
      int x : 1;
      int y : 1;
      int select : 1;
      int start : 1;
      int up : 1;
      int down : 1;
      int left : 1;
      int right : 1;
      int l : 1;  ///< left shoulder (or trigger)
      int r : 1;  ///< right shoulder (or trigger)
      int l2 : 1; ///< left trigger on its own (l is set too)
      int r2 : 1; ///< right trigger on its own (r is set too)
    };
    uint16_t buttons{0};
  };

  bool is_pressed(Button button) const {
    if (button == Button::ANY) {
      return buttons != 0;
    }
    const int bit = static_cast<int>(button);
    return bit >= 0 && bit < 14 && (buttons >> bit) & 1;
  }

  bool operator==(const GamepadState &other) const { return buttons == other.buttons; }
  bool operator!=(const GamepadState &other) const { return !(*this == other); }
};
