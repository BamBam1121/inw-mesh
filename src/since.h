// How long ago something happened that was noted as "millis() | 1" (0: never). On an even
// millisecond that note is one ahead of the clock, so in the same millisecond "now - at" wraps
// round to 49 days: a wait that has just begun counts as over.
#pragma once
#include <stdint.h>

inline uint32_t sinceNoted(uint32_t now, uint32_t at) {
  const uint32_t d = now - at;
  return d == UINT32_MAX ? 0 : d;
}
