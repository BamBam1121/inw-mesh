// A radio that hears nothing for hours. From here that is the same as a quiet mesh: what the
// chip says wrong about itself is put right within seconds (radioDeafWatch), and a chip that says
// everything is fine may well be right, so nothing is done to it. But the log gets one line
// a spell with what the chip said meanwhile, and one when it ends, so that a report of "it
// hears nothing" can be told from "there was nobody".
#pragma once
#include <stdint.h>

class QuietSpell {
public:
  static constexpr uint32_t LONG = 3UL * 3600000UL;
  enum What { NOTHING, QUIET, HEARD };
  // heard: how many packets so far, broken ones too.
  What step(uint32_t now, uint32_t heard) {
    if (heard != _heard || !_since) {
      const bool was = _told;
      _hours = (now - _since) / 3600000UL;
      _heard = heard; _since = now | 1; _told = false;
      return was ? HEARD : NOTHING;
    }
    if (_told || (int32_t)(now - _since) < (int32_t)LONG) return NOTHING;
    _told = true;
    return QUIET;
  }
  uint32_t hours() const { return _hours; }     // how long the one that just ended was
private:
  uint32_t _heard = 0, _since = 0, _hours = 0;
  bool _told = false;
};
