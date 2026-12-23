// What the screens the walk adds (the pager's settings and tools, both boards' field
// tools) ask of the rest of the firmware, on top of sim_stubs.cpp.
#include <Arduino.h>
#include "app.h"
#include "power.h"
#include "extport.h"
#include "logstore.h"

#ifdef SIM_PAGER
namespace power {
void chargeFullNow() {}
const char* chargeStatus() { return "learning when you unplug (3 of 5)"; }
}
namespace ext { void openPage() {} }     // the top header's page reads I2C sensors: not simulated
#endif

// Windows' own snprintf leaves a string that didn't fit without its ending zero; the
// device's always ends it. Every screen gets the one that does (--wrap in build.py).
#include <stdarg.h>
#include <stdio.h>
extern "C" int __mingw_vsnprintf(char* b, size_t n, const char* f, va_list ap);
extern "C" int __wrap___ms_vsnprintf(char* b, size_t n, const char* f, va_list ap) { return __mingw_vsnprintf(b, n, f, ap); }

bool inwInputPending() { return false; }

#if SIM_OWN
// The pager's own source: its motion sensor, and what else only it asks for.
#include "motion.h"
#include "netwifi.h"
namespace motion {
static bool s_raise, s_held, s_quiet;
bool running() { return true; }
bool paused() { return false; }
bool raiseToWake() { return s_raise; }        void setRaiseToWake(bool on) { s_raise = on; }
bool stayOnHeld() { return s_held; }          void setStayOnHeld(bool on) { s_held = on; }
bool quietFaceDown() { return s_quiet; }      void setQuietFaceDown(bool on) { s_quiet = on; }
void noteActivity() {}
uint32_t stillFor() { return 0; }
uint8_t manDownMin() { return 0; }
void setManDownMin(uint8_t) {}
bool takeShake(float&) { return false; }
bool lean(float&, float&) { return false; }
}
namespace wifi { void setEnabled(bool) {} }
// Drawn by files only this tree has.
#include "bootscreen.h"
#include "sdguard.h"
namespace boot {
void drawLogo(lgfx::LovyanGFX&) {}
void drawMark(lgfx::LovyanGFX&, int, int, uint32_t, bool) {}
void drawGoodbye(Canvas&, uint32_t, int) {}
}
namespace sdguard { void drawFight(Canvas&, uint32_t, const Found&) {} }
#endif
