// What the store does with the settings' copy around a restart (GitHub #17): the real
// store_writer.h and UiSettings::saveMirror(), over a pretend flash. sim/restart_store_test.sh
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <map>
#include <string>
#define INW_SIM 1
#define INW_DEV 0
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 0
#define pdMS_TO_TICKS(x) (x)
#define O_TRUNC 1
#define O_APPEND 2
typedef void* SemaphoreHandle_t; typedef void* TaskHandle_t; typedef int BaseType_t;
static uint32_t now = 1000; uint32_t millis() { return now; }
static void* xSemaphoreCreateMutex() { return (void*)1; } static int xSemaphoreTake(void*, int) { return 1; } static void xSemaphoreGive(void*) {}
static TaskHandle_t xTaskGetCurrentTaskHandle() { return (void*)2; } static void vTaskDelay(int n) { now += n; }
static int xTaskCreatePinnedToCore(void (*)(void*), const char*, int, void*, int, TaskHandle_t* t, int) { *t = (void*)3; return 1; }
static void ulTaskNotifyTake(int, int) {} static void xTaskNotifyGive(void*) {}
#define ps_malloc malloc
#define ps_realloc realloc
#define ps_calloc calloc
static size_t strlcpy(char* d, const char* s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
struct SS { template <class... A> void printf(const char*, A...) {} void println(const char*) {} } Serial;
struct Stream { virtual size_t write(uint8_t) = 0; virtual size_t write(const uint8_t*, size_t) = 0; virtual int available() = 0; virtual int read() = 0; virtual int peek() = 0; virtual void flush() = 0; };
struct FILESYSTEM {}; 
static double msPerByte = 0; static bool failUi = false; static int uiTries = 0;
static std::map<std::string, std::string> disk; static std::map<std::string, uint32_t> doneAt; static std::string cur;
static int inwOpen(const char* p, int f) { cur = p; if (f & O_TRUNC) disk[cur].clear(); return 3; }
static bool inwWrite(int, const uint8_t* p, size_t n) { now += (uint32_t)(n * msPerByte); if (cur == "/ui.bin.tmp") { uiTries++; if (failUi) return false; } disk[cur].append((const char*)p, n); return true; }
static bool inwClose(int) { return true; } static long inwSize(const char* p) { return disk.count(p) ? (long)disk[p].size() : -1; }
static bool inwRemove(const char* p) { return disk.erase(p); }
static bool inwRename(const char* a, const char* b) { disk[b] = disk[a]; disk.erase(a); doneAt[b] = now; return true; }
extern "C" int inwTidyBlock(void) { return 0; }
void inwBeforeFlush() {} bool sdBackupEnds(uint32_t) { return true; }
void inwStoreSaved(const char*, size_t) {} void inwStoreFailed(const char* path); void inwLogBroken() {}
static bool stepNow(); static void delay(int n) { now += n; stepNow(); }
#include "restart_cut.h"
static bool stepNow() { return inwStoreStep(); }
#define FILE_WRITE "w"
struct File { operator bool() { return false; } size_t write(const uint8_t*, size_t) { return 0; } void close() {} };
struct { File open(const char*, const char*) { return File(); } } SPIFFS;
static const char* MIRROR = "/ui.bin";
struct UiSettings { enum { VERSION = 1 }; char body[600]; void saveMirror(); static void mirrorFailed(); };
bool inwQueueReplace(const char* path, const uint8_t* data, size_t len);
#include "restart_mirror.h"
static int inw_kept_n = -1;
#include "restart_tick.h"
void inwStoreFailed(const char* path) { if (!strcmp(path, MIRROR)) UiSettings::mirrorFailed(); }   // as dataio.cpp

static int bad = 0;
static void check(bool ok, const char* what) { printf("%s  %s\n", ok ? "pass" : "FAIL", what); bad += !ok; }
int main() {
  static uint8_t contacts[304000]; UiSettings u; memset(&u, 0, sizeof u);
  for (int first = 0; first < 2; first++) for (double secs : {2.0, 60.0, 120.0}) {
    disk.clear(); doneAt.clear(); msPerByte = secs * 1000 / sizeof contacts; u.body[0]++;
    uint8_t* b = (uint8_t*)malloc(sizeof contacts); memcpy(b, contacts, sizeof contacts);
    if (first) u.saveMirror();
    inwSubmit("/contacts3", b, sizeof contacts);
    if (!first) u.saveMirror();
    const uint32_t t0 = now; inwStoreFlush(45000);
    while (inwStoreStep()) {}
    char what[96]; snprintf(what, sizeof what, "contacts take %.0f s, queued %s: the settings are in before the restart", secs, first ? "after" : "before");
    check(doneAt.count("/ui.bin") && doneAt["/ui.bin"] - t0 < 45000, what);
    check(doneAt.count("/contacts3"), "and the contacts still get written");
  }
  inwStoreTick();
  msPerByte = 0; disk.clear(); u.body[1] = 7; failUi = true; u.saveMirror(); while (inwStoreStep()) {}
  check(uiTries >= 3 && !disk.count("/ui.bin"), "a refused copy is tried, and isn't there");
  inwStoreTick();
  failUi = false; uiTries = 0; u.saveMirror(); inwStoreFlush(45000);
  check(disk.count("/ui.bin"), "the next save of the same settings writes it");
  uiTries = 0; inwStoreTick(); u.saveMirror(); while (inwStoreStep()) {}
  check(!uiTries, "unchanged and there: not written again");
  puts(bad ? "FAILED" : "ALL PASS");
  return bad != 0;
}
