// Whether Wi-Fi is wanted, and the one who makes the radio follow. Starting or stopping it takes
// up to a second, so that runs in a task (netwifi.cpp), and the switch can be pressed again
// meanwhile: whoever is at work goes on until the radio is as it was last asked to be.
#pragma once
#include <Arduino.h>

class WifiSwitch {
public:
  bool on() const { return _on; }
  bool busy() const { return _busy; }          // the radio is being started or stopped: hands off
  // True: whoever asked has to see to it, with work(). False: someone is at it, and will.
  bool set(bool on) {
    portENTER_CRITICAL(&_mux);
    _on = on;
    const bool mine = !_busy;
    _busy = true;
    portEXIT_CRITICAL(&_mux);
    return mine;
  }
  // Looking once more and being done are one step: a press between the two was lost, and the
  // radio stayed on with the switch off.
  template <typename Up, typename Down> void work(Up up, Down down) {
    for (;;) {
      const bool want = _on;
      if (want) up(); else down();
      portENTER_CRITICAL(&_mux);
      const bool done = want == _on;
      if (done) _busy = false;
      portEXIT_CRITICAL(&_mux);
      if (done) return;
    }
  }

private:
  portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
  volatile bool _on = false, _busy = false;
};
