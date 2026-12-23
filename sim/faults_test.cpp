// Things that go wrong by themselves, and what the firmware does about them.
//   sim/run_on_laptop.sh faults
// Its own Wi-Fi code runs here with access points made up (sim/wifi): one that says connected
// and carries nothing, a site that is down, an update being fetched.
#include <Arduino.h>
#include <Preferences.h>
#include <chrono>
#include <deque>
#include <thread>
#include <vector>
#include "sim.h"
#include "app.h"
#include "settings.h"
#include "crashnote.h"

static int s_bad = 0, s_checks = 0;
static void ok(bool v, const char* what) { s_checks++; printf("%s  %s\n", v ? "pass" : "FAIL", what); fflush(stdout); s_bad += !v; }
static void limit() {
  std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(3)); printf("FAIL  three minutes are up\nFAILED\n"); fflush(stdout); _Exit(3); }).detach();
}

// ---- src/netwifi.cpp, beside the made-up one the screens use ----
struct SimQ { size_t size; std::deque<std::string> q; };
struct NothingAsked {};
static void (*s_fetch)(void*) = nullptr;
#define wifi wifi_own
typedef SimQ* SimQh;
#define QueueHandle_t SimQh
#define xQueueCreate(n, s) (new SimQ{s, {}})
#define xQueueSend(h, p, t) ((h)->q.push_back(std::string((const char*)(p), (h)->size)), pdTRUE)
static int simTake(SimQ* h, void* p, uint32_t wait) {
  if (h->q.empty()) { if (wait) throw NothingAsked(); return pdFALSE; }
  memcpy(p, h->q.front().data(), h->size); h->q.pop_front();
  return pdTRUE;
}
#define xQueueReceive(h, p, t) simTake(h, p, t)
#define xTaskCreatePinnedToCore(fn, name, stack, arg, prio, h, core) (!strcmp(name, "tiles") ? (s_fetch = fn, pdPASS) : (fn(arg), pdPASS))
#include "netwifi.cpp"
#undef xTaskCreatePinnedToCore
#undef QueueHandle_t
#undef wifi

FakeWiFi WiFi;
int g_httpCode = 200;
bool g_httpCut = false;
std::function<void()> g_whileAsking;

namespace own = wifi_own;
static void wait(uint32_t ms) { for (uint32_t t = 0; t < ms; t += 50) { sim::advance(50); WiFi.pass(); own::tick(); } }
static int s_tile = 0;
static void asks(int n) {                                    // the map wants tiles, one after the other
  while (n-- > 0) {
    own::requestTile(12, ++s_tile, 5);
    try { s_fetch(nullptr); } catch (NothingAsked&) {}
    own::TileDone d;
    while (own::pollTile(d)) free(d.data);
    wait(500);
  }
}

static void wifiPart() {
  printf("-- wi-fi that says connected and carries nothing\n");
  ui_settings.tileFetch = true; ui_settings.tileSource = 0; ui_settings.wifiOn = true;
  WiFi.air = {{"Home", {1, 0, 0, 0, 0, 1}, 1, -80, false, "pw"},        // the extender: heard first, weak, and dead
              {"Home", {1, 0, 0, 0, 0, 2}, 6, -50, true, "pw"},         // the router
              {"Neighbour", {9, 9, 9, 9, 9, 9}, 11, -40, true, "other"}};
  own::begin();
  own::save("Home", "pw");
  wait(5000);
  ok(own::connected() && WiFi.at() == 1, "of two with the same name the stronger is joined, not the first heard");
  asks(5);
  ok(own::tilesFetched() == 5 && WiFi.joins == 1, "and what is asked gets through");

  // The router goes for a while, the extender is joined, and stays joined when it is back.
  WiFi.air[1].rssi = -95; WiFi.disconnect(); wait(25000);
  WiFi.air[1].rssi = -50;
  ok(WiFi.at() == 0 && own::connected(), "the weak one is joined while the other is away");
  int joins = WiFi.joins;
  asks(2); wait(60000);
  ok(WiFi.joins == joins && WiFi.scans == 0, "two without an answer: nothing is done yet");
  asks(1); wait(8000);
  ok(WiFi.scans == 1 && WiFi.joins == joins + 1 && WiFi.at() == 1, "after the third it looks round, and joins the stronger");
  asks(3);
  ok(own::lastHttpCode() == 200 && own::connected(), "and it works again");

  // Everything is down behind the router: tries grow rarer.
  wait(20 * 60000); asks(1);
  WiFi.air[0].carries = WiFi.air[1].carries = false;
  joins = WiFi.joins;
  int inTen = 0;
  const uint32_t t0 = millis();
  std::vector<uint32_t> at;
  while (millis() - t0 < 24UL * 3600000UL) {
    const int j = WiFi.scans;
    asks(1); wait(20000);
    if (WiFi.scans != j) at.push_back((millis() - t0) / 60000);
    if (millis() - t0 < 600000) inTen = at.size();
  }
  printf("      a day without internet: tries at minute");
  for (uint32_t m : at) printf(" %u", (unsigned)m);
  printf("\n");
  ok(inTen <= 2 && at.size() >= 5 && at.size() <= 12, "a day without internet: a few tries, rarer and rarer");
  WiFi.air[1].carries = true; WiFi.air[0].carries = true;
  asks(2); wait(6 * 60000); asks(1);
  ok(own::lastHttpCode() == 200, "it comes back by itself");

  // Another site's "no" is an answer.
  int scans = WiFi.scans;
  g_httpCode = 503; asks(10); wait(5000);
  ok(WiFi.scans == scans, "a site that says no is no reason to rejoin");
  g_httpCode = 200;

  // An update is being fetched: not under it.
  g_httpCut = true;
  joins = WiFi.joins;
  {
    own::Use update;
    for (int i = 0; i < 5; i++) { own::Use u; u.went(-1); }
    wait(60000);
    ok(WiFi.scans == scans && WiFi.joins == joins && own::connected(), "nothing is touched while an update comes in");
    g_whileAsking = nullptr;
  }
  wait(2600);
  ok(WiFi.scans == scans + 1, "but looked round once it is done");
  { own::Use tile; wait(20000); ok(WiFi.joins == joins && own::connected(), "a download begun during the look round is let finish"); }
  wait(5000);
  ok(WiFi.joins == joins + 1 && own::connected(), "and then it joins");
  g_httpCut = false; asks(1);

  // The one with the strongest signal is the dead one: the second time it takes the other.
  wait(5 * 3600000); asks(2); wait(6 * 60000); asks(1);
  WiFi.air = {{"Home", {1, 0, 0, 0, 0, 1}, 1, -60, true, "pw"}, {"Home", {1, 0, 0, 0, 0, 2}, 6, -50, false, "pw"}};
  WiFi.disconnect(); wait(90000);
  asks(4); wait(8000);
  const int first = WiFi.at();
  wait(6 * 60000); asks(4); wait(8000);
  ok(first == 1 && WiFi.at() == 0, "a dead one that is the strongest: the second time the other is tried");

  // Switched off (by hand, or by the battery saver) in the middle of it, and in the dark.
  wait(5 * 3600000); asks(2); wait(6 * 60000); asks(1);
  WiFi.air[0].carries = WiFi.air[1].carries = false;
  scans = WiFi.scans;
  asks(3); wait(500);
  ok(WiFi.scans == scans + 1, "it looks round again");
  own::setEnabled(false); joins = WiFi.joins;
  wait(60000);
  ok(WiFi.joins == joins && !own::enabled(), "switched off meanwhile: it stays off");
  own::setEnabled(true, true); wait(25000);
  WiFi.air[0].carries = WiFi.air[1].carries = true; asks(1); wait(6 * 60000); asks(1);
  WiFi.air[0].carries = WiFi.air[1].carries = false;
  dimmer.sleepNow(); scans = WiFi.scans;
  asks(6); wait(60000);
  ok(WiFi.scans == scans, "in the dark it is left alone");
  dimmer.wake(); wait(1000);
  ok(WiFi.scans == scans + 1, "and seen to at the wake");
  // Someone at the list of networks.
  WiFi.air[0].carries = WiFi.air[1].carries = true;
  wait(8000); asks(2); wait(6 * 60000); asks(1);
  WiFi.air[0].carries = WiFi.air[1].carries = false;
  own::startScan(); wait(4000); scans = WiFi.scans;
  asks(4); wait(30000);
  ok(WiFi.scans == scans && own::scanDone(), "someone reading the list of networks keeps it");
}

// ---- the chips on the pager's I2C bus: its own drivers, on a bus made up ----
namespace bus {
struct Chip { uint8_t r[256] = {}; bool there = true, failNext = false; std::deque<uint8_t> fifo; };
struct Port {
  std::vector<std::pair<uint8_t, Chip*>> chips;
  bool stuck = false; int asked = 0, waited = 0;
  Chip* c = nullptr; uint8_t to = 0, w[16], reg = 0; int wn = 0, at = 0;
  Chip* find(uint8_t a) {
    asked++;
    if (stuck) { waited += 50; sim::advance(50); return nullptr; }     // the driver's own time limit
    for (auto& p : chips) if (p.first == a && p.second->there) return p.second;
    return nullptr;
  }
  void beginTransmission(uint8_t a) { to = a; wn = 0; }
  void write(uint8_t v) { if (wn < 16) w[wn++] = v; }
  uint8_t endTransmission(bool = true) {
    c = find(to);
    if (!c) return 2;
    if (c->failNext && wn > 1) { c->failNext = false; return 2; }
    if (wn) reg = w[0];
    for (int i = 1; i < wn; i++) c->r[(uint8_t)(reg + i - 1)] = w[i];
    return 0;
  }
  uint8_t requestFrom(uint8_t a, uint8_t n) { c = find(a); at = 0; return c ? n : 0; }
  int read() {
    if (to == 0x34 && reg == 0x03) return c->fifo.size();
    if (to == 0x34 && reg == 0x04) { if (c->fifo.empty()) return 0; const int k = c->fifo.front(); c->fifo.pop_front(); return k; }
    return c->r[(uint8_t)(reg + at++)];
  }
};
static Port Wire;
static Chip kbChip, expChip, hapChip, rtcChip;
#define TwoWire Port
#include "../src/keyboard.h"
#include "../src/io_expander.h"
#include "../src/haptic.h"
#include "../src/rtc.h"
#undef TwoWire
static Keyboard kb;
static int typed;
static void run(uint32_t ms) { for (uint32_t t = millis(); millis() - t < ms;) { sim::advance(1); KeyEvent e; if (kb.read(e)) typed += e.pressed && e.ch == 'q'; } }
// The chip tells of a key only when it was told which of its pins are the keys.
static void press(uint8_t raw) { if (kbChip.there && kbChip.r[0x1D] == 0x0F && kbChip.r[0x1E] == 0xFF && kbChip.r[0x01] == 1) kbChip.fifo.push_back(raw); }
static bool types() { typed = 0; press(0x81); run(30); press(0x01); run(30); return typed == 1 && !kb.down('q'); }
static void kbOver() { kbChip = Chip(); }
static void expOver() { Chip& c = expChip; c = Chip(); c.r[2] = c.r[3] = c.r[6] = c.r[7] = 0xFF; }
static void part() {
  printf("-- the keyboard, the power chip, the motor and the clock chip\n");
  Wire.chips = {{0x34, &kbChip}, {0x20, &expChip}, {0x5A, &hapChip}, {0x51, &rtcChip}};
  ok(kb.begin(Wire) && types(), "the keyboard works");
  kbChip.there = false; run(300); kbChip.there = true;
  ok(kb.ok() && types(), "a third of a second without an answer: nothing is made of it");
  press(0x81); run(30);
  const bool held = kb.down('q');
  kbChip.there = false; run(1000);
  ok(held && !kb.ok() && !kb.down('q'), "silent for longer: taken to be gone, and the key that was down let go");
  Wire.asked = 0; run(10000);
  ok(Wire.asked <= 12, "and asked for once a second");
  kbOver(); run(1200);
  ok(kb.ok() && types(), "back after starting over: it works");
  kbOver(); run(2200);
  ok(kb.ok() && types(), "started over in between two looks, answering all the while: it works");
  Wire.stuck = true; run(3000); Wire.waited = 0; run(20000);
  printf("      the bus stuck: %d ms of waiting in twenty seconds\n", Wire.waited);
  ok(Wire.waited <= 1000 && !kb.pending(), "the bus stuck: little is waited for the keyboard");
  Wire.stuck = false; run(1200);
  ok(types(), "free again: it works");
  kb = Keyboard(); kbOver(); kbChip.there = false;
  const bool k0 = kb.begin(Wire); run(3000); kbChip.there = true; run(1200);
  ok(!k0 && types(), "late at the start: found later");

  IoExpander e; expOver();
  ok(e.begin(Wire), "the power chip answers");
  for (int p : {0, 1, 3, 4, 8, 12}) { e.pinMode(p, OUTPUT); e.digitalWrite(p, HIGH); }
  e.digitalWrite(1, LOW);
  ok(e.check() == IoExpander::FINE && expChip.r[2] == 0xFD && expChip.r[6] == 0xE4, "all as it was left");
  expOver();
  ok(e.check() == IoExpander::STARTED_OVER && expChip.r[2] == 0xFD && expChip.r[3] == 0xFF && expChip.r[6] == 0xE4 && expChip.r[7] == 0xEE, "started over: every rail is put back, the one that was off stays off");
  ok(e.check() == IoExpander::FINE, "and that is that");
  expChip.failNext = true; e.digitalWrite(4, LOW);
  const bool missed = expChip.r[2] == 0xFD;
  ok(missed && e.check() == IoExpander::FINE && expChip.r[2] == 0xED, "a switch that didn't arrive is made up for");
  expChip.there = false;
  ok(e.check() == IoExpander::SILENT, "silent: said so");
  expOver(); expChip.there = true;
  ok(e.check() == IoExpander::STARTED_OVER && expChip.r[2] == 0xED, "and back: put back");

  Haptic h; hapChip.there = false;
  const bool h0 = h.begin(Wire); h.look(); hapChip.there = true; h.look();
  ok(!h0 && h.ok() && hapChip.r[0x03] == 1 && hapChip.r[0x17] == 0xFF, "the motor, late at the start: found and set up");
  hapChip.there = false; sim::advance(100); h.tick();
  hapChip = Chip(); h.look();
  ok(hapChip.r[0x03] == 1 && hapChip.r[0x17] == 0xFF, "missed a bump and started over: set up again");
  Wire.asked = 0; h.look();
  ok(!Wire.asked, "and otherwise not asked");

  Rtc c; rtcChip.there = false; c.begin(Wire); rtcChip.there = true;
  RtcTime t; t.year = 2026; t.month = 12; t.day = 23; t.hour = 9; t.minute = 8; t.second = 7;
  RtcTime u;
  ok(c.set(t) && c.read(u) && u.year == 2026 && u.day == 23 && u.second == 7, "the clock chip, late at the start: still set");
}
}  // namespace bus

// ---- the GPS ----
#include "gps.h"
static void gpsPart() {
  printf("-- a gps that goes silent\n");
  static HardwareSerial uart;
  Gps g; g.begin(uart);
  int helps = 0;
  // on: powered. talks: sends its second's worth.
  auto run = [&](uint32_t secs, bool on, bool talks) {
    for (uint32_t s = 0; s < secs; s++) {
      if (on && talks) uart.simFeed("$GPRMC,,V,,,,,,,,,,N*53\r\n");
      for (int i = 0; i < 10; i++) { sim::advance(100); g.update(); helps += g.stuck(on); }
    }
  };
  run(600, true, false);
  ok(!helps && !g.goodSentences, "none fitted: never bothered");
  run(3600, true, true);
  ok(!helps && g.goodSentences > 3000, "one that sees no sky but talks: left alone for an hour");
  run(7200, false, false); run(30, true, false); run(60, true, true);
  ok(!helps, "off for two hours, then half a minute to start: left alone");
  sim::advance(3600000); run(20, true, true);
  ok(!helps, "an hour in which nobody looked: left alone");
  run(70, true, false);
  ok(helps == 1, "silent for a minute: started over");
  g.again(); run(5, true, true); run(300, true, true);
  ok(helps == 1, "it talks again, and that is that");
  helps = 0; run(24 * 3600, true, false);
  printf("      unplugged for a day: %d tries\n", helps);
  ok(helps >= 5 && helps <= 30, "unplugged: ever rarer tries");
}

#include "quietspell.h"
static void radioPart() {
  printf("-- a radio that hears nothing\n");
  QuietSpell q;
  int quiet = 0, heard = 0; uint32_t n = 7, t = 4294967000u;      // over the wrap of the clock too
  auto run = [&](uint32_t mins) { for (uint32_t i = 0; i < mins * 6; i++) { t += 10000; const auto w = q.step(t, n); quiet += w == QuietSpell::QUIET; heard += w == QuietSpell::HEARD; } };
  for (int i = 0; i < 24; i++) { run(170); n++; }
  ok(!quiet && !heard, "a packet every 170 minutes: nothing is said");
  run(610);
  ok(quiet == 1 && !heard, "ten hours of nothing: said once");
  n++; run(1);
  ok(heard == 1 && q.hours() == 10, "and once when it is over, with how long it was");
}

int faultsTest() {
  limit();
  wifiPart();
  bus::part();
  gpsPart();
  radioPart();
  printf("%s: %d checks, %d failed\n", s_bad ? "FAILED" : "ALL PASS", s_checks, s_bad);
  return s_bad ? 1 : 0;
}
