#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <Arduino.h>
// A better one than sim_stubs.cpp has, for the games; by another name, so the two never meet.
static inline uint32_t simRandom() { return ((uint32_t)rand() << 17) ^ ((uint32_t)rand() << 4) ^ (uint32_t)rand(); }
#define esp_random simRandom
