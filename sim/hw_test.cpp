// "squatch_sim OUT resettest [part]": the firmware's backup, restore and reset code on
// simulated storage (OUT/simdata), through restarts, failures and power cuts. Each start
// of the device is a new run of this program ("squatch_sim OUT hwboot DEVICE [fault=n]...
// [step]..."), so nothing survives but what was stored. Everything the "last owner" had
// says OLDIE somewhere, so what is left of it can be looked for byte by byte.
//
// ok / FAIL: what has to hold. BUG: a fault in src/ this shows; it does not fail the run,
// and says "good" where it does not happen (or no longer).
#include <Arduino.h>
#include <SPIFFS.h>
#include <SD.h>
#include <Preferences.h>
#include <helpers/IdentityStore.h>
#include <functional>
#include <sys/stat.h>
#include <unistd.h>
#include "sim.h"
#include "app.h"
#include "ui.h"
#include "node.h"
#include "dataio.h"
#include "history.h"
#include "archive.h"
#include "regions.h"
#include "settings.h"
#include "hw.h"
#include "hw_host.h"
#include "hw_node.h"
#include "fieldtools.h"
#include "backlight.h"
#include "chats.h"
#include "walk_host.h"
#include "themestore.h"
#define private public                     // a place for the trail
#include "gps.h"
#undef private

extern Gps gps;
namespace wifi { extern int g_simTiles; }
View* makeHomeView();
extern LGFX display;

static const int CONTACTS = 40, CHANNELS = 3, MESSAGES = 60;   // channels: Public and two of the owner's

// ==== inside the device =========================================================================
static uint8_t* fill(uint8_t* d, size_t n, const char* tag, int k) {
  char s[80];
  snprintf(s, sizeof(s), "%s%d-----------------------------------------------------------------", tag, k);
  memcpy(d, s, n);
  return d;
}
static void addContact(const char* name, const char* tag, int k) {
  ContactInfo c;
  memset(&c, 0, sizeof(c));
  fill(c.id.pub_key, 32, tag, k);
  snprintf(c.name, sizeof(c.name), "%s%d", name, k);
  c.type = 1;
  c.lastmod = c.last_advert_timestamp = app::now();
  g_node->addContact(c);
}
static void seed() {
  fill(g_node->self_id.pub_key, 32, "OLDIEPUB", 0);
  fill(g_node->self_id.prv_key, 64, "OLDIEPRV", 0);
  IdentityStore(SPIFFS, "/identity").save("_main", g_node->self_id);
  strlcpy(g_node->prefs().node_name, "OLDIENAME", 32);
  g_node->savePrefsNow();
  g_node->num_contacts = 0;
  for (int i = 0; i < CONTACTS; i++) addContact("OLDIECONTACT", "OLDIECPUB", i);
  g_node->saveContactsNow();
  uint8_t sec[16];
  for (int i = 1; i < CHANNELS; i++) { char n[32]; snprintf(n, sizeof(n), "#OLDIECHAN%d", i); g_node->addChannelNamed(n, fill(sec, 16, "OLDIESEC", i)); }
  regions::add("oldie-region");
  regions::setForChannel(fill(sec, 16, "OLDIESEC", 1), "oldie-region");
  const ConvKey k = ConvKey::contact(g_node->contacts[0].id.pub_key);
  for (int i = 0; i < MESSAGES; i++) { char t[48]; snprintf(t, sizeof(t), "OLDIEMSG number %d", i); history.add(k, 0, ST_RECV, "OLDIECONTACT0", t, app::now() - 9000 + i * 60); }
  history.markRead(k);
  HistMsg old = *history.last(k);
  strlcpy(old.text, "OLDIEARCHIVED", sizeof(old.text));
  archive::push(old);
  archive::tick(true);
  ui_settings.setupDone = 1;
  ui_settings.chatText = 2;
  strlcpy(ui_settings.quick[0], "OLDIEQUICK", sizeof(ui_settings.quick[0]));
  ui_settings.save();
}
static void cardFile(const char* path, const char* text) {
  for (const char* s = strchr(path + 1, '/'); s; s = strchr(s + 1, '/')) SD.mkdir(String(std::string(path, s - path)));
  File f = SD.open(path, FILE_WRITE);
  f.print(text);
  f.close();
}
static void copyOnCard(const char* a, const char* b) {
  std::string d;
  host::readAll(hw::rel("sd/files") + a, d);
  host::mkdirs(hw::rel("sd/files") + std::string(b).substr(0, std::string(b).rfind('/')));
  host::writeAll(hw::rel("sd/files") + b, d);
}
// The rest of what an owner's card can hold: a map, an export under the name that is
// imported by itself, another firmware's store, messages a backup had set aside.
static void seedCard() {
  cardFile("/maps/12/655/1430.png", "a map tile");
  Serial.println(exportJson());
  File d = SD.open("/inw");
  for (File e = d.openNextFile(); e; e = d.openNextFile())
    if (strstr(e.name(), ".json")) copyOnCard(e.path(), "/meshcore-backup.json");
  copyOnCard("/inw/contacts3", "/meshcomod/contacts3");
  copyOnCard("/inw/channels2", "/meshcomod/channels2");
  copyOnCard("/inw/identity/_main.id", "/meshcomod/identity/_main.id");
  copyOnCard("/inw/hist.log", "/inw/hist.keep.log");
}

static void writeState() {
  char b[512];
  int oc = 0, ch = 0, och = 0, m = 0, om = 0;
  for (int i = 0; i < g_node->num_contacts; i++) if (strstr(g_node->contacts[i].name, "OLDIE")) oc++;
  for (auto& c : g_node->channels) if (c.name[0]) { ch++; if (strstr(c.name, "OLDIE")) och++; }
  ConvKey keys[64];
  uint32_t ids[History::CAP];
  const int n = history.conversations(keys, 64);
  for (int i = 0; i < n; i++) {
    const int k = history.collect(keys[i], ids, History::CAP);
    for (int j = 0; j < k; j++) { m++; const HistMsg* h = history.find(ids[j]); if (h && strstr(h->text, "OLDIE")) om++; }
  }
  const bool oldSet = strstr(ui_settings.quick[0], "OLDIE") != nullptr;
  snprintf(b, sizeof(b), "%d %d %d %d %d %d %d %d %d %d %u %d %lu", g_node->num_contacts, oc, ch, och, m, om,
           memcmp(g_node->self_id.prv_key, "OLDIE", 5) == 0, strstr(g_node->name(), "OLDIE") != nullptr, oldSet,
           (int)sdState(), hw::changes(), (int)ui_settings.chatText, (unsigned long)ui_settings.lastSdBackup);
  host::writeAll(hw::rel("state.txt"), b);
  Serial.printf("[state] %s\n", b);
}

#ifndef SIM_PAGER
// Settings > Backups > reset everything > yes, on the firmware's own screens.
static void resetByMenu() {
  auto wait = [](int ms) { for (int t = 0; t < ms; t += 16) { sim::advance(16); nav.tick(); if (nav.top()) nav.top()->tick(); } };
  nav.begin(&display, &theme);
  app::applyTheme();
  nav.push(makeHomeView()); wait(300);
  app::openSettings(); wait(300);
  nav.top()->key('b'); nav.top()->key('b'); wait(100);
  nav.top()->press(); wait(300);
  nav.top()->key('r'); wait(100);
  nav.top()->press(); wait(300);
  nav.top()->key('y'); wait(3000);
  Serial.println("[test] the menu did not restart the device");
}
#endif

// What the screen would stand still for, with someone using it: the slot looked at with no
// card in it, and the card written to between two frames. "name=number" lines.
static std::string stalls() {
  char out[400];
  nav.begin(&display, &theme);
  app::applyTheme();
  nav.push(makeHomeView());
  uint32_t most = 0, busyPasses = 0;
  auto turn = [&](int ms) {
    for (int t = 0; t < ms; t += 16) {
      const uint32_t c = hw::cardChanges();
      sim::advance(16);
      nav.tick(); field::tick();
      if (nav.top()->dirty) { nav.compose(); nav.top()->dirty = false; }
      const uint32_t d = hw::cardChanges() - c;
      most = std::max(most, d); busyPasses += d > 0;
    }
  };
  sim::advance(30000);                       // the look at start-up is over
  // Two minutes of moving the map about.
  uint32_t l0 = hw::cardLooks;
  app::openMap(47.6588, -117.4260, nullptr);
  for (int i = 0; i < 240; i++) { nav.top()->key("dds"[i % 3]); dimmer.note(); turn(500); }
  const uint32_t mapLooks = hw::cardLooks - l0;
  // Six tiles come in while the wheel is being turned, then it stops.
  wifi::g_simTiles = 6; most = 0;
  for (int i = 0; i < 6; i++) { nav.top()->rotate(i & 1 ? 1 : -1); dimmer.note(); turn(200); }
  const uint32_t held = most; most = 0; busyPasses = 0;
  turn(2000);
  const uint32_t tileMost = most, tilePasses = busyPasses, tilesLeft = wifi::g_simTiles;
  nav.pop(); turn(1000);
  // The menu of a message, every 15 s.
  l0 = hw::cardLooks;
  for (int i = 0; i < 8; i++) { archive::has(ConvKey::contact(g_node->contacts[0].id.pub_key)); turn(15000); }
  const uint32_t menuLooks = hw::cardLooks - l0;
  // A walk with the trail on, the screen in use all the way: a point every 5 s for 2 minutes.
  gps._fix.valid = true; gps._fix.lat = 47.65; gps._fix.lon = -117.42; gps._fix.updatedAt = millis();
  field::openMenu(); nav.top()->key('b'); nav.top()->press(); nav.top()->press();
  turn(100);
  busyPasses = 0;
  for (int i = 0; i < 240; i++) { if (i % 10 == 9) gps._fix.lat += 0.0002; dimmer.note(); turn(500); }
  const uint32_t walkPasses = busyPasses;
  size_t pts = 0; field::trail(pts);
  nav.top()->press();                        // stop
  turn(100);
  int lines = 0;
  File d = SD.open("/inw/trail");
  if (d) for (File f = d.openNextFile(); f; f = d.openNextFile()) while (f.available()) if (f.readStringUntil('\n').length() > 1) lines++;
  snprintf(out, sizeof(out), "maplooks=%u held=%u tilemost=%u tilepasses=%u tilesleft=%u menulooks=%u trail=%d points=%u lines=%d walkpasses=%u",
           (unsigned)mapLooks, (unsigned)held, (unsigned)tileMost, (unsigned)tilePasses, (unsigned)tilesLeft, (unsigned)menuLooks, (int)field::trailOn(), (unsigned)pts, lines, (unsigned)walkPasses);
  return out;
}

#if SIM_PAGER                                 // its chats are opened by contact or channel only
void openThread(const ConvKey& k) {
  if (k.type != CONV_CHANNEL) { app::openThreadForContact(k.id); return; }
  ChannelDetails ch;
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) if (g_node->getChannel(i, ch) && ch.name[0] && ConvKey::channel(ch.channel.secret) == k) { app::openThreadForChannel(i); return; }
}
#endif
// Every screen that shows what was stored, once.
static char s_dev_step[24] = "start";
static void look() {
  strlcpy(s_dev_step, "look", sizeof(s_dev_step));
  nav.begin(&display, &theme);
  themes::load();
  if (!themes::valid(ui_settings.themeId)) ui_settings.themeId = 0;      // as main.cpp
  app::applyTheme();
  auto see = [] { for (int i = 0; i < 6; i++) { nav.compose(); nav.top()->rotate(7); sim::advance(400); nav.tick(); } nav.popToHome(); sim::advance(600); nav.tick(); };
  nav.push(makeHomeView()); see();
  app::openSettings(); see(); app::openMap(); see();
#if !SIM_PAGER                               // it has none
  app::openQuickSettings(); see();
#endif
  app::openContacts(); see();
  for (int i = 0; i < g_node->num_contacts && i < 3; i++) { app::openContactDetail(g_node->contacts[i].id.pub_key); see(); }
  app::openChats(); see();
  ConvKey k[64];
  const int n = history.conversations(k, 64);
  for (int i = 0; i < n && i < 6; i++) { openThread(k[i]); nav.compose(); nav.top()->press(); nav.compose(); see(); std::vector<String> out; archive::read(k[i], out, 40, 40); }
  for (uint8_t i = 0; i < themes::count(); i++) { ui_settings.themeId = themes::idAt(i); app::applyTheme(); nav.compose(); }
}
// A card put in while the device runs: "older messages on the sd card" is there the next time a
// message's menu opens, and with none in the slot nobody waits. "name=number" lines.
static std::string putIn() {
  char out[400];
  const ConvKey k = ConvKey::contact(g_node->contacts[0].id.pub_key);
  auto all = [&](int n) { int yes = 0; for (int i = 0; i < n; i++) { sim::advance(700); yes += archive::has(k); } return yes; };
  char path[48]; snprintf(path, sizeof(path), "/inw/msgs/c%02x%02x%02x%02x%02x%02x.txt", k.id[0], k.id[1], k.id[2], k.id[3], k.id[4], k.id[5]);
  hw::faults.cardOut = true;                 // seeded: none in at the start
  uint32_t l = hw::cardLooks;
  const int none = all(20); const uint32_t noneLooks = hw::cardLooks - l;
  hw::faults.cardOut = false;
  hw::insertCard("exfat"); l = hw::cardLooks;
  const int bad = all(20); const uint32_t badLooks = hw::cardLooks - l;
  hw::faults.cardOut = true; all(1); hw::faults.cardOut = false;
  hw::insertCard("fat32");
  host::mkdirs(hw::rel("sd/files/inw/msgs")); host::writeAll(hw::rel("sd/files") + path, "1700000000\t0\tOLDIE\tkept on the card\n");
  l = hw::cardLooks;
  const int in = all(20); const uint32_t inLooks = hw::cardLooks - l;
  // It fails and is let go; pulled and put back it is used again at once.
  sdWriteFailed("test"); const int rest = all(20);
  hw::faults.cardOut = true; all(1); hw::faults.cardOut = false;
  const int back = all(20);
  // In the dark it is found with no one asking.
  sdWriteFailed("test"); hw::faults.cardOut = true; all(1); hw::faults.cardOut = false;
  for (int i = 0; i < 70; i++) { sim::advance(1000); archive::tick(true); }
  snprintf(out, sizeof(out), "none=%d nonelooks=%u bad=%d badlooks=%u in=%d inlooks=%u rest=%d back=%d dark=%d", none, (unsigned)noneLooks, bad, (unsigned)badLooks, in, (unsigned)inLooks, rest, back, (int)sdMounted());
  return out;
}

// The trail over a gap: a walk, no fix for a drive of some 6 km, and a walk at the other end; then
// one wild fix 50 km off. "name=number" lines.
static std::string trailGap() {
  char out[120];
  nav.begin(&display, &theme);
  nav.push(makeHomeView());
  auto walk = [&](int points) { for (int i = 0; i < points; i++) { gps._fix.lat += 0.0003; gps._fix.updatedAt = millis(); for (int t = 0; t < 5100; t += 100) { sim::advance(100); gps._fix.updatedAt = millis(); field::tick(); } } };
  auto points = [] { size_t n = 0; field::trail(n); return (int)n; };
  gps._fix.valid = true; gps._fix.lat = 47.65; gps._fix.lon = -117.42; gps._fix.updatedAt = millis();
  field::openMenu(); nav.top()->key('b'); nav.top()->press(); nav.top()->press();
  walk(10);
  const int before = points();
  gps._fix.lat += 0.055;
  walk(20);
  const int after = points();
  gps._fix.lat += 0.5; walk(1); gps._fix.lat -= 0.5; 
  const int wild = points() - after;
  walk(5);
  snprintf(out, sizeof(out), "before=%d after=%d wild=%d on=%d", before, after - before, wild, points() - after);
  return out;
}

// A downloaded tile and the card.
static void oneTile() {
  nav.begin(&display, &theme);
  nav.push(makeHomeView());
  app::openMap(47.6588, -117.4260, nullptr);
  wifi::g_simTiles = 1;
  for (int i = 0; i < 20; i++) { sim::advance(100); nav.tick(); }
}

// A card pulled out while it is in use: with the map open, and put back. "name=number" lines.
static std::string pulled() {
  char out[300];
  nav.begin(&display, &theme);
  app::applyTheme();
  nav.push(makeHomeView());
  auto turn = [&](int ms) { for (int t = 0; t < ms; t += 16) { sim::advance(16); nav.tick(); if (nav.top()->dirty) { nav.compose(); nav.top()->dirty = false; } } };
  sim::advance(30000);
  app::openMap(47.6588, -117.4260, nullptr);
  auto about = [&](int n) { for (int i = 0; i < n; i++) { nav.top()->key("dds"[i % 3]); dimmer.note(); turn(500); } };
  about(20);
  const int before = sdMounted();
  hw::faults.cardOut = true; hw::cardWaits = 0;
  uint32_t l = hw::cardLooks;
  about(60);
  const uint32_t waits = hw::cardWaits, looks = hw::cardLooks - l;
  const int after = sdMounted();
  hw::faults.cardOut = false;
  about(20);
  const int back = sdMounted();
  nav.pop(); turn(500);
  // And with the older messages of a chat being read.
  std::vector<String> lines;
  hw::faults.cardOut = true; hw::cardWaits = 0;
  archive::read(ConvKey::contact(g_node->contacts[0].id.pub_key), lines, 50, 40);
  const int saidNone = lines.size() == 1 && lines[0] == "#no sd card";
  for (int i = 0; i < 10; i++) { archive::has(ConvKey::contact(g_node->contacts[0].id.pub_key)); turn(1000); }
  snprintf(out, sizeof(out), "before=%d waits=%u looks=%u after=%d back=%d saidnone=%d chatwaits=%u", before, (unsigned)waits, (unsigned)looks, after, back, saidNone, (unsigned)hw::cardWaits);
  return out;
}

// A card in the slot that says nothing: its power off and on, then slower. "name=number" lines.
static std::string stuck() {
  std::string out;
  for (int kind = 1; kind <= 3; kind++) {
    hw::faults.cardOut = true;                            // out, and that is noticed
    sdWriteFailed("test");
    for (int i = 0; i < 40; i++) { sim::advance(1000); sdPutIn(); sdMount(); }
    hw::faults.cardOut = false; hw::faults.cardStuck = kind; hw::cardCycles = 0;
    int secs = -1;
    for (int i = 0; i < 300; i++) { sim::advance(1000); if (sdPutIn() || sdMount()) { if (secs < 0) secs = i + 1; } }
    int whole = 0;
    if (sdMounted()) { File f = SD.open("/stuck.txt", FILE_WRITE); if (f) { f.print("hello"); f.close(); } f = SD.open("/stuck.txt"); if (f) { whole = f.size() == 5; f.close(); } }
    char line[120]; snprintf(line, sizeof(line), "in%d=%d secs%d=%d cycles%d=%u whole%d=%d ", kind, (int)sdMounted(), kind, secs, kind, (unsigned)hw::cardCycles, kind, whole);
    out += line;
  }
  return out;
}

// The background writer with someone at the screen (src/store_writer.h), and what a mesh that
// is heard all day makes it write. "name=number" lines.
void inwSetUserBusy(bool), inwSetScreenOn(bool), inwSetMoving(bool), inwRoutineSave(bool);
bool inwRoutineSaved();
bool inwQueueReplace(const char* path, const uint8_t* data, size_t len);
bool inwQueueAppend(const char* path, const uint8_t* data, size_t len);
static long onFlash(const char* p) { if (!SPIFFS.exists(p)) return -1; File f = SPIFFS.open(p); return (long)f.size(); }
static void waitTurns(uint32_t secs) { for (uint32_t i = 0; i < secs * 2; i++) { sim::advance(500); hwnode::writerTurn(); } }
// The list as a busy pager has it: the contacts there are, and 1960 more.
// The automatic backup with the radio going on under it: a message and a new contact come in
// while it copies. woken: and they light the screen.
static int s_served, s_waited; static uint32_t s_most, s_since; static bool s_wakes;
static std::string tickAlive(bool wakes) {
  std::string before, card, after;
  { File f = SPIFFS.open("/hist.log"); while (f && f.available()) before += (char)f.read(); }
  s_served = s_waited = 0; s_most = 0; s_since = hw::cardChanges(); s_wakes = wakes;
  hwnode::onNode = [] {
    s_most = std::max(s_most, hw::cardChanges() - s_since); s_since = hw::cardChanges();
    if (++s_served == 3) {
      history.add(ConvKey::contact(g_node->contacts[0].id.pub_key), 0, ST_RECV, "NEW", "came in during the backup", app::now());
      g_node->saveContactsNow();
      if (s_wakes) hwnode::dark = false;
    }
    if (s_served > 3) s_waited = std::max(s_waited, hwnode::writesWaiting());
  };
  sdBackupTick();
  hwnode::onNode = nullptr; hwnode::dark = true;
  hwnode::writerTurn();
  { File f = SD.open("/inw/hist.log"); while (f && f.available()) card += (char)f.read(); }
  { File f = SPIFFS.open("/hist.log"); while (f && f.available()) after += (char)f.read(); }
  char out[160];
  snprintf(out, sizeof(out), "served=%d most=%u waited=%d left=%d card=%d after=%d", s_served, (unsigned)s_most, s_waited, hwnode::writesWaiting(),
           card == before, after.size() > before.size() && !after.compare(0, before.size(), before));
  return out;
}
static std::vector<uint8_t> bigList() {
  std::vector<uint8_t> b;
  File f = SPIFFS.open("/contacts3");
  b.resize(f.size());
  f.read(b.data(), b.size());
  f.close();
  for (int i = 0; i < 1960; i++) {
    uint8_t r[152] = {};
    fill(r, 32, "FILLKEY", i); snprintf((char*)r + 32, 32, "FILL%d", i); r[64] = 1;
    b.insert(b.end(), r, r + 152);
  }
  return b;
}
static std::string writer() {
  std::string out;
  auto say = [&out](const char* k, long v) { out += std::string(k) + "=" + std::to_string(v) + " "; };
  const std::vector<uint8_t> big = bigList();
  const long small = onFlash("/contacts3"), log = onFlash("/hist.log");
  hwnode::writeAtOnce = false;
  // A game is open: contacts wait, a message and a small file don't.
  inwSetScreenOn(true); inwSetMoving(true); inwSetUserBusy(false);
  inwQueueReplace("/contacts3", big.data(), big.size());
  waitTurns(5);
  history.add(ConvKey::contact(g_node->contacts[0].id.pub_key), 0, ST_RECV, "OLDIECONTACT0", "OLDIEMSG in a game", app::now());
  inwQueueReplace("/side.bin", big.data(), 200);
  waitTurns(5);
  say("heldgame", onFlash("/contacts3") == small); say("msggame", onFlash("/hist.log") > log); say("smallgame", onFlash("/side.bin") == 200);
  // Saved again meanwhile: still three minutes from the first.
  waitTurns(100);
  inwQueueReplace("/contacts3", big.data(), big.size());
  waitTurns(60);
  say("held170", onFlash("/contacts3") == small);
  waitTurns(20);
  say("limit", onFlash("/contacts3") == (long)big.size());
  // Every second a touch: small ones wait too, and go in the end; the log after a minute.
  inwSetMoving(false); inwSetUserBusy(true);
  const long log2 = onFlash("/hist.log");
  inwQueueReplace("/side.bin", big.data(), 300);
  history.add(ConvKey::contact(g_node->contacts[0].id.pub_key), 0, ST_RECV, "OLDIECONTACT0", "OLDIEMSG while typing", app::now());
  waitTurns(50);
  say("typing50", onFlash("/side.bin") == 200 && onFlash("/hist.log") == log2);
  waitTurns(20);
  say("typing70", onFlash("/side.bin") == 200 && onFlash("/hist.log") > log2);
  waitTurns(120);
  say("typing190", onFlash("/side.bin") == 300);
  // The whole log written again, held back, and records that come after it: they stay behind it.
  uint8_t whole[50000]; memset(whole, 'a', sizeof(whole));
  inwQueueReplace("/hist.log", whole, sizeof(whole));
  inwQueueAppend("/hist.log", (const uint8_t*)"zzz", 3);
  waitTurns(30);
  say("logheld", onFlash("/hist.log") != (long)sizeof(whole) + 3);
  waitTurns(40);
  say("logorder", onFlash("/hist.log") == (long)sizeof(whole) + 3);
  // Restart or power off in the middle of a game: everything goes now.
  inwSetMoving(true); inwSetUserBusy(true);
  inwQueueReplace("/contacts3", big.data(), small);
  hwnode::writeAtOnce = true;
  const uint32_t t0 = millis();
  const bool landed = inwStoreFlush(45000);
  say("flush", landed && onFlash("/contacts3") == small && !hwnode::writesWaiting()); say("flushms", millis() - t0);

  // Which changes of the list are worth writing all of it. As MyMesh::loop asks, once due.
  auto due = [] { inwRoutineSave(true); g_node->saveContactsNow(); inwRoutineSave(false); return inwRoutineSaved(); };
  auto heard = [](int i) { ContactInfo& c = g_node->contacts[i]; c.lastmod += 60; c.last_advert_timestamp += 60; };
  inwSetScreenOn(false); inwSetMoving(false); inwSetUserBusy(false);
  g_node->saveContactsNow();
  heard(3); say("onlyheard", due());
  g_node->contacts[4].gps_lat += 500; say("wanders", due());
  g_node->contacts[4].gps_lat += 2000; say("moved", due());
  heard(5); g_node->contacts[5].flags ^= 1; say("favourite", due());
  strcpy(g_node->contacts[6].name, "OLDIECONTACTx"); say("renamed", due());
  g_node->contacts[7].out_path_len = 2; say("path", due());
  addContact("NEW", "NEWCPUB", g_node->num_contacts); say("newcontact", due());
  g_node->num_contacts--; say("gone", due());
  heard(8); sim::advance(3500000); say("in58min", due()); sim::advance(200000); say("in62min", due());
  inwSetScreenOn(true);
  heard(8); sim::advance(3700000); say("lit62min", due()); sim::advance(3600000); say("lit122min", due());
  inwSetScreenOn(false);
  // Written after all when it is asked for outright (restart, power off).
  heard(9); g_node->saveContactsNow();
  { File f = SPIFFS.open("/contacts3"); uint8_t r[152]; f.seek(9 * 152); f.read(r, 152); uint32_t v; memcpy(&v, r + 140, 4); say("outright", v == g_node->contacts[9].lastmod); }
  // A save that failed is not what is on flash: the next goes, with nothing new in it but times.
  hw::faults.flashFailAt = 1; heard(9); g_node->contacts[9].flags ^= 1; g_node->saveContactsNow();
  hw::faults.flashFailAt = 0; heard(9); say("afterfail", due());
  // A day of adverts, one every 7 s, looked at every 20 minutes as before. A new node every
  // newEvery hours (0: none).
  for (int newEvery : {0, 6}) {
    int n = 0;
    for (int m = 20; m <= 1440; m += 20) {
      for (int i = 0; i < 171; i++) heard(i % 40);
      if (newEvery && m % (newEvery * 60) == 0) g_node->contacts[20].id.pub_key[31]++;
      sim::advance(1200000);
      n += due();
    }
    say(newEvery ? "daynew" : "day", n);
  }
  return out;
}

static int device(int argc, char** argv) {
  host::watchdog(40000, hw::HUNG);
  char dir[512];
  snprintf(dir, sizeof(dir), "%s/simdata", argv[1]);
  if (argc < 4 || !hw::begin(dir, argv[3])) return 2;
  int a = 4;
  for (; a < argc && strchr(argv[a], '='); a++) {
    if (!strncmp(argv[a], "insert=", 7)) { if (!hw::insertCard(argv[a] + 7)) return 2; }
    else if (!strncmp(argv[a], "day=", 4)) sim::epoch += 86400u * atoi(argv[a] + 4);
    else if (!hw::setFault(argv[a])) { printf("what is %s?\n", argv[a]); return 2; }
  }
  host_guard(s_dev_step, nullptr);           // a crash says where, in the start's log (sim/walk.py's addresses)
  hwnode::boot();
  Serial.printf("[test] up after %u changes\n", (unsigned)hw::changes());
  for (; a < argc; a++) {
    const char* s = argv[a];
    const char* r = "";
    if (!strcmp(s, "seed")) seed();
    else if (!strcmp(s, "seedcard")) seedCard();
    else if (!strcmp(s, "backup")) r = sdBackupNow();
    else if (!strcmp(s, "erase")) r = sdEraseBackups();
    else if (!strcmp(s, "format")) r = sdFormatAny();
    else if (!strcmp(s, "formatbad")) r = sdFormat();
    else if (!strcmp(s, "wipe1") || !strcmp(s, "wipe2")) { if (wipeRequest(s[4] == '2')) hw::restart(); }   // the installer's, over USB
    else if (!strcmp(s, "reset")) {        // as settings_ui.cpp does it
      sdEraseBackups();
      if (wipeRequest(true)) app::rebootDiscard();
    }
#ifndef SIM_PAGER
    else if (!strcmp(s, "resetmenu")) resetByMenu();
#endif
    else if (!strcmp(s, "use")) {          // the new owner: someone heard, a message, a channel
      addContact("NEW", "NEWCPUB", g_node->num_contacts);
      g_node->saveContactsNow();
      g_node->saveChannelsNow();
      history.add(ConvKey::contact(g_node->contacts[0].id.pub_key), 0, ST_RECV, "NEW", "hello", app::now());
    }
    else if (!strcmp(s, "export")) r = exportJson();
    else if (!strcmp(s, "onetile")) oneTile();
    else if (!strcmp(s, "trailgap")) { static std::string said; said = trailGap(); r = said.c_str(); }
    else if (!strcmp(s, "clearchat") || !strcmp(s, "clearall")) {      // read to the end, cleared, and the log written again without it
      const ConvKey k = ConvKey::contact(g_node->contacts[0].id.pub_key);
      const uint32_t id = history.last(k)->id;
      history.setRegion(id, "elsewhere");
      const uint8_t h[1] = {0xAB};
      history.setRoute(id, h, 1, 1);
      history.markRead(k);
      history.saveSides();
      inwStoreFlush(45000);
      if (s[5] == 'c') history.clearConv(k); else history.clearAll();
      history.logBroken();
      inwStoreFlush(45000);
    }
    else if (!strcmp(s, "newafter")) {     // a message in that chat after it
      const ConvKey k = ConvKey::contact(g_node->contacts[0].id.pub_key);
      const int before = history.count(k);
      int unread = 0, odd = 0;
      for (int i = 0; i < 70; i++) {
        const uint32_t id = history.add(k, 0, ST_RECV, "NEW", "after the clearing", app::now());
        if (*history.region(id) || history.route(id)) odd++;
      }
      unread = history.unread(k);
      static char said[48];
      snprintf(said, sizeof(said), "had=%d unread=%d odd=%d", before, unread, odd);
      r = said;
    }
    else if (!strcmp(s, "bigtext")) { ui_settings.chatText = 1; ui_settings.save(); }
    else if (!strcmp(s, "state")) writeState();
    else if (!strcmp(s, "look")) look();
    else if (!strcmp(s, "events")) host::writeAll(hw::rel("events.txt"), hwevents::report());
    else if (!strcmp(s, "tick")) sdBackupTick();
    else if (!strcmp(s, "tickalive")) { static std::string said; said = tickAlive(false); r = said.c_str(); }
    else if (!strcmp(s, "tickwoken")) { static std::string said; said = tickAlive(true); r = said.c_str(); }
    else if (!strcmp(s, "stalls")) { static std::string said; said = stalls(); r = said.c_str(); }
    else if (!strcmp(s, "writer")) { static std::string said; said = writer(); r = said.c_str(); }
    else if (!strcmp(s, "putin")) { static std::string said; said = putIn(); r = said.c_str(); }
    else if (!strcmp(s, "stuck")) { static std::string said; said = stuck(); r = said.c_str(); }
    else if (!strcmp(s, "pulled")) { static std::string said; said = pulled(); r = said.c_str(); }
    else if (!strcmp(s, "bigsave")) { const std::vector<uint8_t> b = bigList(); inwQueueReplace("/contacts3", b.data(), b.size()); }
    else if (hwevents::step(s)) {}
    else { printf("no step %s\n", s); return 2; }
    Serial.printf("[test] %s: %s\n", s, r);
    host::writeAll(hw::rel("said.txt"), r);
    host::writeAll(hw::rel("cardchanges.txt"), std::to_string(hw::cardChanges()));
  }
  fflush(stdout);
  _exit(hw::DONE);
}

// ==== outside: the tests =============================================================================
static std::string s_outDir, s_dev;
static int s_bad = 0, s_bugs = 0, s_ok = 0, s_starts = 0;
typedef std::vector<std::string> Args;

static void check(bool ok, const char* what) { ok ? s_ok++ : s_bad++; printf("  %s  %s\n", ok ? "ok  " : "FAIL", what); fflush(stdout); }
static void bug(const char* id, bool good, const char* what) {
  if (!good) s_bugs++;
  printf("  %s  %s: %s\n", good ? "good" : "BUG ", id, what);
  fflush(stdout);
}
static void device(const char* name, const char* from = nullptr) {     // a fresh one, or a copy
  s_dev = name;
  host::removeTree(s_dev);
  host::remove("log-" + s_dev + ".txt");
  if (from) host::copyTree(from, s_dev); else host::mkdirs(s_dev);
}
static int start(Args a) {                     // one start; its exit code
  a.insert(a.begin(), {s_outDir, "hwboot", s_dev});
  s_starts++;
  return host::runSelf(a, "log-" + s_dev + ".txt");
}
// Starts, and restarts as the device asks to, until it stays up. Faults only the first time.
static int go(const Args& a, const Args& after = {}) {
  int c = start(a);
  for (int i = 0; i < 5 && (c == hw::RESTART || c == hw::CUT); i++) c = start(after);
  return c;
}
struct State { int contacts = -1, oldContacts, chans, oldChans, msgs, oldMsgs, key, name, settings, card; unsigned changes; int text; unsigned long backedUp; };
static State state(Args a = {}) {
  host::remove(s_dev + "/state.txt");
  a.push_back("state");
  Args again;
  for (auto& x : a) if (x.compare(0, 5, "card=") == 0 || x.compare(0, 4, "day=") == 0) again.push_back(x);
  again.push_back("state");
  const int c = go(a, again);
  State s;
  std::string d;
  if (c != hw::DONE || !host::readAll(s_dev + "/state.txt", d)) { printf("  (the device ended with %d)\n", c); return s; }
  sscanf(d.c_str(), "%d %d %d %d %d %d %d %d %d %d %u %d %lu", &s.contacts, &s.oldContacts, &s.chans, &s.oldChans, &s.msgs, &s.oldMsgs,
         &s.key, &s.name, &s.settings, &s.card, &s.changes, &s.text, &s.backedUp);
  return s;
}
static bool allOld(const State& s) {
  return s.oldContacts == CONTACTS && s.oldChans == CHANNELS - 1 && s.oldMsgs == MESSAGES && s.key == 1 && s.name == 1 && s.settings == 1;
}
static bool noneOld(const State& s) {
  return s.contacts >= 0 && !s.oldContacts && !s.oldChans && !s.oldMsgs && !s.key && !s.name && !s.settings;
}
static std::string show(const State& s) {
  char b[160];
  snprintf(b, sizeof(b), "old: %d contacts, %d channels, %d messages%s%s%s", s.oldContacts, s.oldChans, s.oldMsgs,
           s.key == 1 ? ", key" : "", s.name == 1 ? ", name" : "", s.settings == 1 ? ", settings" : "");
  return s.contacts < 0 ? "did not come up" : b;
}
static std::string said() { std::string d; host::readAll(s_dev + "/said.txt", d); return d; }

// Every file under dir that still holds something of the last owner's.
static int leftIn(const std::string& dir, bool print = true) {
  int n = 0;
  std::vector<std::string> names;
  if (host::kind(dir) == host::IS_FILE) {
    std::string d;
    host::readAll(dir, d);
    if (d.find("OLDIE") == std::string::npos && d.find("oldie") == std::string::npos && d.find("4F4C444945") == std::string::npos) return 0;
    if (print) printf("        left: %s\n", dir.c_str());
    return 1;
  }
  if (host::kind(dir) == host::IS_DIR && host::list(dir, names)) for (auto& f : names) n += leftIn(dir + "/" + f, print);
  return n;
}
static bool has(const char* p) { return host::kind(s_dev + p) != host::NONE; }
static const char* MAP = "/sd/files/maps/12/655/1430.png";
static void lose(const char* what) {           // flash, nvs or both, as another firmware or an erase leaves them
  for (const char* d : {"flash", "nvs"}) if (strstr(what, d)) { host::removeTree(s_dev + "/" + d); host::mkdirs(s_dev + "/" + d); }
}

static void tNormal() {
  printf("normal restore\n");
  device("n0", "seeded");
  check(allOld(state()), "a restart changes nothing");
  device("n1", "seeded"); lose("flash");
  State s = state();
  check(allOld(s), ("store erased: all back from the card (" + show(s) + ")").c_str());
  device("n2", "seeded"); lose("flash nvs");
  s = state();
  check(allOld(s), ("store and settings erased: all back from the card (" + show(s) + ")").c_str());
  device("n3", "seeded"); lose("flash");
  s = state({"card=out"});
  check(s.key == 1 && s.name == 1 && s.oldChans == CHANNELS - 1 && s.oldContacts == 0,
        ("store erased, no card: key, name and channels from the safety copy (" + show(s) + ")").c_str());
  s = state();
  check(s.oldContacts == CONTACTS && s.oldMsgs == MESSAGES, ("...and the rest once the card is back (" + show(s) + ")").c_str());
}

static void tErase() {
  printf("erase sd backups\n");
  device("e0", "seeded");
  start({"erase"});
  check(said() == "sd backups erased", said().c_str());
  check(leftIn("e0/sd") == 0, "nothing of the owner's is left on the card");
  check(has(MAP), "maps stay");
  const State s = state();
  check(allOld(s), ("what is on the device stays, after a restart too (" + show(s) + ")").c_str());
  device("e1", "seeded");
  start({"sdfail=1", "erase"});
  bug("erase-says-done", said() != "sd backups erased", ("a card that takes no writes: it says \"" + said() + "\", files still there").c_str());
}

static void afterReset(const char* name) {
  State s = state();
  check(noneOld(s), (std::string(name) + ": nothing old on the device (" + show(s) + ")").c_str());
  check(leftIn(s_dev + "/flash") + leftIn(s_dev + "/nvs") == 0, "no byte of it in flash or settings storage (inw-keep)");
  start({"use"});
  s = state();
  check(noneOld(s) && s.contacts == 1, ("used, restarted: still nothing old (" + show(s) + ")").c_str());
  start({"backup"});
  s = state({"day=1"});
  check(noneOld(s), "backed up, restarted next day: still nothing old");
  lose("flash nvs");
  s = state();
  check(noneOld(s) && s.contacts == 1, "store lost after that: the new owner's data comes back, not the old");
}

static void tReset() {
  printf("reset everything\n");
#ifndef SIM_PAGER
  device("r0", "seeded");
  check(start({"resetmenu"}) == hw::RESTART, "Settings > Backups > reset everything restarts the device");
#else
  device("r0", "seeded");
  check(start({"reset"}) == hw::RESTART, "reset everything restarts the device");
#endif
  check(leftIn("r0/sd") == 0 && has(MAP), "the card: backups gone, maps stay");
  check(start({}) == hw::RESTART, "the next start wipes and restarts");
  afterReset("reset");

  device("r1", "seeded");
  go({"card=out", "reset"}, {"card=out"});
  State s = state({"card=out"});
  check(noneOld(s), "no card in: nothing old on the device");
  s = state();
  bug("card-put-back", noneOld(s), ("the card put back after the reset: " + show(s)).c_str());
  start({"use"});
  s = state();
  check(!s.oldContacts && !s.key, "...contacts and key stay gone once it is in use");

  device("r2", "seeded");
  go({"sdfail=1", "reset"}, {"sdfail=1"});
  s = state();
  bug("unerasable-card", noneOld(s), ("a card that takes no writes: " + show(s)).c_str());
}

static void tInstaller() {
  printf("the installer's two\n");
  device("w1", "seeded");
  go({"wipe1"});
  State s = state();
  check(s.key == 1 && s.name == 1 && !s.oldContacts && !s.oldChans, ("start fresh: key and name stay, contacts and channels go (" + show(s) + ")").c_str());
  bug("hist-keep-returns", !s.oldMsgs, ("start fresh, hist.keep.log on the card: " + show(s)).c_str());
  device("w2", "seeded");
  go({"wipe2"});
  s = state();
  check(!s.oldContacts && !s.oldChans && !s.key && !s.name && !s.settings, ("reset everything: no old contacts, channels, key or settings (" + show(s) + ")").c_str());
  bug("hist-keep-returns", !s.oldMsgs, ("reset everything, hist.keep.log on the card: " + show(s)).c_str());
  for (const char* w : {"wipe1", "wipe2"}) {
    device("w3", "seeded");
    host::remove("w3/sd/files/inw/hist.keep.log");
    go({w});
    s = state();
    check(!s.oldMsgs && !s.oldContacts, (std::string(w) + " without that file: messages stay gone").c_str());
  }
}

static void tCard() {
  printf("cards\n");
  device("c0", "seeded");
  start({"format"});
  check(said() == "formatted" && !has(MAP) && leftIn("c0/sd") == 0, ("format a card that works: " + said() + ", all gone").c_str());
  State s = state({"backup"});
  check(allOld(s) && s.card == SD_MOUNTED && has("/sd/files/inw/contacts3"), "...the device keeps its data and backs up to it");
  for (const char* k : {"exfat", "gpt", "blank"}) {
    device("c1");
    s = state({std::string("insert=") + k});
    check(s.card == SD_UNREADABLE, (std::string(k) + ": seen as a card that can't be read").c_str());
    start({"formatbad"});
    check(said() == "formatted" && state().card == SD_MOUNTED, (std::string(k) + ": " + said()).c_str());
  }
  device("c2", "seeded");
  start({"formatbad"});
  check(said() == "this card works: not formatting it" && has(MAP), "\"format this card\" refuses one that works");
  check(state({"card=out"}).card == SD_NONE, "no card: seen as none");
  start({"card=dead", "format"});
  check(said() == "couldn't format it" && has(MAP), ("a card that reads nothing: " + said()).c_str());
  check(state({"card=dead"}).card == SD_UNREADABLE, "...seen as a card that can't be read");
}

static void tFull() {
  printf("full storage and failed writes\n");
  int lost = 0, n = 0;
  std::string first;
  // Nothing changed since the last backup, so each file on the card should end up whole.
  std::vector<std::string> files;               // each against the flash file it is a copy of
  host::list("seeded/sd/files/inw", files);
  std::string shrunk;
  const long list = CONTACTS * 152;             // room for that, and a little less or more
  for (long room : {100L, list - 100, list + 50, list + 200, list + 500}) {
    device("f0", "seeded");
    start({"sdfree=" + std::to_string(room), "backup"});
    std::string cut;
    for (auto& f : files) {
      const std::string was = "f0/flash/" + f, is = "f0/sd/files/inw/" + f;
      if (host::kind(was) == host::IS_FILE && host::size(is) < host::size(was))
        cut += " " + f + " " + std::to_string(host::size(was)) + "->" + std::to_string(host::size(is));
    }
    if (cut.size()) shrunk += "\n          " + std::to_string(room) + " bytes free:" + cut + "; it says \"" + said() + "\"";
  }
  bug("full-card-spoils-backup", shrunk.empty(), ("backup to a nearly full card must not cut short what was there" + shrunk).c_str());
  // The card stops taking writes at each point of a backup in turn.
  bool stamped = false;
  int saidFine = 0;
  device("f1", "seeded");
  start({"day=2", "backup"});
  const std::string full = said();
  std::string cc;
  host::readAll("f1/cardchanges.txt", cc);
  const int writes = atoi(cc.c_str());
  check(leftIn("f1/sd", false) > 12, ("a backup that goes well: " + full).c_str());
  for (int at = 1; at <= writes; at++) {
    device("f1", "seeded");
    const unsigned long before = state().backedUp;
    start({"day=2", "sdfail=" + std::to_string(at), "backup"});
    const std::string r = said();
    const State now = state();
    if (now.backedUp != before) { stamped = true; if (r == full) saidFine++; }
    if (!allOld(now)) check(false, "device data hurt by a failed backup");
    lose("flash nvs");
    const State s = state();
    n++;
    if (!allOld(s)) { if (!lost++) first = "write " + std::to_string(at) + ", " + show(s); }
  }
  bug("failed-backup-loses-old", !lost, (std::to_string(lost) + " of " + std::to_string(n) + " failure points leave a card that no longer restores everything; first: " + first).c_str());
  bug("failed-backup-stamped", !stamped, "a backup that failed is still recorded as the last sd backup");
  bug("failed-backup-says-fine", !saidFine, (std::to_string(saidFine) + " of them say \"" + full + "\" like a good one").c_str());
  device("f2", "seeded"); lose("flash");
  State s = state({"flashfree=3000"});
  printf("        restoring onto a nearly full store: %s\n", show(s).c_str());
  s = state();
  bug("restore-full-new-key", allOld(s), ("...and once there is room, all of it (" + show(s) + ")").c_str());
}

// GitHub #17: settings storage that will not take the settings.
static void tSettings() {
  printf("settings that can't be stored (GitHub #17)\n");
  device("s0", "seeded");
  start({"nvsfail=1", "bigtext"});
  const std::string mirror = [] { std::string d; host::readAll("s0/flash/ui.bin", d); return d; }();
  const State s = state();
  bug("settings-lost-nvs-full", s.text == 1, ("a change made while NVS is full: the setting is " + std::to_string(s.text) + " after a restart, was set to 1 (2 before)").c_str());
  check(mirror.size() > 100, "...the flash copy (/ui.bin) had been written");
}

// The power goes at every change in turn. first: what is running then.
static void sweep(const char* name, const char* from, const Args& first, const std::function<bool(const State&)>& good,
                  const char* what, const char* bugId, bool loseAfter = false) {
  int n = 0, bad = 0;
  std::string where;
  for (int at = 1; at < 400; at++) {
    device(name, from);
    if (first.size() && first[0] == "lost") lose("flash nvs");
    Args a = {"cut=" + std::to_string(at)};
    for (auto& x : first) if (x != "lost") a.push_back(x);
    const int c = start(a);
    if (c != hw::CUT) {
      if (c != hw::DONE && c != hw::RESTART) check(false, ("ended with " + std::to_string(c)).c_str());
      break;
    }
    n++;
    State s = state();
    bool ok = good(s);
    if (ok && loseAfter) { lose("flash nvs"); s = state(); ok = good(s); }
    if (!ok) {
      std::string log, line;
      host::readAll("log-" + s_dev + ".txt", log);
      const size_t p = log.rfind("[hw] power cut");
      if (p != std::string::npos) line = log.substr(p + 5, log.find('\n', p) - p - 5);
      while (!line.empty() && line.back() == '\r') line.pop_back();
      if (bad < 4) where += "\n          " + line + " -> " + show(s);
      bad++;
    }
  }
  const std::string t = std::string(what) + ": " + std::to_string(n - bad) + " of " + std::to_string(n) + " cuts come out right" + where;
  if (!n) check(false, (std::string(what) + ": no cut happened").c_str());
  else if (bugId) bug(bugId, !bad, t.c_str());
  else check(!bad, t.c_str());
}
static void tEvents() {
  printf("GPS, battery and messages arriving\n");
  device("v0", "seeded");
  auto ev = [] { std::string d; host::readAll("v0/events.txt", d); return d; };
  start({"gps:47.6588,-117.4260", "battery:45", "plug:1", "events"});
  check(ev().find("1 47.6588 -117.4260 9 2026-09-27 45 1 0") == 0, ("a fix, 45% charging: " + ev()).c_str());
  start({"gpsbad:47.6588,-117.4260", "events"});
  check(ev().find("0 0.0000") == 0, "a sentence with a bad checksum is not a fix");
  start({"gps:-33.8688,151.2093", "events", "gpslost", "wait:20"});
  check(ev().find("1 -33.8688 151.2093") == 0, "south and east come out right");
  start({"gps:47.6588,-117.4260", "gpslost", "events"});
  check(ev().find("0 47.6588") == 0, "a lost fix is not fresh");
  check(start({"dm:OLDIECONTACT3/OLDIEMSG hello", "chan:#OLDIECHAN1/Trailhead/OLDIEMSG at the top", "events"}) == hw::DONE &&
        ev().size() && ev().back() == '2', "a DM and a channel message: 2 unread");
  start({"events"});
  check(ev().size() && ev().back() == '2' && state().oldMsgs == MESSAGES + 2, "still there and unread after a restart");
  // Six minutes after the start, a day later: the automatic backup.
  start({"day=1", "wait:360", "tick"});
  lose("flash nvs");
  check(state().oldMsgs == MESSAGES + 2, "the automatic backup had them: back after the store is lost");
}
static int num(const std::string& s, const char* k);
static void tPulled();
static void tAlive() {
  printf("the automatic backup with the radio going on\n");
  device("al0", "seeded");
  start({"day=1", "wait:360", "tickalive"});
  std::string s = said(); printf("          %s\n", s.c_str());
  check(num(s, "served") > 20 && num(s, "most") <= 8, "the radio is served between the blocks");
  check(num(s, "waited") > 0 && num(s, "left") == 0, "what comes in waits, and is saved after it");
  check(num(s, "card") == 1 && num(s, "after") == 1, "the card has the messages of before, whole; the device has the new one too");
  device("al1", "seeded");
  start({"day=1", "wait:360", "tickwoken"});
  s = said(); printf("          %s\n", s.c_str());
  check(num(s, "served") >= 3 && num(s, "served") < 6, "a message that lights the screen ends it at once");
  check(num(s, "left") == 0 && num(s, "after") == 1, "and is saved");
}
// A save cut short between its new copy and the old one's going, for each file on its own and all
// at once: the leftover is settled at the start, without the long check, and nothing is lost.
static void tLeftover() {
  printf("leftovers of a cut-short save\n");
  const char* const SIDE[] = {"/hist_read.bin", "/hist_route.bin", "/hist_region.bin", "/regions.bin", "/chregion.bin"};
  auto path = [](const char* f, const char* end = "") { return s_dev + "/flash" + f + end; };
  auto log = [] { std::string d; host::readAll("log-" + s_dev + ".txt", d); return d; };
  std::string whole[5];
  // (The ways and the regions of the first twenty messages: the seed has none.)
  std::string ways, names;
  for (uint32_t id = 1; id <= 20; id++) { ways.append((char*)&id, 4); ways += std::string("\1\3abc", 5); names.append((char*)&id, 4); names += std::string("\3inw", 4); }
  device("lseed", "seeded"); host::writeAll(path(SIDE[1]), ways); host::writeAll(path(SIDE[2]), names);
  for (int i = 0; i < 5; i++) host::readAll(std::string("lseed/flash") + SIDE[i], whole[i]);
  int kept = 0, gone = 0, quick = 0, swapped = 0, torn = 0, n = 0;
  for (int i = 0; i <= 5; i++) {                             // 5: all of them
    device("l0", "lseed");
    for (int k = 0; k < 5; k++) if (i == k || i == 5) host::writeAll(path(SIDE[k], ".tmp"), whole[k].substr(0, whole[k].size() / 2) + "xx");
    n++;
    kept += allOld(state());
    bool g = true;
    for (int k = 0; k < 5; k++) { std::string d; host::readAll(path(SIDE[k]), d); g = g && !has((std::string("/flash") + SIDE[k] + ".tmp").c_str()) && d == whole[k]; }
    gone += g;
    quick += log().find("restore skipped") != std::string::npos;
  }
  check(kept == n && gone == n, ("the new copy half written: dropped, the old one stays (" + std::to_string(min(kept, gone)) + " of " + std::to_string(n) + ")").c_str());
  check(quick == n, ("...without the full restore check (" + std::to_string(quick) + ")").c_str());
  n = 0; quick = 0;
  for (int i = 0; i <= 5; i++) {
    device("l1", "lseed");
    int there = 0;
    for (int k = 0; k < 5; k++) if ((i == k || i == 5) && whole[k].size()) { host::writeAll(path(SIDE[k], ".tmp"), whole[k]); host::remove(path(SIDE[k])); there++; }
    if (!there) continue;
    n++;
    bool g = allOld(state());
    for (int k = 0; k < 5; k++) { std::string d; host::readAll(path(SIDE[k]), d); g = g && !has((std::string("/flash") + SIDE[k] + ".tmp").c_str()) && d == whole[k]; }
    swapped += g;
    quick += log().find("restore skipped") != std::string::npos;
  }
  check(n && swapped == n, ("the old one gone already: the new one takes its place (" + std::to_string(swapped) + " of " + std::to_string(n) + ")").c_str());
  check(quick == n, ("...without the full restore check (" + std::to_string(quick) + ")").c_str());
  // The very first save of one, cut short: half a file, and no older one.
  n = 0;
  for (int i = 0; i < 5; i++) for (size_t cut : {(size_t)0, (size_t)1, whole[i].size() / 2, whole[i].size() ? whole[i].size() - 1 : 0}) {
    device("l2", "lseed");
    host::remove(path(SIDE[i])); host::writeAll(path(SIDE[i], ".tmp"), whole[i].substr(0, cut));
    n++;
    torn += allOld(state()) && !has((std::string("/flash") + SIDE[i] + ".tmp").c_str());
  }
  check(torn == n, ("the first save ever, torn: it starts and all else is there (" + std::to_string(torn) + " of " + std::to_string(n) + ")").c_str());
  printf("        (sizes: %d %d %d %d %d)\n", (int)whole[0].size(), (int)whole[1].size(), (int)whole[2].size(), (int)whole[3].size(), (int)whole[4].size());
}
static bool allOrNone(const State& s) { return allOld(s) || noneOld(s); }

static void tCutReset() {
  printf("power cuts in a reset\n");
  // Before the mark is stored the device simply hasn't been reset; the card may be erased.
  sweep("p0", "seeded", {"reset"}, allOrNone, "asking for it", nullptr);
  device("pending", "seeded");
  start({"reset"});
  for (const char* e : {"erase=low", "erase=high"})
    sweep("p1", "pending", {e}, noneOld, (std::string("the wipe, from the menu, ") + e).c_str(), "cut-wipe-restores");
  device("pending2", "seeded");
  host::remove("pending2/sd/files/inw/hist.keep.log");
  start({"wipe2"});
  for (const char* e : {"erase=low", "erase=high"})
    sweep("p2", "pending2", {e}, noneOld, (std::string("the wipe, from the installer (exports on the card), ") + e).c_str(), "cut-wipe-restores");
}
static void tCutBackup() {
  printf("power cuts in a backup\n");
  sweep("b0", "seeded", {"backup"}, allOld, "backup: the device keeps all of it", nullptr);
  sweep("b1", "seeded", {"backup"}, allOld, "backup: the card still restores all of it", "cut-backup-loses", true);
}
static void tCutRestore() {
  printf("power cuts and read errors in a restore\n");
  sweep("t0", "seeded", {"lost"}, allOld, "restore: finished by the next start", "cut-restore");
  // The card stops reading during the first start on an empty store, and works again on the
  // next. A new key is made meanwhile, which stays; the lists should still all come back.
  int n = 0, bad = 0, keys = 0;
  std::string where;
  const char* only = getenv("HW_AT");          // one point, its log left to read
  for (int at = only ? atoi(only) : 1; at < 200 && !(only && n); at++) {
    device("t1", "seeded"); lose("flash nvs");
    const State mid = state({"sdreadfail=" + std::to_string(at)});
    if (allOld(mid)) break;
    n++;
    const State s = state();
    if (s.key != 1) keys++;
    if (s.oldContacts != CONTACTS || s.oldChans != CHANNELS - 1 || s.oldMsgs != MESSAGES) { if (bad++ < 4) where += "\n          read " + std::to_string(at) + " on fails -> " + show(s); }
  }
  check(!bad, ("the card stops reading during a restore, then works again: " + std::to_string(n - bad) + " of " + std::to_string(n) + " points get all contacts, channels and messages back" + where).c_str());
  bug("read-error-new-key", !keys, ("...and at " + std::to_string(keys) + " of them the device goes on with a new key, the old one still on the card").c_str());
}

// The card and the screen in use (stalls(), above).
static void tStalls() {
  printf("nothing on the card is waited for with the screen in use\n");
  auto num = [](const std::string& s, const char* k) { const size_t p = s.find(std::string(k) + "="); return p == std::string::npos ? -1 : atoi(s.c_str() + p + strlen(k) + 1); };
  device("w0", "seeded");
  start({"card=out", "stalls"});
  std::string s = said();
  printf("          no card: %s\n", s.c_str());
  check(num(s, "maplooks") >= 0 && num(s, "maplooks") <= 2, "no card: two minutes on the map look for one twice at most");
  check(num(s, "menulooks") == 0, "no card: the menu of a message doesn't look for one");
  device("w3", "seeded");
  start({"card=out", "putin"});
  s = said();
  printf("          put in: %s\n", s.c_str());
  check(num(s, "none") == 0 && num(s, "nonelooks") == 0, "no card: asked for twenty times, never waited for");
  check(num(s, "bad") == 0 && num(s, "badlooks") == 1, "a card that can't be read is tried once, not at every menu");
  check(num(s, "in") == 20 && num(s, "inlooks") == 1, "a card put in while it runs: its older messages are there at the next menu");
  check(num(s, "rest") == 0 && num(s, "back") == 20, "one that failed rests; taken out and put back it is used at once");
  check(num(s, "dark") == 1, "and with the screen dark it is found by itself");
  device("w1", "seeded");
  start({"stalls"});
  s = said();
  printf("          card in: %s\n", s.c_str());
  check(num(s, "held") == 0, "tiles that come in while the wheel turns wait for it to stop");
  check(num(s, "tilepasses") >= 6 && num(s, "tilesleft") == 0, "and are then written one between two frames");
  check(num(s, "points") >= 20 && num(s, "lines") == num(s, "points") + 1, "a trail's points are all in its file once it stops");
  check(num(s, "walkpasses") >= 1 && num(s, "walkpasses") <= 5, "and with the screen in use are written every half a minute, not one by one");
}

// The card comes out in mid-write, at each write of a backup in turn.
static void tPulled() {
  printf("a card pulled out\n");
  device("x0", "seeded");
  start({"pulled"});
  std::string s = said();
  printf("          %s\n", s.c_str());
  check(num(s, "before") == 1 && num(s, "after") == 0, "with the map open: noticed");
  check(num(s, "waits") >= 0 && num(s, "waits") <= 6 && num(s, "looks") <= 2, "and waited for once, not at every tile");
  check(num(s, "back") == 1, "put back: used again by itself");
  check(num(s, "saidnone") == 1 && num(s, "chatwaits") <= 4, "older messages: says there is no card, and lets go of it");
  device("x1", "seeded");
  start({"day=2", "backup"});
  std::string cc;
  host::readAll("x1/cardchanges.txt", cc);
  const int writes = atoi(cc.c_str());
  int hurt = 0, lost = 0, stuck = 0;
  std::string first;
  for (int at = 1; at <= writes; at++) {
    device("x1", "seeded");
    if (start({"day=2", "sddead=" + std::to_string(at), "backup"}) != hw::DONE) stuck++;
    if (!allOld(state())) hurt++;                       // the card in again
    lose("flash nvs");
    const State now = state();
    if (!allOld(now) && !lost++) first = "write " + std::to_string(at) + ", " + show(now);
  }
  check(writes > 10 && !stuck && !hurt, ("out at each of the " + std::to_string(writes) + " writes of a backup: the device keeps all of it").c_str());
  check(!lost, ("...and the card, back in, still restores everything (" + std::to_string(lost) + " don't" + (first.size() ? "; first: " + first : "") + ")").c_str());
}

static int num(const std::string& s, const char* k) {
  const size_t p = (" " + s).find(" " + std::string(k) + "=");
  return p == std::string::npos ? -1 : atoi(s.c_str() + p + strlen(k) + 1);
}
static void tStuck() {
  printf("a card in the slot that doesn't answer\n");
  device("x0", "seeded");
  start({"stuck"});
  const std::string s = said();
  printf("          %s\n", s.c_str());
  check(num(s, "in1") == 1 && num(s, "whole1") == 1 && num(s, "cycles1") == 1, "its power off and on once: used");
  check(num(s, "in2") == 1 && num(s, "whole2") == 1 && num(s, "cycles2") == 0, "one that answers but can only be read slowly: used too");
  check(num(s, "in3") == 0 && num(s, "cycles3") == 1, "one that never does: tried once, not over and over");
}
static void tWriter() {
  printf("the background writer with someone at the screen\n");
  device("x0", "seeded");
  start({"writer"});
  const std::string s = said();
  printf("          %s\n", s.c_str());
  check(num(s, "heldgame") == 1 && num(s, "held170") == 1, "300 kB of contacts wait while a game is open");
  check(num(s, "msggame") == 1 && num(s, "smallgame") == 1, "...and a message and a small file don't wait behind them");
  check(num(s, "limit") == 1, "three minutes on they are written all the same, saved again meanwhile or not");
  check(num(s, "typing50") == 1 && num(s, "typing70") == 1 && num(s, "typing190") == 1, "under someone's fingers all day: messages after a minute, small files after three");
  check(num(s, "logheld") == 1 && num(s, "logorder") == 1, "a message that comes while the whole log waits to be written again goes in after it");
  check(num(s, "flush") == 1 && num(s, "flushms") < 1000, "a restart in the middle of a game writes everything first");
  check(num(s, "onlyheard") == 0 && num(s, "wanders") == 0, "contacts only heard again, or a GPS wandering: not written at once");
  check(num(s, "moved") == 1 && num(s, "favourite") == 1 && num(s, "renamed") == 1 && num(s, "path") == 1 && num(s, "newcontact") == 1 && num(s, "gone") == 1,
        "moved, favourite, renamed, a path, a new one, one gone: written");
  check(num(s, "in58min") == 0 && num(s, "in62min") == 1 && num(s, "lit62min") == 0 && num(s, "lit122min") == 1, "the times: after an hour in the dark, two with the screen lit");
  check(num(s, "outright") == 1, "...and always when asked outright (restart, power off)");
  check(num(s, "afterfail") == 1, "after a save that failed the next one is written");
  check(num(s, "day") >= 0 && num(s, "day") <= 24 && num(s, "daynew") <= 28, ("a day of adverts: " + std::to_string(num(s, "day")) + " saves where there were 72, " + std::to_string(num(s, "daynew")) + " with a new node every 6 hours").c_str());
  // 300 kB swapped in, cut at each point, and flash that fails at each point.
  sweep("x1", "seeded", {"bigsave"}, allOld, "2000 contacts being saved: the old list or the new", nullptr);
  int n = 0, bad = 0;
  for (int at = 1; at < 60; at++) {
    device("x2", "seeded");
    start({"flashfail=" + std::to_string(at), "flashfailn=2", "bigsave"});
    const State now = state();
    std::string l;
    host::readAll("log-x2.txt", l);
    n++;
    if (!allOld(now)) bad++;
    if (at > 1 && l.find("retrying") == std::string::npos && l.find("FAILED") == std::string::npos && host::size("x2/flash/contacts3") == 2000 * 152) break;
  }
  check(!bad, (std::to_string(n) + " points where flash refuses twice during that save: nothing is lost").c_str());
}

// The rests between accesses to flash (src/flash_pace.h), on a model of the store: a lookup
// reads a page of each of 2144 blocks, 300 kB is 19 pieces of 64 pages with two lookups each,
// deleting the old copy is 2400 small writes. How long a picture of 30 ms takes meanwhile.
#include "flash_pace.h"
static void tPace() {
  printf("the store rests while the screen is in use\n");
  for (int paced = 0; paced < 2; paced++) {
    FlashPace p = {};
    double t = 1000, stopped = 0;               // us
    std::vector<std::pair<double, double>> free;   // when the other core may run, and for how long
    auto op = [&](double took, double between, int count) {
      for (int i = 0; i < count; i++) {
        free.push_back({t, between}); t += between;
        t += took; stopped += took;
        const uint32_t ms = flashPace(&p, (uint32_t)t, (uint32_t)took, !paced);
        if (ms) { free.push_back({t, ms * 1000.0}); t += ms * 1000.0; }
      }
    };
    for (int piece = 0; piece < 19; piece++) { op(60, 15, 2 * 2144); op(700, 40, 64); op(80, 15, 64); }
    op(100, 15, 2400);
    op(45000, 50, 4);                           // blocks erased
    double worst = 0;
    for (size_t i = 0; i < free.size(); i += 97) {      // a picture begun here: 30 ms of work
      double need = 30000, at = free[i].first;
      size_t k = i;
      for (; k < free.size() && need > 0; k++) { at = free[k].first + min(need, free[k].second); need -= free[k].second; }
      if (need <= 0) worst = max(worst, at - free[i].first);
    }
    printf("          %s: %.1f s in all, %.1f s of it flash, a picture of 30 ms takes %.0f ms at worst\n", paced ? "with rests" : "without", t / 1e6, stopped / 1e6, worst / 1000);
    if (paced) check(worst < 110000 && t < stopped * 3.6, "a 30 ms picture stays under 110 ms, block erases and all");
    else check(worst > 120000, "without rests it takes far longer (the model shows what the device did)");
  }
  FlashPace p = {};
  int rests = 0;
  for (int i = 1; i < 2000; i++) rests += flashPace(&p, i * 1000, 100, 0) > 0;
  check(!rests, "accesses far apart need no rests");
}

// Any file at all with something wrong in it, on flash, in the settings' own store or on the
// card, and sometimes everything gone but the card: the device comes up and can be looked at.
static uint32_t s_rnd = 1;
static int upto(int n) { s_rnd ^= s_rnd << 13; s_rnd ^= s_rnd >> 17; s_rnd ^= s_rnd << 5; return n > 0 ? s_rnd % n : 0; }
static void filesIn(const std::string& dir, std::vector<std::string>& out) {
  std::vector<std::string> names;
  if (host::kind(dir) == host::IS_FILE) { out.push_back(dir); return; }
  if (host::list(dir, names)) for (auto& f : names) filesIn(dir + "/" + f, out);
}
static std::string harm(std::string d) {
  switch (upto(7)) {
    case 0: return "";
    case 1: d.resize(upto(d.size() + 1)); return d;                                                 // cut short
    case 2: for (int i = upto(400); i >= 0; i--) d += (char)upto(256); return d;                    // more on the end
    case 3: for (char& c : d) c = (char)upto(256); return d;                                        // nothing of it left
    case 4: { const size_t at = upto(d.size() + 1), n = std::min<size_t>(upto(600), d.size() - at); for (size_t i = 0; i < n; i++) d[at + i] = (char)(n & 1 ? 0xFF : 0); return d; }   // a block of it
    case 5: { const size_t at = upto(d.size() + 1); d.erase(at, upto(40)); return d; }              // the rest moved up
    default: for (int i = upto(30); i >= 0 && !d.empty(); i--) d[upto(d.size())] = (char)upto(256); return d;
  }
}
static void tFiles() {
  printf("damaged files\n");
  const char* seed = getenv("HW_AT");
  const time_t t0 = time(nullptr);
  int n = 0, up = 0, kept = 0, cards = 0;
  for (uint32_t s = seed ? atoi(seed) : 1; time(nullptr) - t0 < 150 && !(seed && n); s++, n++) {
    s_rnd = s * 2654435761u | 1; for (int i = 0; i < 8; i++) upto(2);
    device("f0", "seeded");
    const bool cardOnly = !upto(4);
    if (!cardOnly && !upto(3)) lose(upto(2) ? "flash" : "flash nvs");
    std::vector<std::string> files;
    if (cardOnly) filesIn("f0/sd/files", files); else { filesIn("f0/flash", files); filesIn("f0/nvs", files); filesIn("f0/sd/files", files); }
    std::string did;
    for (int k = upto(cardOnly ? 12 : 5); k >= 0 && !files.empty(); k--) {
      const std::string& f = files[upto(files.size())];
      std::string d; host::readAll(f, d);
      host::writeAll(f, harm(d)); did += " " + f;
    }
    const State st = state();
    int c = st.contacts < 0 ? -1 : start({"look"});
    if (c == hw::DONE) { host::remove("f0/state.txt"); c = state().contacts < 0 ? -2 : 0; }          // and once more, on what it made of that
    if (!c) up++; else printf("        FAIL: %u, ended with %d:%s\n", (unsigned)s, c, did.c_str());
    if (cardOnly) { cards++; State s2 = st; s2.oldMsgs = std::min(s2.oldMsgs, MESSAGES);      // a message damaged on the card can come back beside the good one
      if (allOld(s2)) kept++; else printf("        FAIL: %u, a damaged card, the device lost something (%s):%s\n", (unsigned)s, show(st).c_str(), did.c_str()); }
  }
  check(n && up == n, (std::to_string(up) + " of " + std::to_string(n) + " came up, showed every screen and came up again").c_str());
  check(cards == kept, (std::to_string(kept) + " of " + std::to_string(cards) + " with only the card damaged lost nothing").c_str());
}

// A chat read to its end and cleared: what comes in it after the next start is new.
static void tCleared() {
  printf("messages after a chat was cleared\n");
  for (const char* how : {"clearchat", "clearall"}) {
    device("y0", "seeded");
    start({how});
    start({"newafter"});
    check(said() == "had=0 unread=70 odd=0", (std::string(how) + ", a restart, 70 new messages: " + said()).c_str());
  }
}

static void tFullCard() {
  printf("a full card: exports and map tiles\n");
  // Those of the seeding go first: its clock stands where ours does, and so would the name.
  auto exports = [](bool clear = false) {
    std::vector<std::string> f; int n = 0;
    if (host::list(s_dev + "/sd/files/inw", f)) for (auto& x : f) if (x.find("meshcore_config") != std::string::npos) { n++; if (clear) host::remove(s_dev + "/sd/files/inw/" + x); }
    return n;
  };
  device("y1", "seeded"); exports(true);
  start({"export"});
  check(said() == "exported 40 contacts to sd" && exports() == 1, ("room for it: " + said()).c_str());
  int bad = 0;
  std::string worst;
  for (int room : {0, 100, 3000, 5000, 9000}) {
    device("y1", "seeded"); exports(true);
    start({"sdfree=" + std::to_string(room), "export"});
    if (said().find("exported") == 0 || exports()) { bad++; worst = std::to_string(room) + " bytes free: \"" + said() + "\", " + std::to_string(exports()) + " file left"; }
  }
  check(!bad, ("no room: it says so and leaves no half file " + worst).c_str());
  const std::string tile = "y1/sd/files/tiles/12/700/1400.jpg";
  device("y1", "seeded");
  start({"onetile"});
  check(host::size(tile) == 200, "a tile is kept on the card");
  device("y1", "seeded");
  start({"sdfree=100", "onetile"});
  check(host::kind(tile) == host::NONE, "...and with no room, half a tile isn't");
}

static void tTrail() {
  printf("the trail over a gap in the fixes\n");
  device("y2", "seeded");
  start({"trailgap"});
  const std::string s = said();
  printf("          %s\n", s.c_str());
  check(num(s, "before") >= 9 && num(s, "after") >= 12, "it goes on at the other end of a drive with no fix");
  check(num(s, "wild") == 0 && num(s, "on") >= 4, "one wild fix is left out");
}

static int tests(int argc, char** argv) {
  s_outDir = argv[1];
  const char* only = argc > 3 ? argv[3] : "";
  std::string err;
  mkdir(argv[1]);
  if (!host::setRoot((s_outDir + "/simdata").c_str(), err)) { printf("%s\n", err.c_str()); return 2; }
  // The paths the firmware could be tricked into: none may leave the folder.
  const char* const OUTSIDE[] = {"../x", "a/../../x", "/x", "c:/x", "a\\..\\..\\x", "a//b", "a/.", ""};
  bool kept = true;
  for (const char* p : OUTSIDE) kept = kept && !host::safe(p);
  check(kept, "paths out of the data folder are refused");
  if (!kept) return 1;

  printf("a device and its card, seeded\n");
  device("seeded");
  check(start({"insert=fat32", "seed", "backup", "seedcard"}) == hw::DONE, "seeded, backed up");
  check(allOld(state()), "everything is on it after a restart");
  check(leftIn("seeded/flash", false) >= 6 && leftIn("seeded/nvs", false) >= 3 && leftIn("seeded/sd", false) >= 12, "and the search for old data finds it in all three places");
  const struct { const char* name; void (*fn)(); } PARTS[] = {
    {"normal", tNormal}, {"erase", tErase}, {"reset", tReset}, {"installer", tInstaller}, {"card", tCard},
    {"alive", tAlive}, {"stalls", tStalls}, {"pulled", tPulled}, {"stuck", tStuck}, {"writer", tWriter}, {"pace", tPace}, {"full", tFull}, {"settings", tSettings}, {"leftover", tLeftover}, {"events", tEvents}, {"cutreset", tCutReset}, {"cutbackup", tCutBackup}, {"cutrestore", tCutRestore}, {"files", tFiles}};
    {"alive", tAlive}, {"stalls", tStalls}, {"pulled", tPulled}, {"writer", tWriter}, {"pace", tPace}, {"full", tFull}, {"settings", tSettings}, {"cleared", tCleared}, {"fullcard", tFullCard}, {"trail", tTrail}, {"leftover", tLeftover}, {"events", tEvents}, {"cutreset", tCutReset}, {"cutbackup", tCutBackup}, {"cutrestore", tCutRestore}, {"files", tFiles}};
  bool any = false;
  for (auto& p : PARTS) if (!only[0] || !strcmp(only, p.name)) { p.fn(); any = true; }
  if (!any) { printf("no part called %s\n", only); return 2; }
  printf("%d ok, %d FAILED, %d checks show a bug in src/ (%d starts)\n", s_ok, s_bad, s_bugs, s_starts);
  return s_bad ? 1 : 0;
}

bool hwtest::wants(const char* m) { return !strcmp(m, "resettest") || !strcmp(m, "hwboot"); }
int hwtest::run(int argc, char** argv) { return !strcmp(argv[2], "hwboot") ? device(argc, argv) : tests(argc, argv); }
