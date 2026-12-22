// While flash is read, written or erased, neither core can run what is in flash or draw in
// PSRAM. One such stop is short (a page of 256 bytes: some 0.05 ms to read, 0.7 to write), but
// the store does them by the thousand without a breath between: looking a file up reads a page
// of every 4 kB there are, writing 300 kB is 2500 stops, deleting the old copy as many again.
// The screen then gets a fifth of its time, and a picture that takes 30 ms takes 180.
//
// So the store rests as it goes: after 3 ms of flash work, twice as long without any, which
// leaves the screen two thirds of the time. A save takes three times as long, in the
// background, where nobody waits for it. What can't be cut up is the erase of a 4 kB block,
// 45 ms and more in one piece; after one there is at least a picture or two before the next.
#pragma once
#include <stdint.h>

#define FLASH_PACE_WORK_US 3000u
#define FLASH_PACE_REST_MAX_MS 120u

typedef struct { uint32_t spent, last; } FlashPace;

// An access to flash that took tookUs has just ended, at nowUs. How many ms to rest now, 0 for
// none. hurry: nobody is looking, or someone waits for the store.
static inline uint32_t flashPace(FlashPace* p, uint32_t nowUs, uint32_t tookUs, int hurry) {
  const uint32_t between = nowUs - p->last - tookUs;       // since the one before: the screen had that already
  p->last = nowUs;
  p->spent = p->spent > between / 2 ? p->spent - between / 2 : 0;
  p->spent += tookUs;
  if (hurry) { p->spent = 0; return 0; }
  if (p->spent < FLASH_PACE_WORK_US) return 0;
  const uint32_t ms = (p->spent * 2 + 999) / 1000;
  p->spent = 0;
  return ms < FLASH_PACE_REST_MAX_MS ? ms : FLASH_PACE_REST_MAX_MS;
}
