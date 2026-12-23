// Simulated battery: a healthy 87%, on battery.
#pragma once
#include <Arduino.h>
#include <Wire.h>
class Battery {
public:
  static constexpr uint16_t DESIGN_MAH = 1500;    // the pager's (Settings > Battery)
  bool begin(TwoWire& = Wire) { return true; }
  bool present() const { return true; }
  bool hasReading() const { return true; }
  void tick(uint32_t) {}
  uint8_t percent() const { return pct; }
  uint8_t gaugePercent() const { return pct; }
  uint16_t millivolts() const { return 4020; }
  uint16_t cellMillivolts() const { return 4020; }
  // What the boards without a fuel gauge work out from the voltage (battery_est.h).
  void drawChanged(uint32_t, int) {}
  bool guessing() const { return false; }
  bool leftKnown() const { return true; }
  uint16_t minutesLeft() const { return plugged ? 0 : pct * 20; }
  uint16_t minutesToFull() const { return charging() ? (100 - pct) * 3 : 0; }
  bool pluggedIn() const { return plugged; }
  bool pollVbus() { return plugged; }
  bool charging() const { return plugged && pct < 100; }
  float remainingMah() const { return -1; }
  void restoreMah(float, bool) {}
#ifdef SIM_PAGER
  uint16_t fullChargeMah() const { return 1244; }
#else
  uint16_t fullChargeMah() const { return 0; }
#endif
  uint16_t designNow() const { return 0; }
  bool configured() const { return false; }
  bool relearn() { return false; }
  uint16_t measuredMah() const { return 0; }      // the pager's gauge
  bool measuringNow() const { return false; }
  bool shipMode() { return false; }
  void setHiZ(bool) {}
  void holdCharge(bool) {}
  bool chargeHeld() const { return false; }
  void report() {}
  void configReport() {}
  uint8_t pct = 87;
  bool plugged = false;
};
