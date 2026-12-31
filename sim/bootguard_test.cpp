// The count of crashes in a row (src/bootguard.cpp), which has to survive a start, and the
// waits noted as "millis() | 1" (src/since.h).
//   sh sim/bootguard_test.sh        runs on this PC, needs no libraries and no device
// The same as the second half of sim/core0_test.cpp on the T-Deck/M9 branch.
#include "Arduino.h"
#include "bootguard.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "since.h"

SerialStub Serial;
static int s_bad = 0;
static void ok(bool v, const char* what) { printf("%s  %s\n", v ? "pass" : "FAIL", what); s_bad += !v; }

static uint32_t s_ms;
uint32_t millis() { return s_ms; }
static esp_reset_reason_t s_reset;
static bool s_wentBack;
static const esp_partition_t PART[2] = {{8192}, {8192}};
static const esp_app_desc_t OWN = {"new", {1, 2, 3, 4}};
esp_reset_reason_t esp_reset_reason() { return s_reset; }
void esp_restart() {}
const esp_app_desc_t* esp_ota_get_app_description() { return &OWN; }
const esp_partition_t* esp_ota_get_running_partition() { return &PART[0]; }
const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*) { return &PART[1]; }
int esp_ota_get_partition_description(const esp_partition_t*, esp_app_desc_t* d) { memset(d, 9, sizeof(*d)); strcpy(d->version, "old"); return ESP_OK; }
int esp_ota_set_boot_partition(const esp_partition_t*) { s_wentBack = true; return ESP_OK; }
int esp_partition_read(const esp_partition_t*, size_t off, void* to, size_t n) {
  memset(to, 0, n);
  if (!off) { *(uint8_t*)to = 0xE9; memcpy((char*)to + 100, "[INW] boot", 10); }
  return ESP_OK;
}
static void start(esp_reset_reason_t why) { s_reset = why; bootguard::check(); }
static void at(uint32_t ms) { s_ms = ms; bootguard::tick(); }

int main() {
  start(ESP_RST_SW);
  start(ESP_RST_TASK_WDT); start(ESP_RST_TASK_WDT); start(ESP_RST_TASK_WDT);
  at(8000);                              // the loop's first pass, on an even millisecond
  at(8003); at(13000);                   // and it is stuck again 5 s later
  start(ESP_RST_TASK_WDT);
  ok(s_wentBack, "the fourth crash in a row goes back, on whatever millisecond the loop began");
  s_wentBack = false;
  start(ESP_RST_TASK_WDT); start(ESP_RST_TASK_WDT);
  at(8000 + 59000); at(8000 + 60002);    // a minute of running
  start(ESP_RST_TASK_WDT); start(ESP_RST_TASK_WDT);
  ok(!s_wentBack, "after a minute of running it counts from the beginning");

  ok(sinceNoted(8000, 8000 | 1) == 0, "noted on an even millisecond, asked in the same one: 0");
  ok(sinceNoted(8001, 8001 | 1) == 0 && sinceNoted(8500, 8001) == 499, "and as before otherwise");
  ok(sinceNoted(4, 0xFFFFFFFF) == 5, "across the clock's own wrap");
  printf(s_bad ? "FAILED: %d\n" : "ALL PASS\n", s_bad);
  return s_bad ? 1 : 0;
}
