// Wi-Fi that says connected while nothing gets through: a weak extender, or an access point
// that has forgotten us. Switching Wi-Fi off and on cured it, by joining the better access
// point. Here every request of the firmware's own says how it went; after a few in a row
// without any answer netwifi.cpp scans and joins the strongest one it knows.
// A site or the internet being down looks the same from here, so the pauses between two such
// tries grow: 5 minutes, 10, 20, ... 4 hours, until something has answered for a while.
#pragma once
#include <Arduino.h>

class WifiHeal {
public:
  static constexpr uint8_t FAILS = 3;
  static constexpr uint32_t FIRST = 5UL * 60000UL, LAST = 4UL * 3600000UL;

  // From the tasks that talk to the network, any of them.
  void begin() { __sync_add_and_fetch(&_using, 1); }
  void end() { __sync_sub_and_fetch(&_using, 1); }
  void answered() { _fails = 0; _heard = true; }
  void silent() { if (_fails < 200) __sync_add_and_fetch(&_fails, 1); }
  bool inUse() const { return _using > 0; }     // bytes are moving, or may be: leave the radio alone

  // From the loop.
  bool due(uint32_t now) {
    if (_heard) {                               // it works; the pauses are forgotten once it goes on working
      _heard = false;
      if (_times && now - _at >= FIRST) _times = 0;
    }
    return _fails >= FAILS && !inUse() && (!_times || now - _at >= pause());
  }
  void healing(uint32_t now) { _at = now; _fails = 0; if (_times < 20) _times++; }
  void fresh() { _fails = 0; }                  // joined anew: what failed before says nothing
  uint8_t times() const { return _times; }      // tries since it last worked
  uint32_t pause() const {
    uint32_t p = FIRST;
    for (uint8_t i = 1; i < _times && p < LAST; i++) p *= 2;
    return p < LAST ? p : LAST;
  }

  // Which of the access points a scan found to join. The strongest one known; but if that is
  // where we are and coming back to it hasn't helped, another one that can be heard well enough.
  struct Seen { bool known, here; int rssi; };
  static int choose(const Seen* s, int n, bool again) {
    int best = -1, other = -1;
    for (int i = 0; i < n; i++) {
      if (!s[i].known) continue;
      if (best < 0 || s[i].rssi > s[best].rssi) best = i;
      if (!s[i].here && (other < 0 || s[i].rssi > s[other].rssi)) other = i;
    }
    return again && best >= 0 && s[best].here && other >= 0 && s[other].rssi >= -85 ? other : best;
  }

private:
  volatile int _using = 0;
  volatile uint8_t _fails = 0;
  volatile bool _heard = false;
  uint8_t _times = 0;
  uint32_t _at = 0;
};
