// TCA8418 4x10 key matrix. Keymap and modifier codes match LilyGo's factory
// firmware. The orange key held gives digits and symbols; Caps is a toggle.
// No arrows or Esc, so the wheel navigates and Backspace means back.

#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "board_pins.h"

// Key indices are row * 10 + col, matching the map below.
enum : uint8_t {
    KEY_IDX_ALT       = 20,
    KEY_IDX_B         = 25,   // orange button + B is LilyGo's backlight chord
    KEY_IDX_CAPS      = 28,
    KEY_IDX_BACKSPACE = 29,
    KEY_IDX_SPACE     = 30,   // doubles as the symbol modifier
};

struct KeyEvent {
    bool    pressed;
    uint8_t index;            // row * 10 + col
    char    ch;               // 0 for keys with no character (modifiers, blanks)
};

class Keyboard {
public:
    static constexpr uint8_t ADDR = ADDR_TCA8418_KB;

    bool begin(TwoWire& w = Wire) {
        _w = &w;
        // Claim the matrix pins: rows on GPIO1, columns split across GPIO2 and 3.
        if (!_write(REG_KP_GPIO1, (uint8_t)((1u << KB_MATRIX_ROWS) - 1))) return false;
        _write(REG_KP_GPIO2, 0xFF);                        // columns 0-7
        _write(REG_KP_GPIO3, (uint8_t)((1u << (KB_MATRIX_COLS - 8)) - 1));
        _write(REG_CFG, CFG_KE_IEN);
        _write(REG_INT_STAT, 0x0F);                        // write 1 to clear
        _ok = true;
        _misses = 0; _checkedAt = millis();
        return true;
    }

    // Pops one event from the chip's FIFO. Returns false when it is empty.
    // Not there at the start, or silent for half a second: looked for once a second, as each
    // time costs a stuck bus's time limit. One that has started over meanwhile answers as
    // before but watches no keys, so its set-up is looked at every two seconds.
    // A key event is waiting (nothing taken off the queue).
    bool pending() { return _ok && (_read(REG_KEY_LCK_EC) & 0x0F) != 0; }
    bool read(KeyEvent& ev) {
        const uint32_t now = millis();
        if (!_ok) {
            if (!_w || now - _checkedAt < 1000) return false;
            _checkedAt = now;
            if (!begin(*_w)) return false;
        } else if (now - _checkedAt >= 2000) {
            _checkedAt = now;
            const uint8_t rows = _read(REG_KP_GPIO1);
            if (!_misses && rows != (uint8_t)((1u << KB_MATRIX_ROWS) - 1)) { _letGo(); begin(*_w); }
        }
        const uint8_t waiting = _read(REG_KEY_LCK_EC) & 0x0F;
        if (_misses >= 8 && now - _missedAt >= 500) { _ok = false; _checkedAt = now; _letGo(); return false; }
        if (!waiting) return false;
        if (waiting >= FIFO) _down = 0;                    // full: a release may have been lost, and he must not walk for ever

        const uint8_t raw = _read(REG_KEY_EVENT_A);
        if (raw == 0) return false;
        ev.pressed = (raw & 0x80) != 0;
        ev.index   = (uint8_t)((raw & 0x7F) - 1);          // FIFO counts from 1
        if (ev.index < KB_MATRIX_ROWS * KB_MATRIX_COLS) {
            const uint64_t bit = 1ULL << ev.index;
            _down = ev.pressed ? _down | bit : _down & ~bit;
        }

        // Update modifiers before resolving the character. Orange (Alt) is a hold
        // for the symbol/number layer; Caps is a lock that toggles on each press.
        _back = ev.index == KEY_IDX_BACKSPACE && ev.pressed;   // any other key ends the hold
        if (ev.index == KEY_IDX_ALT)  _symbol = ev.pressed;
        if (ev.index == KEY_IDX_CAPS && ev.pressed) _caps = !_caps;

        ev.ch = character(ev.index);
        return true;
    }

    // True while Orange (Alt) is held, this board's symbol shift.
    bool symbolHeld() const { return _symbol; }
    bool capsOn() const { return _caps; }
    bool backHeld() const { return _back; }       // backspace is down (hold_erase.h)
    bool ok() const { return _ok; }
    // For a game: is that letter down now, whatever Caps or Orange make of it? This chip tells
    // of releases by itself, so there is nothing to ask it for.
    void forGame() {}
    bool tellsHeld() const { return _ok; }
    bool down(char c) const {
        for (uint8_t i = 0; _down && i < KB_MATRIX_ROWS * KB_MATRIX_COLS; i++) if (BASE[i] == c) return _down >> i & 1;
        return false;
    }

    void setBacklight(uint8_t duty) { analogWrite(PIN_KB_BL, duty); }

private:
    enum : uint8_t {
        REG_CFG = 0x01, REG_INT_STAT = 0x02, REG_KEY_LCK_EC = 0x03,
        REG_KEY_EVENT_A = 0x04, REG_KP_GPIO1 = 0x1D, REG_KP_GPIO2 = 0x1E,
        REG_KP_GPIO3 = 0x1F,
        CFG_KE_IEN = 0x01,
        FIFO = 10,                                         // events it can keep
    };
    static constexpr const char* BASE =
        "qwertyuiop"
        "asdfghjkl\n"
        "\0zxcvbnm\0\0"
        " \0\0\0\0\0\0\0\0\0";

    char character(uint8_t index) const {
        if (index >= KB_MATRIX_ROWS * KB_MATRIX_COLS) return 0;
        static const char SYMBOL[] =
            "1234567890"
            "*/+-=:'\"@\0"
            "\0_$;?!,.\0\0"
            " \0\0\0\0\0\0\0\0\0";
        char c = _symbol ? SYMBOL[index] : BASE[index];
        if (!_symbol && _caps && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        return c;
    }

    bool _write(uint8_t reg, uint8_t val) {
        _w->beginTransmission(ADDR);
        _w->write(reg); _w->write(val);
        return _w->endTransmission() == 0;
    }

    uint8_t _read(uint8_t reg) {
        _w->beginTransmission(ADDR);
        _w->write(reg);
        if (_w->endTransmission(false) != 0 || _w->requestFrom(ADDR, (uint8_t)1) != 1) {
            if (!_misses) _missedAt = millis();
            if (_misses < 255) _misses++;
            return 0;
        }
        _misses = 0;
        return (uint8_t)_w->read();
    }
    // Nothing tells of the releases any more: a key held then must not stay down for ever.
    void _letGo() { _down = 0; _symbol = _back = false; }

    TwoWire* _w = nullptr;
    uint64_t _down = 0;                                    // the keys down, a bit each
    bool     _ok = false;
    bool     _symbol = false;
    bool     _caps = false;
    bool     _back = false;
    uint8_t  _misses = 0;                                  // in a row without an answer
    uint32_t _missedAt = 0, _checkedAt = 0;                // the first of them; when it was last looked for or checked
};
