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

// ---- the store's own listing, for the start (dataio.cpp, storeScan) --------------------------
// Looking a file up by name reads the first page of every file there is: 0.15 s with a file
// per contact, and Arduino does it twice for each open. One pass over the store gives every
// file's name, size and first page, and a file is then opened by that page, with no search.
// The layouts are the SDK's own (its spiffs.h isn't shipped): checked against libspiffs.a.
#include <stddef.h>
#include <string.h>

typedef struct { uint16_t objId; uint8_t name[32]; uint8_t type; uint32_t size; uint16_t page; uint8_t meta[4]; } StoreEntry;
typedef struct { uint16_t objId; uint32_t size; uint8_t type; uint16_t page; uint8_t name[32]; uint8_t meta[4]; } StoreStat;
typedef struct { void* fs; uint16_t block; int entry; } StoreDir;
_Static_assert(sizeof(StoreEntry) == 48 && offsetof(StoreEntry, size) == 36 && offsetof(StoreEntry, page) == 40, "spiffs_dirent");
_Static_assert(sizeof(StoreStat) == 48 && offsetof(StoreStat, size) == 4 && offsetof(StoreStat, name) == 12, "spiffs_stat");
_Static_assert(sizeof(StoreDir) == 12, "spiffs_DIR");

void* SPIFFS_opendir(void* fs, const char* name, StoreDir* d);
StoreEntry* SPIFFS_readdir(StoreDir* d, StoreEntry* e);
int32_t SPIFFS_closedir(StoreDir* d);
int32_t SPIFFS_errno(void* fs);
void SPIFFS_clearerr(void* fs);
int16_t SPIFFS_open_by_page(void* fs, uint16_t page, uint16_t flags, uint16_t mode);
int32_t SPIFFS_fstat(void* fs, int16_t fh, StoreStat* s);
int32_t SPIFFS_read(void* fs, int16_t fh, void* buf, int32_t len);
int32_t SPIFFS_close(void* fs, int16_t fh);

// Every file, to fn. 0: the listing broke off (or there is no store), so a name that
// didn't come up may still be there.
int inwStoreList(void (*fn)(const char* name, uint32_t size, uint16_t page)) {
  void* fs = s_fs;
  StoreDir d;
  StoreEntry e;
  if (!fs) return 0;
  SPIFFS_clearerr(fs);
  if (!SPIFFS_opendir(fs, "/", &d)) return 0;
  while (SPIFFS_readdir(&d, &e)) {
    char name[33];
    memcpy(name, e.name, 32);
    name[32] = 0;
    fn(name, e.size == 0xFFFFFFFFu ? 0 : e.size, e.page);      // all ones: never finished
  }
  const int whole = SPIFFS_errno(fs) == 0;       // reaching the end leaves none
  SPIFFS_clearerr(fs);
  SPIFFS_closedir(&d);
  return whole;
}

// Opens the file whose first page this is, if it still is that file's: 0 when it has moved
// or gone since the listing (the caller then asks by name). Else a handle above 0.
int inwStoreOpen(const char* name, uint16_t page, uint32_t* size) {
  void* fs = s_fs;
  StoreStat st;
  if (!fs) return 0;
  const int16_t fh = SPIFFS_open_by_page(fs, page, 1 << 3, 0);  // 1 << 3: read only
  if (fh <= 0) { SPIFFS_clearerr(fs); return 0; }
  if (SPIFFS_fstat(fs, fh, &st) == 0 && !strncmp((const char*)st.name, name, sizeof(st.name)) &&
      st.size && st.size != 0xFFFFFFFFu) { *size = st.size; return fh; }
  SPIFFS_close(fs, fh);
  SPIFFS_clearerr(fs);
  return 0;
}
int inwStoreRead(int fh, void* buf, int len) { return s_fs ? SPIFFS_read(s_fs, (int16_t)fh, buf, len) : -1; }
void inwStoreClose(int fh) { if (s_fs) SPIFFS_close(s_fs, (int16_t)fh); }
