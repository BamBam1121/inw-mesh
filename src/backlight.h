// The panel backlight is an AW9364 on GPIO42, not a PWM LED: 16 current steps,
// selected by counting LOW/HIGH pulses. LOW held = off, LOW->HIGH = full, each
// further pulse steps down one (wrapping 1 -> 16). Pulses must stay well under
// the ~2.5 ms the chip treats as shutdown.

#pragma once
#include <Arduino.h>

class Backlight {
public:
    static constexpr uint8_t MAX_LEVEL = 16;   // 0 is off, 1 dimmest, 16 brightest

    // Lit at once at `level`, so the panel shows even if the start stalls before the dimmer's
    // first tick. Not at full, where LOW->HIGH lands: whoever starts it in the dark was dazzled.
    void begin(uint8_t pin, uint8_t level = MAX_LEVEL) {
        _pin = pin;
        pinMode(_pin, OUTPUT);
        digitalWrite(_pin, LOW);
        _level = 0; _offAt = micros();           // off for sure: the count starts from there
        setLevel(level);
    }

    // 2026-11-20: the screen now and then woke black with the keyboard lit, and came
    // back after a few more sleeps and wakes. The pulses used to be bare digitalWrite
    // pairs (~0.1 us low, under the chip's 0.5 us minimum) with nothing stopping the
    // CPU in between - and a flash write on the other core (contacts, settings: they
    // wait for the screen to go dark, so they are busy right at a wake) pauses BOTH
    // cores with the pin wherever it was. Held low past ~2.5 ms the chip shuts down,
    // dark, while _level says lit. Now each train runs with interrupts off (a flash
    // write has to wait for it: it needs this core to answer first) and is timed to
    // the chip's own figures. Coming on from off waits out the shutdown time first,
    // so a quick off-on can't be read as one extra pulse.
    void setLevel(uint8_t level) {
        if (level > MAX_LEVEL) level = MAX_LEVEL;
        if (level == _level) return;

        if (level == 0) { digitalWrite(_pin, LOW); _level = 0; _offAt = micros(); return; }
        // Brighter: always by way of off, which is the one place the chip's count is known (on
        // again it is at 16). Counted on past 1 instead, a single pulse ever lost or doubled
        // left 16 showing as the dimmest step. 3 ms, too short to see.
        if (level > _level && _level) { digitalWrite(_pin, LOW); _level = 0; _offAt = micros(); }

        if (_level == 0) {                     // coming back from off lands on 16
            const uint32_t off = micros() - _offAt;
            if (off < OFF_US) delayMicroseconds(OFF_US - off);
        }
        const uint8_t from = _level == 0 ? MAX_LEVEL : _level;
        const uint8_t pulses = (uint8_t)((MAX_LEVEL + from - level) % MAX_LEVEL);
        portENTER_CRITICAL(&_mux);
        if (_level == 0) { digitalWrite(_pin, HIGH); delayMicroseconds(ON_US); }
        for (uint8_t i = pulses; i > 0; i--) {
            digitalWrite(_pin, LOW);  delayMicroseconds(PULSE_US);
            digitalWrite(_pin, HIGH); delayMicroseconds(PULSE_US);
        }
        portEXIT_CRITICAL(&_mux);
        _level = level;
    }

    uint8_t level() const { return _level; }
    // Diagnostics: shut the chip down for real, then bring it back to the level it
    // is meant to be at - whatever state the chip itself had got into.
    void resync() {
        const uint8_t want = _level;
        _fading = false;
        digitalWrite(_pin, LOW); _level = 0; _offAt = micros();
        if (want) setLevel(want);
    }

    // By the clock: where the fade should be by now, however long since the last call. It
    // moved one level a call, so with a slow picture in each pass of the loop the light took
    // most of a second to come up.
    void fadeTo(uint8_t target, uint16_t durationMs = 300) {
        if (target > MAX_LEVEL) target = MAX_LEVEL;
        if (target == _level) { _fading = false; return; }
        _fadeFrom = _level;
        _fadeTo   = target;
        // Up is one step: setLevel goes by way of off each time, and a fade up over a quarter
        // of a second was the light blinking at every level of it.
        _fadeMs   = durationMs && target < _level ? durationMs : 1;
        _fadeAt   = millis();
        _fading   = true;
    }

    void tick() {
        if (!_fading) return;
        const uint32_t el = millis() - _fadeAt;
        if (_fadeMs <= 1 || el >= _fadeMs) { setLevel(_fadeTo); _fading = false; return; }
        setLevel((uint8_t)((int)_fadeFrom + ((int)_fadeTo - (int)_fadeFrom) * (int)el / (int)_fadeMs));
    }

    bool fading() const { return _fading; }
    void setNow(uint8_t level) { _fading = false; setLevel(level); }   // cancels any fade

private:
    static constexpr uint32_t OFF_US   = 3000;  // low this long = shut down (chip: > 2.5 ms)
    static constexpr uint32_t ON_US    = 50;    // first high after shutdown, before counting
    static constexpr uint32_t PULSE_US = 2;     // each low and high (chip: 0.5 .. 500 us)
    portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
    uint32_t _offAt = 0;
    uint8_t  _pin = 0;
    uint8_t  _level = 0;
    bool     _fading = false;
    uint8_t  _fadeTo = 0, _fadeFrom = 0;
    uint32_t _fadeAt = 0, _fadeMs = 1;
};

// Idle auto-dim: full brightness on activity, dim after `idleMs`, off after
// `sleepMs`. Feed it activity (a key, the rotary) via note().
class IdleDimmer {
public:
    // Notify synchronously, before waking the backlight. CPU policy follows
    // logical screen state, independently of audio, overlays or mesh activity.
    void onScreenState(void (*fn)(bool asleep)) {
        _screenState = fn;
        if (_screenState) _screenState(asleep());
    }
    void begin(Backlight* bl, uint8_t full = 12, uint8_t dim = 3,
               uint32_t idleMs = 15000, uint32_t sleepMs = 60000) {
        _bl = bl; _full = full; _dim = dim; _idleMs = idleMs; _sleepMs = sleepMs;
        _lastActivity = millis();
        _state = FULL; _bl->fadeTo(_full, 250);
    }

    void note() {
        _lastActivity = millis();
        if (_state == DIM) { _state = FULL; notifyScreen(); _bl->setNow(_full); }        // at once
        if (_state != FULL) { _state = FULL; notifyScreen(); _bl->fadeTo(_full, 1); }    // from dark: at once too, when its picture is on the panel
    }

    void tick() {
        _bl->tick();
        const uint32_t idle = millis() - _lastActivity;
        if (_state == FULL && idle > _idleMs)  { _state = DIM;   _bl->fadeTo(_dim, 600); }
        if (_state == DIM  && idle > _sleepMs) { _state = SLEEP; notifyScreen(); _bl->fadeTo(0,   800); }
    }

    // Screen off now, the way the side button works on a phone.
    void sleepNow() { if (_state != SLEEP) { _state = SLEEP; notifyScreen(); _bl->fadeTo(0, 250); } }
    // No fade: an animation has already done the turning on or off.
    void wakeInstant()  { _lastActivity = millis(); _state = FULL; notifyScreen(); _bl->setNow(_full); }
    void sleepInstant() { _state = SLEEP; notifyScreen(); _bl->setNow(0); }

    bool asleep() const { return _state == SLEEP; }
    bool dimmed() const { return _state == DIM; }

    // The user's chosen brightness is the level the dimmer returns to. Without
    // this, any change made in Settings is undone by the next activity fade.
    void setFull(uint8_t level) {
        _full = level;
        if (_state == FULL) _bl->setNow(_full);
    }
    uint8_t full() const { return _full; }

    void setTimes(uint32_t idleMs, uint32_t sleepMs) {
        _idleMs = idleMs; _sleepMs = sleepMs < idleMs ? idleMs + 1000 : sleepMs;
    }
    // Wake from a message without it counting as the user touching anything.
    void wake() { note(); }
    uint32_t idleFor() const { return millis() - _lastActivity; }

private:
    void notifyScreen() { if (_screenState) _screenState(asleep()); }
    void (*_screenState)(bool asleep) = nullptr;
    enum State { FULL, DIM, SLEEP };
    Backlight* _bl = nullptr;
    State    _state = FULL;
    uint8_t  _full = 12, _dim = 3;
    uint32_t _idleMs = 15000, _sleepMs = 60000, _lastActivity = 0;
};
