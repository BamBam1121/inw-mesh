// When safe mode turns itself off (main.cpp): it never sleeps otherwise, and ran the
// cell flat. A cell that is nearly empty for a minute, or half an hour with nobody
// using it; never on USB power.
#pragma once
#include <stdint.h>

class SafeOff {
public:
  static constexpr uint32_t FLAT_FOR_MS = 60000;                  // a radio burst sagging the voltage is not flat
  static constexpr uint32_t IDLE_MS = 30UL * 60UL * 1000UL;
  enum Why { STAY, FLAT, IDLE };

  // Under 1.5 V there is no reading, or no cell.
  static bool flat(uint16_t mv, uint8_t percent) {
    return mv >= 1500 && (mv < 3300 || (percent <= 1 && mv < 3400));
  }

  void used(uint32_t now) { _usedAt = now; }

  Why tick(uint32_t now, bool isFlat, bool external) {
    if (external) { _usedAt = now; _low = false; return STAY; }
    if (!isFlat) _low = false;
    else if (!_low) { _low = true; _lowSince = now; }
    else if (now - _lowSince >= FLAT_FOR_MS) return FLAT;
    return now - _usedAt >= IDLE_MS ? IDLE : STAY;
  }

private:
  uint32_t _usedAt = 0, _lowSince = 0;
  bool _low = false;
};
