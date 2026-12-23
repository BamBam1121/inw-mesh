// What is kept of a crash (src/crashnote.h) and how the end of a run is told.
//   sh sim/run_on_laptop.sh has it as a mode: crash
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "crashnote.h"

int crashTest() {
  int bad = 0, n = 0;
  auto ok = [&](bool v, const char* what) { n++; bad += !v; printf("%s  %s\n", v ? "pass" : "FAIL", what); };
  auto where = [](const CrashNote& c) { char b[48]; c.where(b, sizeof(b)); return std::string(b); };
  CrashNote c;
  memset(&c, 0xA5, sizeof(c));
  ok(!c.good("12345678"), "after a power cut there is no note");
  c.start("12345678");
  ok(c.good("12345678") && where(c) == "while starting" && !c.noted, "a run that has only begun");
  c.reached("storage");
  ok(where(c) == "while starting, after storage", "the step reached is told");
  c.reached("a step with a very long name");
  ok(strlen(c.step) == 15 && where(c).size() < 47, "a long name fits");
  c.running = 1;
  ok(where(c) == "while running", "once it runs, it says so");
  ok(!c.good("87654321"), "another build's note is not ours");
  c.start("12345678");
  ok(!c.step[0] && !c.running && !c.noted, "a new run starts clean");
  CrashNote::put(c.reason, sizeof(c.reason), "Interrupt wdt timeout on CPU0\n\xff");
  ok(!strcmp(c.reason, "Interrupt wdt timeout on CPU0??"), "only plain letters are kept");
  CrashNote::put(c.reason, sizeof(c.reason), nullptr);
  ok(!c.reason[0], "no reason given is no trouble");
  ok(!strcmp(endedInWords(9), "battery too low") && !strcmp(endedInWords(4), "it crashed") && !strcmp(endedInWords(-1), "unknown") && !strcmp(endedInWords(99), "unknown"), "the end of a run in plain words");
  srand(4);
  int took = 0; bool within = true;
  for (int i = 0; i < 200000; i++) {
    c.start("12345678"); c.calls = 3;
    for (int k = rand() % 40; k > 0; k--) ((uint8_t*)&c)[4 + rand() % (sizeof(c) - 4)] = rand();
    if (!c.good("12345678")) continue;
    took++;
    within = within && c.calls <= CrashNote::CALLS && strlen(c.step) < sizeof(c.step) && strlen(c.task) < sizeof(c.task) && strlen(c.reason) < sizeof(c.reason) && where(c).size() < 47;
  }
  ok(took > 100 && within, "a damaged note is refused or stays within its bounds");
  printf("%s: %d checks, %d failed\n", bad ? "FAILED" : "ALL PASS", n, bad);
  return bad ? 1 : 0;
}
