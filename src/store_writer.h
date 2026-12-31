// --- INW: buffered, atomic store writes, off the UI loop ---
// Put into MeshCore's DataStore.cpp by tools/patch_meshcore.py; the storage tests run the same
// code (sim/hw_node.cpp).
//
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
#include <sys/stat.h>
void inwStoreSaved(const char* path, size_t bytes);
void inwStoreFailed(const char* path);
void inwLogBroken();                    // src/history.cpp

struct InwJob { char path[24]; uint8_t* buf; size_t len; uint32_t at; };   // at: since when it waits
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
static uint32_t inw_app_at = 0;         // since when the first of them waits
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
// looking shows up as dropped frames. The loop tells us when someone is at it,
// and writes wait for a lull - each kind for as long as it safely can: the
// message log a minute, everything else three, advert blobs (which
// only matter for sharing a contact) indefinitely.
static volatile bool inw_user_busy = false;
void inwSetUserBusy(bool busy) { inw_user_busy = busy; }
// Whether the screen is lit at all. Advert blobs wait for it to be dark: on a board
// where "busy" only means "touched in the last few seconds" they were being written
// under a screen someone was reading, an open-by-name (a scan of the whole store) each.
static volatile bool inw_screen_on = false;
static TaskHandle_t inw_loop = nullptr;
void inwSetScreenOn(bool on) { inw_screen_on = on; if (!inw_loop) inw_loop = xTaskGetCurrentTaskHandle(); }
// Something on it moves: a game, a finger, an animation. A big file, contacts above all, is
// seconds of work even with the store resting as it goes, and doesn't begin under that.
static volatile bool inw_moving = false;
void inwSetMoving(bool on) { inw_moving = on; }
static const size_t INW_BIG = 32768;
static const uint32_t INW_HOLD_MS = 180000, INW_LOG_HOLD_MS = 60000;
static bool inwQuietFor(size_t len) { return !inw_user_busy && (len < INW_BIG || !inw_moving); }
static bool inwJobMayGo(const InwJob& j) {
  return inwQuietFor(j.len) || millis() - j.at >= (strcmp(j.path, inw_app_path) ? INW_HOLD_MS : INW_LOG_HOLD_MS);
}
// Asked at every access to flash (src/store_tidy.c): the store rests in between only while
// someone may be looking, and never when the loop itself is the one waiting for it.
extern "C" int inwStoreGentle(void) { return inw_screen_on && xTaskGetCurrentTaskHandle() != inw_loop; }
#if INW_DEV && !defined(INW_SIM)
extern "C" void inwFlashStats(uint32_t* ops, uint32_t* busyMs, uint32_t* longestUs, uint32_t* erases);   // src/store_tidy.c
#endif

// Advert blobs (MeshCore keeps each contact's last raw advert in /bl/<key> to
// share or export it). It rewrote that file on the UI loop for EVERY advert
// heard, and on this SPIFFS a file open by name scans the whole partition: the
// 200-300 ms "msh" stalls in the slow log on a busy mesh. Queue them here
// instead, latest wins per contact; reads check the queue first.
struct InwBlob { char path[24]; uint8_t len; uint8_t data[255]; bool used; };
static InwBlob* inw_blobs = nullptr;
static const int INW_BLOBS = 256;      // ~72 KB of PSRAM: holds a long stretch of screen-on time

// The store without Arduino's File in between: that one looks a file up two or three times
// for each thing asked of it, 0.15 s of reading each, and keeps errors to itself (the last page
// only goes to flash at close, and a full store fails there).
#ifndef INW_SIM
void inwStoreFull(char* out, size_t cap, const char* path);      // src/dataio.cpp: on flash, or on the card
struct InwFull { char s[56]; explicit InwFull(const char* p) { inwStoreFull(s, sizeof(s), p); } };
static int inwOpen(const char* path, int flags) { return ::open(InwFull(path).s, O_WRONLY | O_CREAT | flags, 0666); }
static bool inwWrite(int fd, const uint8_t* p, size_t n) { return ::write(fd, p, n) == (ssize_t)n; }
static bool inwClose(int fd) { return ::close(fd) == 0; }
static long inwSize(const char* path) { struct stat st; return ::stat(InwFull(path).s, &st) == 0 ? (long)st.st_size : -1; }    // -1: there is none
static bool inwRemove(const char* path) { return ::unlink(InwFull(path).s) == 0; }
static bool inwRename(const char* a, const char* b) { return ::rename(InwFull(a).s, InwFull(b).s) == 0; }
#endif
// One small write.
// 1: written. 0: failed, part of it may be in. -1: wouldn't open, the file is as it was.
static int inwPut(const char* path, int flags, const uint8_t* p, size_t n) {
  const int fd = inwOpen(path, flags);
  if (fd < 0) return -1;
  bool ok = inwWrite(fd, p, n);
  if (!inwClose(fd)) ok = false;
  return ok;
}

static bool inwQueueBlob(FILESYSTEM* fs, const char* path, const uint8_t* src, uint8_t len);
static int inwQueuedBlob(const char* path, uint8_t* dest);

extern "C" int inwTidyBlock(void);      // src/store_tidy.c
static void inwWriteJob(InwJob& j) {
  // Under way and someone picks it up: it stands still for a while, but not for ever, there
  // are messages waiting behind it. The rest is then written with rests in between.
  uint32_t patience = 20000;
  auto lull = [&] {
    while (patience && !inwQuietFor(j.len)) { vTaskDelay(pdMS_TO_TICKS(100)); patience -= 100; }
  };
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%s.tmp", j.path);
#if INW_DEV && !defined(INW_SIM)
  uint32_t ops, busyMs, longestUs, erases;
  inwFlashStats(&ops, &busyMs, &longestUs, &erases);
#endif
  const uint32_t t0 = millis();
  bool ok = false;
  // The last save of this file never swapped in: its .tmp is the only copy there is, and
  // writing over it before it has its name back would leave nothing if the power went.
  bool stuck = !strcmp(inw_half, j.path);
  if (stuck && (inwSize(j.path) >= 0 || inwRename(tmp, j.path))) { inw_half[0] = 0; stuck = false; }
  // A write can fail once and work the next time (seen on /contacts3 with a
  // thousand files on the partition). Dropping it left the changes in RAM only,
  // so try again before giving up; the old file stays whole throughout.
  for (int attempt = 1; attempt <= 3 && !ok && !stuck; attempt++) {
    if (attempt > 1) {
      Serial.printf("[save] %s failed, retrying (%d of 3)\n", j.path, attempt);
      inwRemove(tmp);
      // No room is the usual reason, on a store full of deleted pages: clear some first. A
      // pager lost three tries in a row this way, 102 s, and its contacts stayed unsaved.
      for (int b = 0; b < 160 && inwTidyBlock(); b++) vTaskDelay(pdMS_TO_TICKS(10));
      vTaskDelay(pdMS_TO_TICKS(500));
    }
    const int fd = inwOpen(tmp, O_TRUNC);
    ok = fd >= 0;
    // 16 kB a piece. Each write call goes over the whole store for its place and once more for
    // the file's size, whatever its own size, so they are few and large; what keeps the screen
    // going is the rests inside them (src/flash_pace.h).
    for (size_t off = 0; ok && off < j.len; off += 16384) {
      const size_t n = j.len - off < 16384 ? j.len - off : 16384;
      ok = inwWrite(fd, j.buf + off, n);
      vTaskDelay(pdMS_TO_TICKS(8));       // let the UI run between chunks
      lull();
    }
    if (fd >= 0 && !inwClose(fd)) ok = false;
    ok = ok && inwSize(tmp) == (long)j.len;      // what is really there, before the good copy goes
  }
  lull();
  const uint32_t t1 = millis();
  if (ok) {
    // The rename's answer used to be thrown away: failed, the file was gone from its name and
    // the save reported as done.
    ok = false;
    for (int i = 0; i < 3 && !ok; i++) {
      if (i) vTaskDelay(pdMS_TO_TICKS(500));
      inwRemove(j.path);
      ok = inwRename(tmp, j.path);
    }
    if (!ok) strlcpy(inw_half, j.path, sizeof(inw_half));    // a start finishes it too (dataio.cpp, restoreStore)
  } else if (!stuck) inwRemove(tmp);
  Serial.printf("[save] %s %s: %u bytes, write %lums, swap %lums (background)\n", j.path, ok ? "ok" : "FAILED",
                (unsigned)j.len, (unsigned long)(t1 - t0), (unsigned long)(millis() - t1));
#if INW_DEV && !defined(INW_SIM)
  inwFlashStats(&ops, &busyMs, &longestUs, &erases);
  Serial.printf("[save] flash: %lu accesses, %lums in all, the longest %.1fms, %lu blocks erased\n",
                (unsigned long)ops, (unsigned long)busyMs, longestUs / 1000.0f, (unsigned long)erases);
#endif
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  if (inw_done_n < 10) { InwDone& d = inw_done[inw_done_n++]; strlcpy(d.path, j.path, sizeof(d.path)); d.bytes = j.len; d.ok = ok; }
  xSemaphoreGive(inw_mx);
  free(j.buf);
}

static volatile bool inw_untidy = true;
bool inwStoreTidied() { return !inw_untidy; }
// One thing off the queue, if any may be done now. False: nothing to do.
// The automatic backup copies the files while the radio goes on (dataio.cpp): what comes in
// meanwhile waits in memory, so no file changes under the copy. Any flush ends it.
static volatile bool inw_held = false;
void inwStoreHold(bool on) { inw_held = on; if (!on && inw_task) xTaskNotifyGive(inw_task); }
static bool inwStoreStep() {
  if (inw_held) return false;
  static InwBlob blob;                  // one being written, copied out of the queue
  static uint32_t tidied = 0, tidyMs = 0;
  InwJob job = {};
  bool haveBlob = false;
  uint8_t* app = nullptr; size_t appLen = 0; char appPath[24] = "";
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  bool logQueued = false;               // the whole log is to be written again: records go after it, not before
  // The smallest first: before a restart the settings are not to wait behind 300 kB of contacts,
  // which can take longer than the restart does.
  InwJob* next = nullptr;
  for (auto& q : inw_q) if (q.buf && inwJobMayGo(q) && (!next || q.len < next->len)) next = &q;
  for (auto& q : inw_q) if (q.buf && &q != next && !strcmp(q.path, inw_app_path)) logQueued = true;
  if (next) { job = *next; *next = InwJob{}; strlcpy(inw_now, job.path, sizeof(inw_now)); }
  // Pending history records: take them all and append in one open. They matter: at most a
  // minute's wait. (What waits longer stays in the queue, not in the way of what may go.)
  if (!job.buf && inw_app_len && !logQueued && (!inw_user_busy || millis() - inw_app_at >= INW_LOG_HOLD_MS)) {
    app = inw_app_buf; appLen = inw_app_len; strlcpy(appPath, inw_app_path, sizeof(appPath));
    strlcpy(inw_now, appPath, sizeof(inw_now));
    inw_app_buf = nullptr; inw_app_len = inw_app_cap = 0;
  }
  // Blobs only with the screen off (and after any message log records).
  if (!job.buf && !app && inw_blobs && !inw_user_busy && !inw_screen_on && !inw_app_len)
    for (int i = 0; i < INW_BLOBS; i++) if (inw_blobs[i].used) { blob = inw_blobs[i]; haveBlob = true; break; }
  inw_busy = job.buf || app || haveBlob;
  if (inw_busy) inw_untidy = true;      // something is written since the store was last clean
  xSemaphoreGive(inw_mx);
  if (job.buf) { inwWriteJob(job); inw_now[0] = 0; inw_busy = false; return true; }
  if (app) {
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
    return true;
  }
  if (haveBlob) {                       // picked up only with the screen off
    if (blob.len) {
      if (inwPut(blob.path, O_TRUNC, blob.data, blob.len) != 1) inwRemove(blob.path);
    } else inwRemove(blob.path);        // empty: to be deleted
    // Clear the slot only if nothing newer replaced it while we wrote.
    xSemaphoreTake(inw_mx, portMAX_DELAY);
    for (int i = 0; i < INW_BLOBS; i++)
      if (inw_blobs[i].used && !strcmp(inw_blobs[i].path, blob.path) &&
          inw_blobs[i].len == blob.len && !memcmp(inw_blobs[i].data, blob.data, blob.len)) inw_blobs[i].used = false;
    inw_busy = false;
    xSemaphoreGive(inw_mx);
    return true;
  }
  // Nothing to write and nobody looking: clear one block of deleted pages, so the next
  // save finds blank ones instead of making room as it goes (src/store_tidy.c).
  if (inw_untidy && !inw_user_busy && !inw_screen_on && millis() > 40000) {
    const uint32_t t0 = millis();
    if (inwTidyBlock()) {
      tidied++; tidyMs += millis() - t0;
#if INW_DEV
      if (tidied % 50 == 0) Serial.printf("[store] tidying: %lu blocks, %lums each\n", (unsigned long)tidied, (unsigned long)(tidyMs / tidied));
#endif
      vTaskDelay(pdMS_TO_TICKS(30));
      return true;
    }
    inw_untidy = false;
    if (tidied > 20) Serial.printf("[store] tidied %lu blocks in %lums (background)\n", (unsigned long)tidied, (unsigned long)tidyMs);
    tidied = tidyMs = 0;
  }
  return false;
}
static void inwStoreTask(void*) {
  for (;;) if (!inwStoreStep()) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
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

static void inwSubmit(const char* path, uint8_t* buf, size_t len) {
  inwStartTask();
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  InwJob* slot = nullptr;
  for (auto& q : inw_q) if (q.buf && !strcmp(q.path, path)) slot = &q;       // replace a queued one
  if (!slot) for (auto& q : inw_q) if (!q.buf) { slot = &q; break; }
  if (slot) {
    if (slot->buf) free(slot->buf); else slot->at = millis();      // newer data doesn't wait anew
    strlcpy(slot->path, path, sizeof(slot->path)); slot->buf = buf; slot->len = len;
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
  inwSubmit(path, b, len);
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
      if (!inw_app_len) inw_app_at = millis();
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
  while (!strcmp(inw_now, path) && millis() - t0 < 30000) { inw_user_busy = inw_moving = inw_screen_on = false; delay(10); }
}

// Everything queued is on flash when this returns true.
void inwBeforeFlush();                  // src/history.cpp
bool inwStoreFlush(uint32_t ms) {
  if (inw_held) inwStoreHold(false);
  inwBeforeFlush();
  if (!inw_mx) return true;
  const uint32_t t0 = millis();
  for (bool first = true;; first = false) {
    inwStartTask();                      // if it couldn't be made before
    xSemaphoreTake(inw_mx, portMAX_DELAY);
    bool idle = !inw_busy && !inw_app_len;
    for (auto& q : inw_q) if (q.buf) idle = false;
    // Advert blobs still queued don't count: they only matter for sharing a contact, the
    // older copy on flash does that as well, and a busy mesh queues them faster than this
    // store writes them - waiting for them here, "save" could never answer ok. (One
    // being written right now is inw_busy, above.)
    xSemaphoreGive(inw_mx);
    inw_user_busy = inw_moving = false;  // a flush means "now": don't wait for a lull
    inw_screen_on = false;               // nor, for the advert blobs, for the screen to go dark, and no rests
    if (first && !idle) inwKick();       // it may be asleep over what it was holding back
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

// ---- contacts that were only heard again ----------------------------------------------------
// Every advert changes the time its contact was last heard, so on a busy mesh the list always
// has something to save, and all of it (300 kB) was written every 20 minutes. What was last
// saved is remembered here in brief, and a routine save in which only those times are different
// (or a position by less than some 100 m: a fixed node's GPS wanders) is put off: an hour in the
// dark, two with the screen lit, from the last save or the start. Anything else goes when it is
// due, and power off, a restart and a flat battery save the times too.
struct InwKept { uint32_t sum; int32_t lat, lon; };
static InwKept* inw_kept = nullptr;
static int inw_kept_n = -1;             // -1: not known
static uint32_t inw_kept_at = 0;
static bool inw_routine = false, inw_put_off = false;
static const size_t INW_CONTACT = 152;  // a record: key 32, name 32, type, flags, 0, sync_since 4, path length, advert's
                                        // time 4 (at 72), path 64, heard 4 (at 140), lat 4, lon 4

static InwKept inwKeptOf(const uint8_t* r) {
  InwKept k;
  const uint32_t* w = (const uint32_t*)r;      // records are a whole number of words
  k.sum = 2166136261u;
  for (int i = 0; i < 35; i++) if (i != 18) { k.sum = (k.sum ^ w[i]) * 16777619u; k.sum ^= k.sum >> 15; }
  memcpy(&k.lat, r + 144, 4); memcpy(&k.lon, r + 148, 4);
  return k;
}
void inwNoteContacts(const uint8_t* buf, size_t len) {
  const int n = (int)(len / INW_CONTACT);
  inw_kept_n = -1;
  if (len % INW_CONTACT) return;
  if (n) {
    InwKept* k = (InwKept*)ps_realloc(inw_kept, n * sizeof(InwKept));
    if (!k) return;
    inw_kept = k;
  }
  for (int i = 0; i < n; i++) inw_kept[i] = inwKeptOf(buf + i * INW_CONTACT);
  inw_kept_n = n;
  inw_kept_at = millis();
}
static bool inwOnlyHeard(const uint8_t* buf, size_t len) {
  if (inw_kept_n < 0 || len != inw_kept_n * INW_CONTACT) return false;
  if (millis() - inw_kept_at >= (inw_screen_on ? 7200000UL : 3600000UL)) return false;
  for (int i = 0; i < inw_kept_n; i++) {
    const InwKept k = inwKeptOf(buf + i * INW_CONTACT), &was = inw_kept[i];
    if (k.sum != was.sum || abs(k.lat - was.lat) > 1000 || abs(k.lon - was.lon) > 1500) return false;
  }
  return true;
}
// Around a save that is only due (MyMesh::loop). False after it: put off, still to be done.
void inwRoutineSave(bool on) { inw_routine = on; if (on) inw_put_off = false; }
bool inwRoutineSaved() { return !inw_put_off; }

// Called from the loop: reports saves the task has finished.
void inwStoreTick() {
  if (inw_log_bad) { inw_log_bad = false; inwLogBroken(); }
  if (!inw_mx || !inw_done_n) return;
  InwDone done[10]; uint8_t n;
  xSemaphoreTake(inw_mx, portMAX_DELAY);
  n = inw_done_n; memcpy(done, inw_done, sizeof(InwDone) * n); inw_done_n = 0;
  xSemaphoreGive(inw_mx);
  for (uint8_t i = 0; i < n; i++) {
    if (done[i].ok) { inwStoreSaved(done[i].path, done[i].bytes); continue; }
    if (!strcmp(done[i].path, "/contacts3")) inw_kept_n = -1;      // what is on flash isn't what was noted
    inwStoreFailed(done[i].path);
  }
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
  bool submit(bool ok) {
    if (ok && !bad && !buf) buf = (uint8_t*)malloc(1);   // nothing to save is still a save: an empty file
    ok = ok && !bad && buf;
    if (ok && !strcmp(path, "/contacts3")) {
      if (inw_routine && inwOnlyHeard(buf, len)) { free(buf); buf = nullptr; inw_put_off = true; return true; }
      inwNoteContacts(buf, len);
    }
    if (ok) inwSubmit(path, buf, len);
    else { free(buf); Serial.printf("[save] %s not written: building it failed\n", path); }
    buf = nullptr;
    return ok;
  }
};
