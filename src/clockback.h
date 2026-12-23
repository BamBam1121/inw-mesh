// The clock was ahead (set wrong by hand or by a phone, or from a contact list that came from
// somewhere else) and has been put right. Times written down meanwhile are in the future: a
// contact "heard" next year stays on top until then, and at the next start MeshCore sets the
// clock from the newest of them, so a device without a clock chip is wrong again every time.
#pragma once
#include <stdint.h>

// A time written while the clock said up to `was`, now that it says `now`.
inline uint32_t clockBack(uint32_t t, uint32_t was, uint32_t now) {
  if (t <= now) return t;
  const uint32_t ago = was > t ? was - t : 0;         // as long ago as it was
  return ago < now ? now - ago : now;
}
