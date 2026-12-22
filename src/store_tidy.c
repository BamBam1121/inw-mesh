// SPIFFS leaves deleted pages where they are until it runs out of blank ones, and then clears
// them inside whatever write comes next. On a T-Deck in daily use 24,000 of 32,000 pages were
// deleted ones and 39 blank (2026-12-21): a 465-byte file took 11 s to write, contacts 2 min.
// The background store task clears them in quiet moments instead (tools/patch_meshcore.py).
// This SDK has no call for that, so the store is caught as it mounts (--wrap, platformio.ini).
#include <stdint.h>

static void* volatile s_fs = 0;

int32_t __real_SPIFFS_mount(void* fs, void* cfg, uint8_t* work, uint8_t* fds, uint32_t fdsLen, void* cache, uint32_t cacheLen, void* cb);
int32_t __wrap_SPIFFS_mount(void* fs, void* cfg, uint8_t* work, uint8_t* fds, uint32_t fdsLen, void* cache, uint32_t cacheLen, void* cb) {
  const int32_t r = __real_SPIFFS_mount(fs, cfg, work, fds, fdsLen, cache, cacheLen, cb);
  if (r == 0) s_fs = fs;
  return r;
}

void __real_SPIFFS_unmount(void* fs);
void __wrap_SPIFFS_unmount(void* fs) {
  if (s_fs == fs) s_fs = 0;
  __real_SPIFFS_unmount(fs);
}

int32_t SPIFFS_gc_quick(void* fs, uint16_t maxFreePages);
// Clears one 4 kB block that holds nothing but deleted pages. 0: none left. Takes the
// store's own lock, for some 0.1 s.
int inwTidyBlock(void) {
  void* fs = s_fs;
  return fs && SPIFFS_gc_quick(fs, 0) == 0;
}
