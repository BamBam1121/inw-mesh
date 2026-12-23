// The first lines of a crash (crashnote.h).
#include "crashnote.h"
#include <Arduino.h>
#include "logstore.h"
#include <esp_ota_ops.h>
#include <esp_debug_helpers.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/xtensa_context.h>
#include <esp_private/panic_internal.h>

extern LogStore logs;

RTC_NOINIT_ATTR static CrashNote s_note;
static CrashNote s_last;
static bool s_had = false;

namespace crashnote {
void begin() {
  char own[9] = "";
  esp_ota_get_app_elf_sha256(own, sizeof(own));
  s_had = s_note.good(own);
  if (s_had) s_last = s_note;
  s_note.start(own);
}
void reached(const char* step) { s_note.reached(step); }
void running() { s_note.running = 1; }
const CrashNote* last() { return s_had ? &s_last : nullptr; }

// Tasks that are always there, once they are. Counting a stack's untouched bytes takes some
// 20 us a kilobyte: one of them every 5 s. Those that come and go (a tune, a game's sounds, a
// report...) are not looked at from here, where they could end meanwhile: they say it themselves.
static const char* const TASKS[] = {"ipc0", "ipc1", "esp_timer", "Tmr Svc", "sys_evt", "arduino_events", "tiT", "wifi", "btController",
                                    "BTC_TASK", "BTU_TASK", "hciT", "advert", "inw_store", "tiles", "loopTask"};
static void seen(const char* whose, uint32_t left) {
  if (s_note.stackSeen(whose, left) && left < 200) logs.add(LOG_WARN, "stack low: %s, %u bytes left", whose, (unsigned)left);
}
void watch() {
  static uint32_t at = 0;
  static uint8_t k = 0;
  if (millis() - at < 5000) return;
  at = millis();
  if (TaskHandle_t t = xTaskGetHandle(TASKS[k])) seen(TASKS[k], uxTaskGetStackHighWaterMark(t));
  k = (k + 1) % (sizeof(TASKS) / sizeof(*TASKS));
}
// (No log from here: that is the loop's.)
void ending() { s_note.stackSeen(pcTaskGetName(nullptr), uxTaskGetStackHighWaterMark(nullptr)); }
#if INW_DEV
void printStacks() {
  for (const char* name : TASKS) if (TaskHandle_t t = xTaskGetHandle(name)) Serial.printf("[stack] %-15s %u left\n", name, (unsigned)uxTaskGetStackHighWaterMark(t));
  Serial.printf("[stack] tightest: %s %u\n", s_note.tight, s_note.tightLeft);
}
#endif
}

// The linker sends the system's panic handler through here (-Wl,--wrap in platformio.ini).
// Nothing is asked for and nothing waited on: other tasks are stopped, the heap may be what
// broke. A crash inside the crash handling comes by a second time: the first is the one kept.
extern "C" void __real_esp_panic_handler(panic_info_t* info);
extern "C" void __wrap_esp_panic_handler(panic_info_t* info) {
  CrashNote& n = s_note;
  if (n.magic == CrashNote::MAGIC && !n.noted && info && info->frame) {
    n.noted = 1;
    const XtExcFrame* f = (const XtExcFrame*)info->frame;
    n.core = info->core;
    n.atS = (uint32_t)(esp_timer_get_time() / 1000000);
    n.pc = f->pc; n.cause = f->exccause; n.vaddr = f->excvaddr;
    CrashNote::put(n.reason, sizeof(n.reason), g_panic_abort ? "abort()" : info->reason);
    n.inInterrupt = xPortInterruptedFromISRContext() ? 1 : 0;
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCPU(info->core);
    if (t) {
      CrashNote::put(n.task, sizeof(n.task), pcTaskGetName(t));
      const uint32_t from = (uint32_t)pxTaskGetStackStart(t), sp = (uint32_t)f->a1;
      if (!n.inInterrupt && from) n.stackLeft = sp <= from ? 0 : sp - from < CrashNote::UNKNOWN ? sp - from : CrashNote::UNKNOWN;
    }
    esp_backtrace_frame_t b = {(uint32_t)f->pc, (uint32_t)f->a1, (uint32_t)f->a0, f};
    while (n.calls < CrashNote::CALLS && b.next_pc && esp_stack_ptr_is_sane(b.sp) && esp_backtrace_get_next_frame(&b)) n.call[n.calls++] = esp_cpu_process_stack_pc(b.pc);
  }
  __real_esp_panic_handler(info);
}
