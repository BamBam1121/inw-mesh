// The PC's side of the walk (walk_host.cpp): kept apart because windows.h and Arduino.h
// define the same names differently.
#pragma once
#include <stdint.h>
#include <stdio.h>
double host_us();                          // a fine clock, for time per frame on this PC
void host_guard(const char* where, FILE* report);   // report a crash or a hang (where: kept up to date by the caller)
void host_alive();                         // still going: puts the hang watchdog off
