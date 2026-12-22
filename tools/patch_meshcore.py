# PlatformIO pre-script: fixes to MeshCore's companion store, applied to copies
# in the build dir so the library itself stays untouched.
#
# DataStore.cpp
#   saveContacts/saveChannels truncated the live file and rewrote it in place, a
#   field at a time. On this 12 MB SPIFFS that is ~7500 tiny writes for 600
#   contacts (over 20 s, all of it on the UI loop), and a freeze or power loss
#   mid-way left a short file. Now the file is built in PSRAM (milliseconds) and
#   a background task writes "<name>.tmp" and swaps it in, so the UI never waits
#   on flash. src/dataio.cpp resolves a leftover .tmp at boot.
#
# MyMesh.cpp
#   A contact change scheduled a save 5 s later and every further change pushed
#   it back. Now the first change schedules one save SAVE_BATCH_MS out and later
#   changes join it. It was 6 h while saves froze the UI, which is how contacts
#   heard since the last save got lost to resets; with background writes it is
#   2 minutes. app::reboot(), flash mode and the USB "save" flush it.
#
# Mesh.cpp
#   Advert signatures are checked by a task on the other core. See patch_mesh.
#
# BaseChatMesh.cpp
#   An incoming DM, ack or path return names its sender by one byte of their key.
#   searchPeersByHash() kept only the first 8 contacts (MAX_SEARCH_RESULTS) with
#   that byte, in table order, and only those are tried. With 2000 contacts that
#   is ~8 per byte, so a contact added recently (end of the table) was never tried
#   and its DMs, acks and paths were dropped without a trace. Now every match is
#   kept (up to INW_PEER_MATCHES) and favourites and the most recently heard go
#   first, so the right one is usually the first one tried. See patch_basechatmesh.

import os
import re

Import("env")  # noqa: F821

SAVE_BATCH_MS = 2 * 60 * 1000
ROUTINE_SAVE_MS = 20 * 60 * 1000   # adverts and path changes: see patch_mymesh

HELPER = r'''
// --- INW: buffered, atomic store writes, off the UI loop (tools/patch_meshcore.py) ---
// The save builds the whole file in PSRAM on the caller's thread (a memcpy per
// record, milliseconds even for 2000 contacts) and hands the buffer to a
// background task that writes "<name>.tmp", then swaps it in. The UI never waits
// on flash, so contacts can be saved minutes after a change instead of hours.
// Latest wins: a newer save of the same file replaces one still queued.
// inwStoreFlush() waits for everything to land (reboot, flash mode, backups);
// inwStoreTick() runs on the loop and reports finished saves (logs aren't
// thread-safe, so the task never touches them).
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <SPIFFS.h>
#include <fcntl.h>
#include <unistd.h>
void inwStoreSaved(const char* path, size_t bytes);
void inwStoreFailed(const char* path);
void inwLogBroken();                    // src/history.cpp

struct InwJob { FILESYSTEM* fs; char path[24]; uint8_t* buf; size_t len; };
// One queued save per FILE, so this is how many different files can wait at once. It was 4,
// and while the contacts file took ~36 s to write, history's two side files (routes and,
// since 2026-10-16, regions - rewritten with every message heard) and the UI mirror filled
// it: prefs.json was "dropped: queue full", a settings change lost at the next restart. There
// are about nine files that ever come through here; ten slots means none is ever dropped.
static InwJob inw_q[10];

// One append stream (the message history log): records collect here in order
// and the task appends them in one go. Only one path is supported; a different
// path returns false and the caller writes directly, as before.
static char inw_app_path[24] = "";
static uint8_t* inw_app_buf = nullptr;
static size_t inw_app_len = 0, inw_app_cap = 0;
static volatile bool inw_busy = false;  // a save is being written right now
static SemaphoreHandle_t inw_mx = nullptr;
static TaskHandle_t inw_task = nullptr;
struct InwDone { char path[24]; size_t bytes; bool ok; };
static InwDone inw_done[10];
static volatile uint8_t inw_done_n = 0;
static char inw_now[24] = "";           // the file being written right now (inwDropPath waits for it)
static char inw_half[24] = "";          // its new copy is whole but wouldn't swap in: "<name>.tmp" is the only one
static volatile bool inw_log_bad = false;   // an append failed: the log on flash lacks records history has

// Flash writes stall BOTH cores and PSRAM (the cache is off while flash is
// written), and the screen is drawn in PSRAM: every write while someone is
// looking shows up as dropped frames. The loop tells us whether the screen is on,
// and writes wait for it to go off - each kind for as long as it safely can: the
// message log a minute, contacts and settings ten minutes, advert blobs (which
// only matter for sharing a contact) indefinitely.
static volatile bool inw_user_busy = false;
void inwSetUserBusy(bool busy) { inw_user_busy = busy; }
static void inwWaitForLull(uint32_t deadline) {        // 0: no deadline
  while (inw_user_busy && (!deadline || (int32_t)(deadline - millis()) > 0)) vTaskDelay(pdMS_TO_TICKS(100));
}

// Advert blobs (MeshCore keeps each contact's last raw advert in /bl/<key> to
// share or export it). It rewrote that file on the UI loop for EVERY advert
// heard, and on this SPIFFS a file open by name scans the whole partition: the
// 200-300 ms "msh" stalls in the slow log on a busy mesh. Queue them here
// instead, latest wins per contact; reads check the queue first.
struct InwBlob { char path[24]; uint8_t len; uint8_t data[255]; bool used; };
static InwBlob* inw_blobs = nullptr;
static const int INW_BLOBS = 256;      // ~72 KB of PSRAM: holds a long stretch of screen-on time
static FILESYSTEM* inw_blob_fs = nullptr;

// One small write, with the errors Arduino's File keeps to itself: the last page only goes to
// flash at close, and a full store fails there. One search of the store instead of two.
// 1: written. 0: failed, part of it may be in. -1: wouldn't open, the file is as it was.
static int inwPut(const char* path, int flags, const uint8_t* p, size_t n) {
  char full[48];
  snprintf(full, sizeof(full), "/spiffs%s", path);
  const int fd = ::open(full, O_WRONLY | O_CREAT | flags, 0666);
  if (fd < 0) return -1;
  bool ok = ::write(fd, p, n) == (ssize_t)n;
  if (::close(fd) != 0) ok = false;
  return ok;
}

static bool inwQueueBlob(FILESYSTEM* fs, const char* path, const uint8_t* src, uint8_t len);
static int inwQueuedBlob(const char* path, uint8_t* dest);

extern "C" int inwTidyBlock(void);      // src/store_tidy.c
static void inwWriteJob(InwJob& j) {
  const uint32_t deadline = millis() + 10UL * 60UL * 1000UL;
  inwWaitForLull(deadline);
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%s.tmp", j.path);
  const uint32_t t0 = millis();
  bool ok = false;
  // The last save of this file never swapped in: its .tmp is the only copy there is, and
  // writing over it before it has its name back would leave nothing if the power went.
  bool stuck = !strcmp(inw_half, j.path);
  if (stuck && (j.fs->exists(j.path) || j.fs->rename(tmp, j.path))) { inw_half[0] = 0; stuck = false; }
  // A write can fail once and work the next time (seen on /contacts3 with a
  // thousand files on the partition). Dropping it left the changes in RAM only,
  // so try again before giving up; the old file stays whole throughout.
  for (int attempt = 1; attempt <= 3 && !ok && !stuck; attempt++) {
    if (attempt > 1) {
      Serial.printf("[save] %s failed, retrying (%d of 3)\n", j.path, attempt);
      j.fs->remove(tmp);
      // No room is the usual reason, on a store full of deleted pages: clear some first. A
      // pager lost three tries in a row this way, 102 s, and its contacts stayed unsaved.
      for (int b = 0; b < 160 && inwTidyBlock(); b++) vTaskDelay(pdMS_TO_TICKS(10));
      vTaskDelay(pdMS_TO_TICKS(500));
    }
    File f = j.fs->open(tmp, "w", true);
    ok = (bool)f;
    for (size_t off = 0; ok && off < j.len; off += 4096) {
      const size_t n = j.len - off < 4096 ? j.len - off : 4096;
      ok = f.write(j.buf + off, n) == n;
      vTaskDelay(pdMS_TO_TICKS(8));       // let the UI run between chunks
      inwWaitForLull(deadline);           // and pause if the screen comes on
    }
    if (f) f.close();
    if (ok) {                             // the tail is written at close, which reports nothing: a full store left a short file
      File chk = j.fs->open(tmp, "r");
      ok = chk && chk.size() == j.len;
      if (chk) chk.close();
    }
  }
  inwWaitForLull(deadline);             // the swap is seconds of flash work: screen off for it too
  const uint32_t t1 = millis();
  if (ok) {
    // The rename's answer used to be thrown away: failed, the file was gone from its name and
    // the save reported as done.
    ok = false;
    for (int i = 0; i < 3 && !ok; i++) {
      if (i) vTaskDelay(pdMS_TO_TICKS(500));
      j.fs->remove(j.path);
      ok = j.fs->rename(tmp, j.path);
    }
    if (!ok) strlcpy(inw_half, j.path, sizeof(inw_half));    // a start finishes it too (dataio.cpp, restoreStore)
  } else if (!stuck) j.fs->remove(tmp);
  Serial.printf("[save] %s %s: %u bytes, write %lums, swap %lums (background)\n", j.path, ok ? "ok" : "FAILED",
                (unsigned)j.len, (unsigned long)(t1 - t0), (unsigned long)(millis() - t1));
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  if (inw_done_n < 10) { InwDone& d = inw_done[inw_done_n++]; strlcpy(d.path, j.path, sizeof(d.path)); d.bytes = j.len; d.ok = ok; }
  xSemaphoreGive(inw_mx);
  free(j.buf);
}

static volatile bool inw_untidy = true;
bool inwStoreTidied() { return !inw_untidy; }
static void inwStoreTask(void*) {
  static InwBlob blob;                  // one being written, copied out of the queue
  volatile bool& tidy = inw_untidy;     // something was written since the store was last clean
  uint32_t tidied = 0, tidyMs = 0;
  for (;;) {
    InwJob job = {};
    bool haveBlob = false;
    xSemaphoreTake(inw_mx, portMAX_DELAY);
    for (auto& q : inw_q) if (q.buf) { job = q; q = InwJob{}; strlcpy(inw_now, job.path, sizeof(inw_now)); break; }
    // Blobs only with the screen off (and after any message log records, below).
    if (!job.buf && inw_blobs && !inw_user_busy && !inw_app_len)
      for (int i = 0; i < INW_BLOBS; i++) if (inw_blobs[i].used) { blob = inw_blobs[i]; haveBlob = true; break; }
    inw_busy = job.buf != nullptr || haveBlob;
    xSemaphoreGive(inw_mx);
    if (job.buf) { inwWriteJob(job); inw_now[0] = 0; inw_busy = false; tidy = true; continue; }
    // Pending history records: take them all and append in one open.
    uint8_t* app = nullptr; size_t appLen = 0; char appPath[24] = "";
    if (!haveBlob) {
      xSemaphoreTake(inw_mx, portMAX_DELAY);
      if (inw_app_len) {
        app = inw_app_buf; appLen = inw_app_len; strlcpy(appPath, inw_app_path, sizeof(appPath));
        strlcpy(inw_now, appPath, sizeof(inw_now));
        inw_app_buf = nullptr; inw_app_len = inw_app_cap = 0;
        inw_busy = true;
      }
      xSemaphoreGive(inw_mx);
    }
    if (app || haveBlob) tidy = true;
    if (app) {
      inwWaitForLull(millis() + 60000);   // messages matter: at most a minute's wait
      int put = inwPut(appPath, O_APPEND, app, appLen);
      if (put < 0) {                      // wouldn't open: once more, a little later
        vTaskDelay(pdMS_TO_TICKS(2000));
        put = inwPut(appPath, O_APPEND, app, appLen);
      }
      // A write that failed isn't tried again: part of it may be in, and a start stops reading at
      // a record cut in two, losing every message after it. History writes the whole log instead.
      if (put != 1) {
        inw_log_bad = true;
        Serial.printf("[save] append to %s failed (%u bytes), the log will be written again\n", appPath, (unsigned)appLen);
      }
      free(app);
      inw_now[0] = 0;
      inw_busy = false;
      continue;
    }
    if (haveBlob) {                       // picked up only with the screen off
      if (blob.len) {
        if (inwPut(blob.path, O_TRUNC, blob.data, blob.len) != 1) inw_blob_fs->remove(blob.path);
      } else inw_blob_fs->remove(blob.path);      // empty: to be deleted
      // Clear the slot only if nothing newer replaced it while we wrote.
      xSemaphoreTake(inw_mx, portMAX_DELAY);
      for (int i = 0; i < INW_BLOBS; i++)
        if (inw_blobs[i].used && !strcmp(inw_blobs[i].path, blob.path) &&
            inw_blobs[i].len == blob.len && !memcmp(inw_blobs[i].data, blob.data, blob.len)) inw_blobs[i].used = false;
      inw_busy = false;
      xSemaphoreGive(inw_mx);
      continue;
    }
    // Nothing to write and nobody looking: clear one block of deleted pages, so the next
    // save finds blank ones instead of making room as it goes (src/store_tidy.c).
    if (tidy && !inw_user_busy && millis() > 40000) {
      const uint32_t t0 = millis();
      if (inwTidyBlock()) {
        tidied++; tidyMs += millis() - t0;
#if INW_DEV
        if (tidied % 50 == 0) Serial.printf("[store] tidying: %lu blocks, %lums each\n", (unsigned long)tidied, (unsigned long)(tidyMs / tidied));
#endif
        vTaskDelay(pdMS_TO_TICKS(30));
        continue;
      }
      tidy = false;
      if (tidied > 20) Serial.printf("[store] tidied %lu blocks in %lums (background)\n", (unsigned long)tidied, (unsigned long)tidyMs);
      tidied = tidyMs = 0;
    }
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
  }
}

static void inwStartTask() {
  if (!inw_mx) inw_mx = xSemaphoreCreateMutex();
  if (!inw_task && xTaskCreatePinnedToCore(inwStoreTask, "inw_store", 6144, nullptr, 1, &inw_task, 0) != pdPASS) inw_task = nullptr;
}
// No memory for the task just now: what is queued waits, and the next save or flush tries again.
static void inwKick() { if (inw_task) xTaskNotifyGive(inw_task); }

static bool inwQueueBlob(FILESYSTEM* fs, const char* path, const uint8_t* src, uint8_t len) {
  inwStartTask();
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  if (!inw_blobs) inw_blobs = (InwBlob*)ps_calloc(INW_BLOBS, sizeof(InwBlob));
  InwBlob* slot = nullptr;
  if (inw_blobs) {
    for (int i = 0; i < INW_BLOBS && !slot; i++) if (inw_blobs[i].used && !strcmp(inw_blobs[i].path, path)) slot = &inw_blobs[i];
    for (int i = 0; i < INW_BLOBS && !slot; i++) if (!inw_blobs[i].used) slot = &inw_blobs[i];
    // Full, and this is a delete: it takes the place of a waiting write, which is only dropped
    // (below). Handed back to the caller it was a second of standing still on the loop.
    if (!len) for (int i = 0; i < INW_BLOBS && !slot; i++) if (inw_blobs[i].len) slot = &inw_blobs[i];
    if (slot) {
      inw_blob_fs = fs;
      strlcpy(slot->path, path, sizeof(slot->path));
      if (len) memcpy(slot->data, src, len);
      slot->len = len; slot->used = true;
    }
  }
  xSemaphoreGive(inw_mx);
  // Queue full: drop this one rather than write it on the loop (that stalled the
  // screen). A blob is only the contact's last raw advert, kept for sharing it;
  // the copy already on flash, a little older, does that job just as well.
  if (!slot) return len && inw_blobs != nullptr;    // (a delete isn't dropped: the caller does it)
  inwKick();
  return true;
}

// Forgetting a contact deletes its blob; a queued write must not bring it back.
static void inwDropBlob(const char* path) {
  if (!inw_mx || !inw_blobs) return;
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  for (int i = 0; i < INW_BLOBS; i++) if (inw_blobs[i].used && !strcmp(inw_blobs[i].path, path)) inw_blobs[i].used = false;
  xSemaphoreGive(inw_mx);
}

static int inwQueuedBlob(const char* path, uint8_t* dest) {
  if (!inw_mx || !inw_blobs) return -1;
  int len = -1;
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  for (int i = 0; i < INW_BLOBS; i++)
    if (inw_blobs[i].used && !strcmp(inw_blobs[i].path, path)) { memcpy(dest, inw_blobs[i].data, inw_blobs[i].len); len = inw_blobs[i].len; break; }
  xSemaphoreGive(inw_mx);
  return len;
}

static void inwSubmit(FILESYSTEM* fs, const char* path, uint8_t* buf, size_t len) {
  inwStartTask();
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  InwJob* slot = nullptr;
  for (auto& q : inw_q) if (q.buf && !strcmp(q.path, path)) slot = &q;       // replace a queued one
  if (!slot) for (auto& q : inw_q) if (!q.buf) { slot = &q; break; }
  if (slot) {
    if (slot->buf) free(slot->buf);
    slot->fs = fs; strlcpy(slot->path, path, sizeof(slot->path)); slot->buf = buf; slot->len = len;
  }
  xSemaphoreGive(inw_mx);
  if (!slot) { free(buf); Serial.printf("[save] %s dropped: queue full\n", path); return; }
  inwKick();
}

// For our own files (src/history.cpp): whole-file replace and append, both
// written by the task. Replace copies the data, so the caller's buffer is free.
bool inwQueueReplace(const char* path, const uint8_t* data, size_t len) {
  uint8_t* b = (uint8_t*)ps_malloc(len ? len : 1);
  if (!b) return false;
  if (len) memcpy(b, data, len);
  inwSubmit(&SPIFFS, path, b, len);
  return true;
}

bool inwQueueAppend(const char* path, const uint8_t* data, size_t len) {
  inwStartTask();
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  bool ok = false;
  if (!inw_app_len || !strcmp(inw_app_path, path)) {
    if (inw_app_len + len > inw_app_cap) {
      size_t nc = inw_app_cap ? inw_app_cap * 2 : 4096;
      while (nc < inw_app_len + len) nc *= 2;
      uint8_t* nb = (uint8_t*)ps_realloc(inw_app_buf, nc);
      if (nb) { inw_app_buf = nb; inw_app_cap = nc; }
    }
    if (inw_app_len + len <= inw_app_cap) {
      strlcpy(inw_app_path, path, sizeof(inw_app_path));
      memcpy(inw_app_buf + inw_app_len, data, len);
      inw_app_len += len;
      ok = true;
    }
  }
  xSemaphoreGive(inw_mx);
  if (ok) inwKick();
  return ok;
}

// A write-only Stream into PSRAM, for MeshCore's prefs serializer: the JSON is
// built in memory and handed to the background writer instead of being written
// field by field through SPIFFS on the UI loop.
class InwStreamBuf : public Stream {
public:
  uint8_t* data = nullptr;
  size_t len = 0, cap = 0;
  bool bad = false;
  ~InwStreamBuf() { free(data); }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* p, size_t n) override {
    if (bad) return 0;
    if (len + n > cap) {
      size_t nc = cap ? cap * 2 : 1024;
      while (nc < len + n) nc *= 2;
      uint8_t* nb = (uint8_t*)ps_realloc(data, nc);
      if (!nb) { bad = true; return 0; }
      data = nb; cap = nc;
    }
    memcpy(data + len, p, n); len += n;
    return n;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
};

// Throws away anything queued for a file that is about to be deleted, and waits for one
// being written right now: it would come back a moment after it was removed - a log with
// two messages in it, in the place the rewritten one was about to take.
void inwDropPath(const char* path) {
  if (!inw_mx) return;
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  for (auto& q : inw_q) if (q.buf && !strcmp(q.path, path)) { free(q.buf); q = InwJob{}; }
  if (inw_app_len && !strcmp(inw_app_path, path)) { free(inw_app_buf); inw_app_buf = nullptr; inw_app_len = inw_app_cap = 0; }
  xSemaphoreGive(inw_mx);
  const uint32_t t0 = millis();
  while (!strcmp(inw_now, path) && millis() - t0 < 30000) { inw_user_busy = false; delay(10); }
}

// Everything queued is on flash when this returns true.
void inwBeforeFlush();                  // src/history.cpp
bool inwStoreFlush(uint32_t ms) {
  inwBeforeFlush();
  if (!inw_mx) return true;
  const uint32_t t0 = millis();
  for (;;) {
    inwStartTask();                      // if it couldn't be made before
    xSemaphoreTake(inw_mx, portMAX_DELAY);
    bool idle = !inw_busy && !inw_app_len;
    for (auto& q : inw_q) if (q.buf) idle = false;
    // Advert blobs still queued don't count (as on the T-Deck): a busy mesh queues them
    // faster than this store writes them, so "save" could never answer ok and a power
    // off took its whole 45 s. One being written right now is inw_busy, above.
    xSemaphoreGive(inw_mx);
    inw_user_busy = false;               // a flush means "now": don't wait for a lull
    if (idle) return true;
    if (millis() - t0 > ms) return false;
    delay(20);
  }
}

// Hold the queue mutex across CPU light sleep so the background writer cannot
// start flash/cache work on the other core between the idle check and sleep.
bool inwStoreBeginSleep() {
  if (!inw_mx) return true;
  if (xSemaphoreTake(inw_mx, 0) != pdTRUE) return false;
  bool idle = !inw_busy && !inw_app_len;
  for (auto& q : inw_q) if (q.buf) idle = false;
  if (inw_blobs) for (int i = 0; i < INW_BLOBS; i++) if (inw_blobs[i].used) idle = false;
  if (!idle) xSemaphoreGive(inw_mx);
  return idle;
}
void inwStoreEndSleep() { if (inw_mx) xSemaphoreGive(inw_mx); }

// Called from the loop: reports saves the task has finished.
void inwStoreTick() {
  if (inw_log_bad) { inw_log_bad = false; inwLogBroken(); }
  if (!inw_mx || !inw_done_n) return;
  InwDone done[10]; uint8_t n;
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  n = inw_done_n; memcpy(done, inw_done, sizeof(InwDone) * n); inw_done_n = 0;
  xSemaphoreGive(inw_mx);
  for (uint8_t i = 0; i < n; i++) if (done[i].ok) inwStoreSaved(done[i].path, done[i].bytes); else inwStoreFailed(done[i].path);
}

// Reads a store file into PSRAM in one go and serves the loader's many small
// field reads from memory: 1093 contacts are ~13,000 reads, each a trip through
// SPIFFS, which made loading contacts a large part of the boot. If PSRAM is
// short it falls back to reading the file directly, exactly as before.
uint8_t* storeSlurp(const char* path, size_t& len);      // src/dataio.cpp

// A file already read into memory, as the Stream MeshCore's own readers take.
class InwMemStream : public Stream {
  const uint8_t* _p; size_t _n, _at = 0;
public:
  InwMemStream(const uint8_t* p, size_t n) : _p(p), _n(n) {}
  int available() override { return (int)(_n - _at); }
  int read() override { return _at < _n ? _p[_at++] : -1; }
  int peek() override { return _at < _n ? _p[_at] : -1; }
  size_t readBytes(char* b, size_t n) override {
    if (n > _n - _at) n = _n - _at;
    memcpy(b, _p + _at, n); _at += n;
    return n;
  }
  size_t write(uint8_t) override { return 0; }
  void flush() override {}
};

struct InwReadFile {
  File f;
  uint8_t* buf = nullptr;
  size_t len = 0, pos = 0;
  template <class Open> InwReadFile(const char* path, Open open) {
    buf = storeSlurp(path, len);                  // one scan of the store, not two
    if (buf) return;
    f = open();
    if (!f) return;
    len = f.size();
    buf = len ? (uint8_t*)ps_malloc(len) : nullptr;
    if (buf && f.read(buf, len) == len) { f.close(); return; }
    free(buf); buf = nullptr; f.seek(0);          // couldn't: read it the old way
  }
  ~InwReadFile() { free(buf); }
  explicit operator bool() { return buf || (bool)f; }
  size_t read(uint8_t* p, size_t n) {
    if (!buf) return f.read(p, n);
    if (pos >= len) return 0;
    if (n > len - pos) n = len - pos;
    memcpy(p, buf + pos, n); pos += n;
    return n;
  }
  size_t position() { return buf ? pos : f.position(); }
  bool seek(size_t p) { if (!buf) return f.seek(p); if (p > len) return false; pos = p; return true; }
  size_t size() { return buf ? len : f.size(); }
  void close() { if (buf) { free(buf); buf = nullptr; } else f.close(); }
};

struct InwBufFile {
  const char* path;
  uint8_t* buf = nullptr;
  size_t len = 0, cap = 0;
  bool bad = false;
  explicit InwBufFile(const char* p) : path(p) {}
  explicit operator bool() { return true; }
  size_t write(const uint8_t* p, size_t n) {
    if (bad) return 0;
    if (len + n > cap) {
      size_t nc = cap ? cap * 2 : 32768;
      while (nc < len + n) nc *= 2;
      uint8_t* nb = (uint8_t*)ps_realloc(buf, nc);
      if (!nb) { bad = true; return 0; }
      buf = nb; cap = nc;
    }
    memcpy(buf + len, p, n);
    len += n;
    return n;
  }
  // Hands the finished file to the background writer, or throws it away.
  bool submit(FILESYSTEM* fs, bool ok) {
    if (ok && !bad && !buf) buf = (uint8_t*)malloc(1);   // nothing to save is still a save: an empty file
    ok = ok && !bad && buf;
    if (ok) inwSubmit(fs, path, buf, len);
    else { free(buf); Serial.printf("[save] %s not written: building it failed\n", path); }
    buf = nullptr;
    return ok;
  }
};
'''


def patch_save(src, name, path, label):
    start = src.index("void DataStore::%s(" % name)
    end = src.index("\n}\n", start) + 3
    body = src[start:end]
    body = body.replace('File file = openWrite(_getContactsChannelsFS(), "%s");' % path,
                        'InwBufFile file("%s");\n'
                        '  bool inw_ok = true;' % path, 1)
    body = body.replace("if (!success) break; // write failed",
                        "if (!success) { inw_ok = false; break; } // write failed")
    body = re.sub(r"file\.close\(\);\n  \}\n\}\n$",
                  'file.submit(_getContactsChannelsFS(), inw_ok);\n  }\n}\n', body)
    return src[:start] + body + src[end:]


def patch_load(src):
    """A short read before the end of /contacts3 used to end the load as if it were
    EOF. The shortened list then got saved back, losing every contact after the
    hiccup. Retry the record, then skip only that record, and stop at the real end."""
    start = src.index("void DataStore::loadContacts(")
    end = src.index("\n}\n", start) + 3
    body = src[start:end]
    old_loop = "      bool full = false;\n      while (!full) {\n"
    old_eof = "        if (!success) break; // EOF\n"
    old_open = 'File file = openRead(_getContactsChannelsFS(), "/contacts3");'
    if body.count(old_loop) != 1 or body.count(old_eof) != 1 or body.count(old_open) != 1:
        raise SystemExit("patch_meshcore.py: DataStore::loadContacts changed upstream, patch did not apply")
    body = body.replace(old_open, 'InwReadFile file("/contacts3", [&] { return openRead(_getContactsChannelsFS(), "/contacts3"); });')
    body = body.replace(old_loop,
                        "      bool full = false;\n"
                        "      uint8_t inw_retries = 0;\n"
                        "      while (!full) {\n"
                        "        const size_t inw_rec = file.position();\n")
    body = body.replace(old_eof,
                        "        if (!success) {\n"
                        "          if (inw_rec + 152 <= file.size() && inw_retries++ < 3) { file.seek(inw_rec); continue; }\n"
                        "          if (inw_rec + 152 <= file.size()) {\n"
                        "            Serial.printf(\"[store] unreadable contact record at %u, skipped\\n\", (unsigned)inw_rec);\n"
                        "            inw_retries = 0; file.seek(inw_rec + 152); continue;\n"
                        "          }\n"
                        "          break; // the real end of the file\n"
                        "        }\n"
                        "        inw_retries = 0;\n")
    return src[:start] + body + src[end:]


def patch_start_reads(src):
    """The start's own reads. Each one asked for its file by name two to four times, and a name
    is a search of the whole store: some 2 s of a start with 2000 contacts went on 13 of them
    (measured: "radio" 3.0 s, of which the radio itself 0.1 s). storeSlurp() opens by the page
    the start's one listing gave. Whatever it can't read whole goes the old way: a key that
    can't be read must never be taken for no key, or MeshCore makes a new one."""
    def once(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise SystemExit("patch_meshcore.py: DataStore start-up reads changed upstream, patch did not apply: " + old[:50])
        src = src.replace(old, new)
    # SPIFFS has no folders: this only searched the store for one, twice.
    once('  _fs->mkdir("/bl");\n', '')
    once('  return identity_store.load("_main", identity);\n',
         '  { size_t n = 0;\n'
         '    uint8_t* b = storeSlurp("/identity/_main.id", n);\n'
         '    if (b && n >= PUB_KEY_SIZE + PRV_KEY_SIZE) {\n'
         '      InwMemStream s(b, n);\n'
         '      const bool ok = identity.readFrom(s);\n'
         '      memset(b, 0, n); free(b);\n'
         '      if (ok) return true;\n'
         '    } else free(b); }\n'
         '  return identity_store.load("_main", identity);\n')
    once('void DataStore::loadPrefs(NodePrefs& prefs) {\n',
         'void DataStore::loadPrefs(NodePrefs& prefs) {\n'
         '  { size_t n = 0;\n'
         '    if (uint8_t* b = storeSlurp("/prefs.json", n)) {\n'
         '      InwMemStream s(b, n);\n'
         '      prefs.loadSerial(s);\n'
         '      free(b);\n'
         '      return;\n'
         '    } }\n')
    once('    File file = openRead(_getContactsChannelsFS(), "/channels2");\n',
         '    InwReadFile file("/channels2", [&] { return openRead(_getContactsChannelsFS(), "/channels2"); });\n')
    return src


def patch_datastore(src):
    anchor = src.index("static File openWrite(")
    anchor = src.index("\n}\n", anchor) + 3
    src = src[:anchor] + HELPER + src[anchor:]
    src = patch_save(src, "saveContacts", "/contacts3", "saving contacts")
    src = patch_save(src, "saveChannels", "/channels2", "saving channels")
    src = patch_load(src)
    src = patch_start_reads(src)
    # Advert blobs (ESP32 branch: one file per contact under /bl): writes go to
    # the background writer; reads see a queued write before the file.
    old_put = "  File f = openWrite(_fs, path);\n  if (f) {\n    int n = f.write(src_buf, len);"
    old_get = "  if (_fs->exists(path)) {\n    File f = openRead(_fs, path);"
    if src.count(old_put) != 1 or src.count(old_get) != 1:
        raise SystemExit("patch_meshcore.py: DataStore blob functions changed upstream, patch did not apply")
    src = src.replace(old_put, "  if (inwQueueBlob(_fs, path, src_buf, len)) return true;   // INW: written in the background\n" + old_put)
    src = src.replace(old_get, "  { const int q = inwQueuedBlob(path, dest_buf); if (q >= 0) return (uint8_t)q; }   // INW: not on flash yet\n" + old_get)
    # Prefs: serialize into memory, write in the background (falls back to the
    # direct write if memory or the queue says no).
    old_prefs = ('bool DataStore::savePrefs(NodePrefs& _prefs) {\n'
                 '  File file = openWrite(_fs, "/prefs.json");\n')
    if src.count(old_prefs) != 1:
        raise SystemExit("patch_meshcore.py: DataStore::savePrefs changed upstream, patch did not apply")
    src = src.replace(old_prefs,
                      'bool DataStore::savePrefs(NodePrefs& _prefs) {\n'
                      '  {  // INW: built in PSRAM, written by the background task\n'
                      '    InwStreamBuf buf;\n'
                      '    if (_prefs.saveSerial(buf) && !buf.bad && inwQueueReplace("/prefs.json", buf.data, buf.len)) return true;\n'
                      '  }\n'
                      '  File file = openWrite(_fs, "/prefs.json");\n')
    d = src.index("bool DataStore::deleteBlobByKey(", src.index(old_put))
    old_del = "  _fs->remove(path);"
    e = src.index(old_del, d)
    # With the contact list full every new node pushes out the oldest, and deleting its
    # file here, on the loop, was a stall of a second each time (T-Deck, 2026-12-21).
    src = src[:e] + ("  if (inwQueueBlob(_fs, path, nullptr, 0)) return true;   // INW: deleted in the background\n"
                     "  inwDropBlob(path);   // INW: a queued write would recreate it\n") + src[e:]
    if src.count("file.submit(") != 2 or src.count("InwBufFile file(") != 2 or src.count("inw_ok = false; break;") != 2:
        raise SystemExit("patch_meshcore.py: DataStore.cpp changed upstream, patch did not apply")
    return src


def patch_sleep_deadline(src):
    # Keep hasPendingWork's existing meaning for every official caller. Publish
    # its private contacts deadline to the app on the same main-loop thread.
    old = ("bool MyMesh::hasPendingWork() const {\n"
           "  return _mgr->getOutboundTotal() > 0 || dirty_contacts_expiry != 0;\n}")
    new = ("bool MyMesh::hasPendingWork() const {\n"
           "  inwNoteContactSaveDeadline(dirty_contacts_expiry);\n"
           "  return _mgr->getOutboundTotal() > 0 || dirty_contacts_expiry != 0;\n}")
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: contacts sleep deadline hook did not apply")
    return src.replace(old, new)


def patch_mymesh(src):
    # Two kinds of contact change. Routine churn - a known node's advert, a new
    # path to someone, a sync_since bump - happens every few seconds on a busy
    # mesh with 1500 contacts, and each one used to schedule a rewrite of the whole
    # 230 KB file two minutes out, so it was rewritten every two minutes, ~28 s of
    # flash writes each time, freezing PSRAM (and the screen) while it ran. That
    # now waits 20 minutes. Anything someone did (add, edit, remove, reset a path)
    # still saves within 2 minutes, pulling a pending routine save in with it.
    # Power off, restart and a flat battery always save whatever is pending.
    src = re.sub(r"#define LAZY_CONTACTS_WRITE_DELAY\s+\d+",
                 ("#define LAZY_CONTACTS_WRITE_DELAY       %d\n"
                  "#define INW_ROUTINE_SAVE_MS             %d\n"
                  "#define INW_SAVE_ROUTINE() do { if (!dirty_contacts_expiry) "
                  "dirty_contacts_expiry = futureMillis(INW_ROUTINE_SAVE_MS); } while (0)\n"
                  "#define INW_SAVE_SOON() do { unsigned long inw_s = futureMillis(LAZY_CONTACTS_WRITE_DELAY); "
                  "if (!dirty_contacts_expiry || (long)(dirty_contacts_expiry - inw_s) > 0) "
                  "dirty_contacts_expiry = inw_s; } while (0)") % (SAVE_BATCH_MS, ROUTINE_SAVE_MS), src)
    old = "dirty_contacts_expiry = futureMillis(LAZY_CONTACTS_WRITE_DELAY);"
    n = src.count(old)
    routine = [
        (r"if \(!is_new\) dirty_contacts_expiry = futureMillis\(LAZY_CONTACTS_WRITE_DELAY\);",
         "if (!is_new) INW_SAVE_ROUTINE();"),
        (r"(// NOTE: app may not be connected\s*\n\s*)dirty_contacts_expiry = futureMillis\(LAZY_CONTACTS_WRITE_DELAY\);",
         r"\1INW_SAVE_ROUTINE();"),
        (r"(// from\.sync_since change needs to be persisted\s*\n\s*)dirty_contacts_expiry = futureMillis\(LAZY_CONTACTS_WRITE_DELAY\);",
         r"\1INW_SAVE_ROUTINE();"),
    ]
    for pat, rep in routine:
        src, k = re.subn(pat, rep, src)
        if k != 1:
            raise SystemExit("patch_meshcore.py: MyMesh.cpp routine save site changed upstream: " + pat[:40])
    src = src.replace(old, "INW_SAVE_SOON();")
    if n < 5 or str(SAVE_BATCH_MS) not in src or src.count("INW_SAVE_ROUTINE();") != 3:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp changed upstream, patch did not apply")
    # (Saves used to be held until the screen was off, because they froze the UI.
    # They are written in the background now, so they go when they come due.)
    if "if (dirty_contacts_expiry && millisHasNowPassed(dirty_contacts_expiry)) {" not in src:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp lazy save changed upstream, patch did not apply")
    # The device-info frame carries MAX_CONTACTS / 2 in one byte; past 510 it
    # wraps (1000 read as 488, 2000 as 464). Cap it instead.
    old = "out_frame[i++] = MAX_CONTACTS / 2;"
    if old in src:
        src = src.replace(old, "out_frame[i++] = (MAX_CONTACTS / 2) > 255 ? 255 : (MAX_CONTACTS / 2);")
    # Bluetooth pairing PIN. Without MeshCore's DISPLAY_CLASS (our UI is our own),
    # every pager fell back to the well-known 123456, so anyone in radio range could
    # pair and read or send messages. Give each pager its own random PIN the first
    # time, saved so a paired phone keeps working; Settings > Bluetooth shows it.
    old = "_active_ble_pin = BLE_PIN_CODE; // otherwise static pin"
    if src.count(old) != 2:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp BLE pin code changed upstream, patch did not apply")
    src = src.replace(old, "_prefs.ble_pin = 100000 + (esp_random() % 900000); savePrefs(); "
                           "_active_ble_pin = _prefs.ble_pin; // INW: per-pager random PIN, not 123456")
    # Path hash size defaults to 2 bytes (mode 1). MeshCore's default is 1 byte,
    # which collides on a mesh this size. Only the default: a saved choice, or one
    # made from the phone app, still wins when prefs load over it.
    old = "_prefs.tx_power_dbm = LORA_TX_POWER;"
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp prefs defaults changed upstream, patch did not apply")
    src = src.replace(old, old + " _prefs.path_hash_mode = 1; // INW: 2-byte path hashes")
    # Region scopes: while a command from the phone app is handled, what the node
    # sends is the app's and takes the app's scope, exactly as MeshCore does; the
    # rest of the time it follows this firmware's own settings (src/regions.h,
    # InwNode::sendFloodScoped). The app's scope override would otherwise stay
    # set and ride along on the pager's own messages after the app goes away.
    old = "    handleCmdFrame(len);\n  } else if (_iter_started"
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp command frame call changed upstream, patch did not apply")
    src = src.replace(old, "    inwAppFrame(true); handleCmdFrame(len); inwAppFrame(false);   // INW: the app's sends\n"
                           "  } else if (_iter_started")
    # GitHub issue #9: the adverts MeshCore builds itself (the zero-hop advert, the app's
    # "send advert", the timed ones) carry the position rounded to Settings > position
    # accuracy, the same as InwNode::advertFlood (src/main.cpp inwLocShare).
    old = "createSelfAdvert(_prefs.node_name, sensors.node_lat, sensors.node_lon)"
    if src.count(old) < 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp self advert changed upstream, patch did not apply")
    src = src.replace(old, "createSelfAdvert(_prefs.node_name, inwLocLat(), inwLocLon())")
    # The clock after a restart: MeshCore sets it to "newest contact change + 1 s" on every
    # start, even over a right time just read from the pager's clock chip - and that write
    # goes on into the chip (target.h onSet), so the pager came back up to whenever a
    # contact last changed, minutes or days ago (help desk, pager 1.2.8, 2026-10-12;
    # reproduced 2026-10-16: 25 minutes back after the reset button, Wi-Fi off). Now it
    # only ever moves the clock forward: a real time already set is kept.
    old = "  bootstrapRTCfromContacts();\n"
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp clock bootstrap changed upstream, patch did not apply")
    src = src.replace(old,
        "  { const uint32_t inw_t0 = getRTCClock()->getCurrentTime();   // INW: forward only\n"
        "    bootstrapRTCfromContacts();\n"
        "    if (inw_t0 > 1735689600UL && getRTCClock()->getCurrentTime() < inw_t0) getRTCClock()->setCurrentTime(inw_t0); }\n")
    # An answer as long as a packet carries (172 bytes past its tag) is up to 4 more than the
    # frame it is handed to the phone in: they went over whatever stands behind it in memory
    # (sim/rx_test.cpp).
    old = ("    memcpy(&out_frame[i], &data[4], len - 4);\n"
           "    i += (len - 4);\n")
    if src.count(old) != 3:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp answers for the phone changed upstream, patch did not apply")
    src = src.replace(old, "    { const int inw_n = min((int)len - 4, MAX_FRAME_SIZE - i); memcpy(&out_frame[i], &data[4], inw_n); i += inw_n; }   // INW: no more than fits\n")
    old = '#include "MyMesh.h"\n'
    if not src.startswith(old):
        raise SystemExit("patch_meshcore.py: MyMesh.cpp includes changed upstream, patch did not apply")
    src = old + ("void inwAppFrame(bool on);   // INW: src/node.cpp\n"
                 "void inwNoteContactSaveDeadline(unsigned long at);   // INW: sleep scheduler\n"
                 "double inwLocLat(); double inwLocLon();   // INW: src/main.cpp, rounded position\n") + src[len(old):]
    return patch_sleep_deadline(src)


def patch_radiolib_wrappers(src):
    # The radio raises DIO1 for "packet received" / "send finished", and its rising
    # edge sets a private flag here. If that edge is ever missed (seen with ECO's light
    # sleep, and the same "deaf until reboot" was reported before ECO existed), DIO1
    # stays high, no new edge ever comes, and receive waits for ever. These let the
    # app see the flag and set it (src/main.cpp radioIrqWatch).
    old = '#include "RadioLibWrappers.h"\n'
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: RadioLibWrappers.cpp include changed upstream, patch did not apply")
    src = src.replace(old, '#include <helpers/radiolib/RadioLibWrappers.h>\n')
    marker = "void RadioLibWrapper::begin() {"
    if src.count(marker) != 1:
        raise SystemExit("patch_meshcore.py: RadioLibWrapper::begin changed upstream, patch did not apply")
    hooks = ("// INW: see patch_radiolib_wrappers in tools/patch_meshcore.py\n"
             "bool inwRadioFlagPending() { return (state & STATE_INT_READY) != 0; }\n"
             "void inwRadioKick() { state |= STATE_INT_READY; }\n"
             "// The chip was found in standby while state says RX: idle makes recvRaw start receive.\n"
             "void inwRadioSetIdle() { if ((state & ~STATE_INT_READY) == STATE_RX) state = STATE_IDLE; }\n"
             "// What MeshCore thinks the radio is doing (0 idle, 1 rx, 3 sending; +16 flag pending).\n"
             "unsigned char inwRadioState() { return state; }\n\n")
    return src.replace(marker, hooks + marker)


INW_PEER_MATCHES = 64   # 2000 contacts / 256 key bytes = ~8 per byte; 64 is far past any real tail

PEER_SEARCH = r'''// --- INW: every same-byte contact is a candidate, best first (tools/patch_meshcore.py) ---
// A DM/ack/path names its sender by one key byte. Stock MeshCore kept the first
// 8 contacts with that byte, in table order, so with ~2000
// contacts a recently added one was never tried and its messages were dropped.
// Mesh::onRecvPacket tries the list in order and stops at the first whose secret
// checks out, so favourites and the most recently heard (lastmod, our clock) go
// first: the sender is nearly always tried first, which keeps the cost (one
// key exchange per contact per boot, cached in ContactInfo, plus a MAC check
// per try) and the chance of a 2-byte MAC matching the wrong contact low.
#define INW_PEER_MATCHES %d
static int inw_peer_matches[INW_PEER_MATCHES];   // contact indexes, best first

static bool inwPeerBefore(const ContactInfo& a, const ContactInfo& b) {
  bool fa = (a.flags & 0x01) != 0, fb = (b.flags & 0x01) != 0;   // 0x01 = favourite
  if (fa != fb) return fa;
  return a.lastmod > b.lastmod;
}

static int inwPeerSlot(int idx) {
  return (idx >= 0 && idx < INW_PEER_MATCHES) ? inw_peer_matches[idx] : -1;
}

int BaseChatMesh::searchPeersByHash(const uint8_t* hash) {
  int n = 0;
  for (int i = 0; i < num_contacts; i++) {
    if (!contacts[i].id.isHashMatch(hash)) continue;
    int at = n;   // sorted insert; ties keep table order
    while (at > 0 && inwPeerBefore(contacts[i], contacts[inw_peer_matches[at - 1]])) at--;
    if (at >= INW_PEER_MATCHES) continue;   // full, and worse than every kept one
    int last = (n < INW_PEER_MATCHES) ? n++ : INW_PEER_MATCHES - 1;   // full: the worst drops off
    for (int k = last; k > at; k--) inw_peer_matches[k] = inw_peer_matches[k - 1];
    inw_peer_matches[at] = i;
  }
  return n;
}
''' % INW_PEER_MATCHES


def patch_basechatmesh(src):
    # See the BaseChatMesh.cpp note at the top. matching_peer_indexes is a private
    # array of MAX_SEARCH_RESULTS (8) in BaseChatMesh.h, which a build middleware
    # can't resize (headers aren't build nodes), so the .cpp keeps its own list.
    # Every use of the old array is in this file; the patch fails loudly if not.
    pat = re.compile(r"int BaseChatMesh::searchPeersByHash\(const uint8_t\* hash\) \{\n"
                     r".*?\n\}\n", re.S)
    if len(pat.findall(src)) != 1 or "MAX_SEARCH_RESULTS" not in pat.search(src).group(0):
        raise SystemExit("patch_meshcore.py: BaseChatMesh::searchPeersByHash changed upstream, patch did not apply")
    src = pat.sub(lambda m: PEER_SEARCH, src)
    uses = re.findall(r"matching_peer_indexes\[(\w+)\]", src)
    if sorted(uses) != ["peer_idx", "sender_idx", "sender_idx"]:
        raise SystemExit("patch_meshcore.py: BaseChatMesh uses of matching_peer_indexes changed upstream (%r), patch did not apply" % uses)
    src = re.sub(r"matching_peer_indexes\[(\w+)\]", r"inwPeerSlot(\1)", src)
    # A contact being imported: its advert is handled as if just heard and let go in the next
    # line, so its signature is checked right there (patch_mesh).
    old = "    onRecvPacket(_pendingLoopback);  // loop-back, as if received over radio\n"
    if src.count(old) != 1 or src.count("onRecvPacket(") != 1:
        raise SystemExit("patch_meshcore.py: BaseChatMesh loop-back changed upstream, patch did not apply")
    src = src.replace(old, "    inwVerifyInline(true); " + old.strip() + "\n    inwVerifyInline(false);\n")
    marker = "int BaseChatMesh::searchPeersByHash("
    src = src.replace(marker, "void inwVerifyInline(bool on);   // INW: Mesh.cpp\n" + marker, 1)
    return src


# An advert is signed, and checking the signature is some 0.1 s of arithmetic at 240 MHz and
# 0.2 s and more at the 80 MHz of a dark screen: per advert, on the loop, with the radio, the
# keys and the drawing all waiting. It needs nothing but the packet, so a task on the other
# core does it and the loop takes the packet up again when it's done.
ADVERT_TASK = r'''#include <Arduino.h>
namespace mesh {
// --- INW: the advert signature check, off the loop (tools/patch_meshcore.py) ---
struct InwVerify {
  Packet* pkt; Identity id; uint8_t sig[SIGNATURE_SIZE];
  uint8_t msg[PUB_KEY_SIZE + 4 + MAX_ADVERT_DATA_SIZE]; int len; bool ok;
};
static InwVerify inw_v;
static volatile uint8_t inw_vs = 0;     // 0 free, 1 being checked, 2 checked
static TaskHandle_t inw_vt = nullptr;
static bool inw_inline = false;         // a contact being imported: its packet is let go right after

static void inwVerifyTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (inw_vs != 1) continue;
    inw_v.ok = inw_v.id.verify(inw_v.sig, inw_v.msg, inw_v.len);
    __sync_synchronize();
    inw_vs = 2;
  }
}

// false: check it here (the task has one already, or couldn't be made).
static bool inwVerifyLater(Packet* pkt, const Identity& id, const uint8_t* sig, const uint8_t* msg, int len) {
  if (inw_inline || inw_vs) return false;
  if (!inw_vt && xTaskCreatePinnedToCore(inwVerifyTask, "advert", 4096, nullptr, 1, &inw_vt, 0) != pdPASS) { inw_vt = nullptr; return false; }
  inw_v.pkt = pkt; inw_v.id = id; inw_v.len = len;
  memcpy(inw_v.sig, sig, SIGNATURE_SIZE);
  memcpy(inw_v.msg, msg, len);
  __sync_synchronize();
  inw_vs = 1;
  xTaskNotifyGive(inw_vt);
  return true;
}
}
void inwVerifyInline(bool on) { mesh::inw_inline = on; }
'''


def patch_mesh(src):
    def once(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise SystemExit("patch_meshcore.py: Mesh.cpp changed upstream, patch did not apply: " + old[:50])
        src = src.replace(old, new)
    once('#include "Mesh.h"\n', '#include <Mesh.h>\n' + ADVERT_TASK)
    once("          is_ok = id.verify(signature, message, msg_len);\n",
         "          if (inwVerifyLater(pkt, id, signature, message, msg_len)) return ACTION_MANUAL_HOLD;   // on in Mesh::loop()\n"
         "          is_ok = id.verify(signature, message, msg_len);\n")
    # A TRACE without its nine bytes of beginning (anyone can send one): the rest of it came out
    # as 247 bytes, and hashes were read from past the packet's end.
    once("    if (pkt->path_len < MAX_PATH_SIZE) {\n      uint8_t i = 0;\n      uint32_t trace_tag;\n",
         "    if (pkt->path_len < MAX_PATH_SIZE && pkt->payload_len >= 9) {   // INW\n      uint8_t i = 0;\n      uint32_t trace_tag;\n")
    # A path said to be longer than the packet it came in: what is left of the packet came out
    # below nothing, as some 200 bytes, and was read and copied from past its end (sim/rx_test.cpp).
    once("                uint8_t* path = &data[k]; k += hash_size*hash_count;\n",
         "                uint8_t* path = &data[k]; k += hash_size*hash_count;\n"
         "                if (k >= len) break;   // INW\n")
    # What the ADVERT case and Dispatcher::processRecvPacket do next, once the check is back.
    once("void Mesh::loop() {\n  Dispatcher::loop();\n",
         "void Mesh::loop() {\n  Dispatcher::loop();\n"
         "  if (inw_vs == 2) {   // INW\n"
         "    __sync_synchronize();\n"
         "    Packet* pkt = inw_v.pkt;\n"
         "    const Identity id = inw_v.id;\n"
         "    const bool ok = inw_v.ok;\n"
         "    inw_vs = 0;\n"
         "    DispatcherAction action = ACTION_RELEASE;\n"
         "    if (ok) {\n"
         "      uint32_t timestamp;\n"
         "      memcpy(&timestamp, &pkt->payload[PUB_KEY_SIZE], 4);\n"
         "      const int at = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;\n"
         "      int len = pkt->payload_len - at;\n"
         "      if (len > MAX_ADVERT_DATA_SIZE) len = MAX_ADVERT_DATA_SIZE;\n"
         "      onAdvertRecv(pkt, id, timestamp, &pkt->payload[at], len);\n"
         "      action = routeRecvPacket(pkt);\n"
         "    }\n"
         "    if (action == ACTION_RELEASE) _mgr->free(pkt);\n"
         "    else if (action != ACTION_MANUAL_HOLD) _mgr->queueOutbound(pkt, (action >> 24) - 1, futureMillis(action & 0xFFFFFF));\n"
         "  }\n")
    return src


def make_middleware(fname, fn):
    def middleware(env, node):
        src_path = node.srcnode().get_abspath()
        out_dir = os.path.join(env.subst("$BUILD_DIR"), "inw_patched")
        out_path = os.path.join(out_dir, fname)
        src = open(src_path, encoding="utf-8").read().replace("\r\n", "\n")
        src = fn(src)
        os.makedirs(out_dir, exist_ok=True)
        if not os.path.exists(out_path) or open(out_path, encoding="utf-8").read() != src:
            open(out_path, "w", encoding="utf-8").write(src)
        print("patch_meshcore.py: patched %s" % fname)
        return env.File(out_path)
    return middleware


env.AddBuildMiddleware(make_middleware("DataStore.cpp", patch_datastore), "*/companion_radio/DataStore.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("MyMesh.cpp", patch_mymesh), "*/companion_radio/MyMesh.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("RadioLibWrappers.cpp", patch_radiolib_wrappers), "*/radiolib/RadioLibWrappers.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("BaseChatMesh.cpp", patch_basechatmesh), "*/helpers/BaseChatMesh.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("Mesh.cpp", patch_mesh), "*/MeshCore/src/Mesh.cpp")  # noqa: F821
