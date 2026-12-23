// The keyboard for the simulator. The M9 runs its real driver: the key controller it
// talks to is simulated on the I2C bus (sim/overlay/Wire.h). The T-Deck's is only
// present; typed keys come from sim_main.
#pragma once
#ifdef INW_M9
#include "../../src/m9/keyboard.h"
#else
#include <stdint.h>
#include "board_pins.h"

enum : uint8_t {
    KEY_IDX_BACKSPACE = 29,
    KEY_IDX_NONE      = 0xFF,
};

struct KeyEvent {
    bool    pressed;
    uint8_t index;
    char    ch;
};

class TwoWire;
class Keyboard {
public:
    bool begin(TwoWire&) { return true; }
    bool read(KeyEvent&) { return false; }
    uint8_t lastKey() const { return last; }
    bool symbolHeld() const { return false; }
    void forGame() {}
    bool down(char c) const { for (const char* h = held; *h; h++) if (*h == c) return true; return false; }
    bool tellsHeld() const { return tells; }
    const char* held = "";          // keys that are down, put there by a test
    bool tells = false;
    bool capsOn() const { return false; }
    bool ok() const { return true; }
    void setBacklight(uint8_t) {}
    uint8_t last = 0;
};
#endif
