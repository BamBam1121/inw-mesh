// The wheel pressed on a screen that has something behind a long press (View::holds): what
// it does waits for the release, or for the time that makes it a hold.
#pragma once
#include "ui.h"

class WheelPress {
public:
  static constexpr uint32_t HOLD_MS = 450;
  enum Got : uint8_t { NOTHING, PRESS, HOLD };

  void down(View* on) { _on = on; _at = millis() | 1; }
  // Still held. The wheel moving under the finger that presses it is not a turn: it took the
  // highlight a row further, and the release then opened that one.
  bool waiting() const { return _at; }

  Got tick(bool held, bool asleep) {
    if (!_at) return NOTHING;
    if (nav.top() != _on || asleep) { _at = 0; return NOTHING; }
    if (!held) { _at = 0; return PRESS; }
    if ((int32_t)(millis() - _at) < (int32_t)HOLD_MS) return NOTHING;
    _at = 0;
    return HOLD;
  }

private:
  View* _on = nullptr;                         // compared, never followed
  uint32_t _at = 0;
};
