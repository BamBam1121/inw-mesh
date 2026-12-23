// Things that go wrong by themselves, and what the firmware does about them.
//   sim/run_on_laptop.sh [--tdeck] faults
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

int faultsTest() {
  limit();
  wifiPart();
  printf("%s: %d checks, %d failed\n", s_bad ? "FAILED" : "ALL PASS", s_checks, s_bad);
  return s_bad ? 1 : 0;
}
