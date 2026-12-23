// The first lines of a crash, kept by the chip's own memory. The core dump says more, but
// it goes to a flash partition that may be missing (a launcher's layout), full of another
// firmware's dump, or not finished when the power goes; then a report said "crash" and
// nothing else. The panic handler (crashnote.cpp) writes what it knows here first: the
// reason, the task, the address and the calls that led to it. The start step reached is
// kept too, so "crash after 1 second" says where in the start it was.
// The interrupt-task crashes of 2026 were a system task's stack running out (ipc_stack.c),
// which none of that says: so also how much stack the crashed task had left where it
// stopped, and which task came nearest to its end while all was well.
// RTC memory: a restart leaves it alone, a power cut does not.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct CrashNote {
  static constexpr uint32_t MAGIC = 0x43524E32;      // "CRN2"
  static constexpr uint16_t UNKNOWN = 0xFFFF;
  static constexpr int CALLS = 10;
  uint32_t magic;
  char build[9];                                      // the build that wrote it: another firmware's bytes are not ours
  char step[16];                                      // the last start step finished; "" once it runs
  uint8_t running;
  uint8_t noted, core, inInterrupt, calls;
  uint16_t stackLeft, tightLeft;                      // bytes: under the crash (0: past the end); the least any task ever had
  char tight[16];                                     // whose
  uint32_t atS, pc, cause, vaddr;
  uint32_t call[CALLS];
  char task[16], reason[40];

  void start(const char* ownBuild) { memset(this, 0, sizeof(*this)); magic = MAGIC; stackLeft = tightLeft = UNKNOWN; put(build, sizeof(build), ownBuild); }
  void reached(const char* what) { put(step, sizeof(step), what); }
  // A task's least free stack so far; true when it is the tightest yet.
  bool stackSeen(const char* whose, uint32_t left) {
    if (left >= tightLeft) return false;
    tightLeft = (uint16_t)left;
    put(tight, sizeof(tight), whose);
    return true;
  }
  // ", its stack 40 bytes from the end, tightest ipc1 312"
  void stacks(char* out, size_t n) const {
    int at = 0;
    out[0] = 0;
    if (stackLeft != UNKNOWN) at = snprintf(out, n, ", its stack %u bytes from the end", stackLeft);
    if (tightLeft != UNKNOWN && at >= 0 && (size_t)at < n) snprintf(out + at, n - at, ", tightest %s %u", tight, tightLeft);
  }
  // Whether the last run of this same build left it, whole. Its strings are ended whatever is in it.
  bool good(const char* ownBuild) {
    if (magic != MAGIC || calls > CALLS || running > 1) return false;
    tight[sizeof(tight) - 1] = build[sizeof(build) - 1] = step[sizeof(step) - 1] = task[sizeof(task) - 1] = reason[sizeof(reason) - 1] = 0;
    return !strncmp(build, ownBuild, sizeof(build) - 1);
  }
  // Where it was, in words: "while running", "while starting, after storage".
  void where(char* out, size_t n) const {
    if (running) snprintf(out, n, "while running");
    else if (step[0]) snprintf(out, n, "while starting, after %s", step);
    else snprintf(out, n, "while starting");
  }
  static void put(char* to, size_t n, const char* from) {
    size_t i = 0;
    for (; from && from[i] && i + 1 < n; i++) to[i] = (uint8_t)from[i] < 0x20 || (uint8_t)from[i] > 0x7E ? '?' : from[i];
    to[i] = 0;
  }
};

// Why the last run ended, for people (esp_reset_reason's numbers).
inline const char* endedInWords(int reason) {
  static const char* W[] = {"unknown", "switched on", "reset button", "restart", "it crashed", "it got stuck", "it got stuck", "it got stuck",
                            "woke from sleep", "battery too low", "unknown"};
  return reason >= 0 && reason < (int)(sizeof(W) / sizeof(*W)) ? W[reason] : W[0];
}

namespace crashnote {
  void begin();                      // setup(), first: take the last run's note, start this run's
  void reached(const char* step);    // a start step is finished
  void running();                    // the start is over
  void watch();                      // loop(): looks at the system's own tasks, one every few seconds
  void ending();                     // a task of ours about to end: how much stack it had left
#if INW_DEV
  void printStacks();                // USB "stacks"
#endif
  const CrashNote* last();           // the last run's, nullptr when there is none
}
