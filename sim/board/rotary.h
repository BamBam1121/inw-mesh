// The T-Deck trackball's pulse counters, for the simulator (sim_stubs.cpp). The M9's
// real one: its arrow keys, passed on by the keyboard driver.
#pragma once
#ifdef INW_M9
#include "../../src/m9/rotary.h"
#else
#include <stdint.h>
namespace tdeck_tb {
void counts(uint32_t out[4]);   // up, down, left, right
extern uint32_t simCounts[4];
}
#endif
