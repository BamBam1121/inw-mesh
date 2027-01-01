// Squatch Mesh screen simulator: runs the firmware's screens on a PC and saves
// each frame as a PPM, the same way the pager's USB "shot" command composes one.
//
// usage: squatch_sim.exe <out dir>
#include <Arduino.h>
#include <sys/stat.h>
#include <functional>
#include <chrono>
#include <thread>
#include <vector>
#include "display_config.h"
#include "fx_motion.h"
#define private public      // the "draws" mode puts Nav's own state back after looking at a whole picture
#include "ui.h"
#undef private
#include "sim.h"
#include "flow.h"
#include "app.h"
#include "hold_erase.h"
#include "clip.h"
#include "node.h"
#include "history.h"
#include "settings.h"
#include "ui.h"
#include "fx.h"
#include "statusbar.h"
#include "touch.h"
#include "bootscreen.h"
#include "regions.h"
#include "battery.h"
#include "serve_net.h"
#include "sdguard.h"
#include "qrview.h"
#include "dataio.h"
#include "hw_node.h"      // the storage tests ("resettest")
#include "scenes.h"       // where the character stands, for the taps that poke him
// LovyanGFX's PNG writer (utility/lgfx_miniz.c), declared only in that file.
extern "C" void* tdefl_write_image_to_png_file_in_memory_ex(const void* img, int w, int h, int chans, size_t* len, unsigned int level, int flip);
void startSetup();   // settings_ui.cpp
#if BOARD_HAS_TOUCH
#include "hwcheck.h"
#include "touch_gt911.h"
#include "rotary.h"
#include "keyboard.h"
extern Keyboard keyboard;
#endif
#if INW_M9
#include "hwcheck.h"
#include "keyboard.h"
#include "rotary.h"
#include "backlight.h"
extern Keyboard keyboard;
static const char* const NODE_NAME = "Squatch M9";
static const char* const COUNT_ME_IN = "Count me in, bringing the M9";
#else
static const char* const NODE_NAME = "Squatch T-Deck";
static const char* const COUNT_ME_IN = "Count me in, bringing the T-Deck";
#endif

// The pager's own source (SIM_SRC) has no clock-aware pages and no touch.
#if SIM_OWN
static bool hasClock(View*) { return false; }
template <class T> static void navTouch(const T&) {}
#else
static bool hasClock(View* v) { return v->hasClock(); }
template <class T> static void navTouch(const T& e) { nav.touch(e); }
#endif

View* makeHomeView();
View* makeLockView();
#if SIM_OWN
int walkMain(int, char**) { return 2; }
#else
int walkMain(int argc, char** argv);   // walk.cpp
#endif

static const char* s_out = ".";

// ---- a believable little mesh ---------------------------------------------------------------
static void pub(uint8_t* p, uint8_t seed) { for (int i = 0; i < 32; i++) p[i] = (uint8_t)(seed * 37 + i * 11 + 5); }

static ContactInfo& addContact(const char* name, uint8_t type, uint8_t seed, uint8_t pathLen, uint32_t agoS) {
  ContactInfo& c = g_node->contacts[g_node->num_contacts++];
  memset(&c, 0, sizeof(c));
  pub(c.id.pub_key, seed);
  strlcpy(c.name, name, sizeof(c.name));
  c.type = type;
  c.out_path_len = pathLen;
  c.lastmod = sim::epoch - agoS;
  c.last_advert_timestamp = c.lastmod;
  return c;
}

static void addChannel(int idx, const char* name, uint8_t seed) {
  ChannelDetails& ch = g_node->channels[idx];
  strlcpy(ch.name, name, sizeof(ch.name));
  for (int i = 0; i < 32; i++) ch.channel.secret[i] = (uint8_t)(seed * 13 + i * 7 + 1);
  ch.channel.hash[0] = ch.channel.secret[0];
}

static void populate() {
  strlcpy(g_node->prefs().node_name, NODE_NAME, sizeof(g_node->prefs().node_name));
  // Positions round Spokane, in MeshCore's micro-degrees, so the map and the
  // distances have something to show. Basecamp is a favourite.
  auto at = [](ContactInfo& c, double lat, double lon) { c.gps_lat = (int32_t)(lat * 1e6); c.gps_lon = (int32_t)(lon * 1e6); };
  at(addContact("Mt Spokane RPT", ADV_TYPE_REPEATER, 1, 0, 120), 47.9217, -117.1133);
  at(addContact("Browne Mtn RPT", ADV_TYPE_REPEATER, 2, 1, 600), 47.6135, -117.3526);
  at(addContact("CDA Hill RPT", ADV_TYPE_REPEATER, 3, 2, 3000), 47.6905, -116.7640);
  at(addContact("Trailhead", ADV_TYPE_CHAT, 4, 1, 300), 47.8960, -117.1280);
  at(addContact("Ridge Runner", ADV_TYPE_CHAT, 5, 2, 900), 47.7512, -117.2050);
  ContactInfo& base = addContact("Basecamp", ADV_TYPE_CHAT, 6, 0, 60);
  at(base, 47.6720, -117.4080);
  base.flags |= 1;
  at(addContact("Silver Valley Room", ADV_TYPE_ROOM, 7, 2, 7200), 47.5410, -116.1210);
  addContact("Pine Marten", ADV_TYPE_CHAT, 8, 3, 86400);
  addChannel(0, "Public", 1);
  addChannel(1, "#inw", 2);
  addChannel(2, "#hiking", 3);
}

// The messages, fresh for each theme (opening a thread marks it read).
static void populateHistory() {
  history.clearAll();
  const uint32_t t = sim::epoch;
  const ConvKey pubc = ConvKey::channel(g_node->channels[0].channel.secret);
  const ConvKey inw = ConvKey::channel(g_node->channels[1].channel.secret);
  const ConvKey hike = ConvKey::channel(g_node->channels[2].channel.secret);
  const ConvKey trail = ConvKey::contact(g_node->contacts[3].id.pub_key);
  const ConvKey ridge = ConvKey::contact(g_node->contacts[4].id.pub_key);
  const uint8_t p1[] = {0x2A}, p2[] = {0x2A, 0x51}, p3[] = {0x71, 0x2A, 0x51};

  history.add(inw, 0, ST_RECV, "Ridge Runner", "Anyone copy from the north side of the lake?", t - 3100, 2, 22, p2, 2);
  history.add(inw, HF_OUT, ST_DELIVERED, NODE_NAME, "Loud and clear from Spokane", t - 3000);
  history.add(inw, 0, ST_RECV, "Pine Marten", "Copy. Browne Mtn repeater is back up", t - 2880, 3, 14, p3, 3);
  history.add(inw, 0, ST_RECV, "Trailhead", "Heading up Mt Spokane at 10, will check in from the top", t - 1500, 1, 30, p1, 1);
  history.add(inw, 0, ST_RECV, "Basecamp", "Nice. Coffee at the trailhead after?", t - 900, 0xFF, 36);
  history.markRead(inw);
  history.add(inw, 0, ST_RECV, "Ridge Runner", COUNT_ME_IN, t - 240, 2, 18, p2, 2);
  history.add(pubc, 0, ST_RECV, "Silver Valley Room", "Weekly net tonight at 7 on Public", t - 7000, 2, 8, p2, 2);
  history.add(pubc, HF_OUT, ST_SENT, NODE_NAME, "Checking in from the valley", t - 6800);
  history.markRead(pubc);
  history.add(hike, 0, ST_RECV, "Trailhead", "Snow at 5000 ft already", t - 1800, 1, 20, p1, 1);
  history.add(trail, 0, ST_RECV, "Trailhead", "At the summit, signal is great up here", t - 600, 1, 26, p1, 1);
  history.add(trail, HF_OUT, ST_DELIVERED, NODE_NAME, "Nice! How many hops to you?", t - 540);
  history.add(trail, 0, ST_RECV, "Trailhead", "Just one, straight through Mt Spokane", t - 500, 1, 26, p1, 1);
  history.markRead(trail);
  history.add(ridge, 0, ST_RECV, "Ridge Runner", "Save me a seat", t - 200, 2, 16, p2, 2);
}

// ---- output ---------------------------------------------------------------------------------
static void savePPM(Canvas& g, const char* name) {
  char path[512];
  snprintf(path, sizeof(path), "%s/%s.ppm", s_out, name);
  FILE* f = fopen(path, "wb");
  if (!f) { printf("can't write %s\n", path); return; }
  fprintf(f, "P6\n%d %d\n255\n", (int)g.width(), (int)g.height());
  for (int y = 0; y < g.height(); y++)
    for (int x = 0; x < g.width(); x++) {
      const uint16_t c = g.readPixel(x, y);
      const uint8_t rgb[3] = { (uint8_t)(((c >> 11) & 31) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31) };
      fwrite(rgb, 1, 3, f);
    }
  fclose(f);
  printf("saved %s\n", name);
}

int askedTest(void (*shot)(const char*));   // asked_test.cpp
int namesTest(void (*shot)(const char*));
int leaksTest();                            // worn_test.cpp
int crashTest();                            // test_crash.cpp
int faultsTest();                           // faults_test.cpp
int soundTest(const char* dir, void (*shot)(const char*));           // sound_test.cpp
void savePicture(const char* name) { savePPM(nav.canvas(), name); }
// What the USB "shot" command does: the screen as the panel would show it.
static void shot(const char* name) {
  View* v = nav.top();
  Canvas& g = nav.canvas();
  g.fillScreen(theme.bg);
  if (v && !v->isLock()) drawStatusBar(g, theme, !hasClock(v));
  if (v) v->draw(g);
  nav.drawOverlays(g);
  savePPM(g, name);
}

#if INW_M9
// ---- the ThinkNode M9's keys ------------------------------------------------------------------
// A press goes in at the key controller (sim/overlay/Wire.h) and comes out through the real
// driver and arrow keys (src/m9/keyboard.h, rotary.h). readKeys() is what main.cpp's loop()
// does with them on this board (BOARD_KEYS_ONLY, INW_M9): change the one, change the other.
enum : uint8_t { M9_LEFT = 0xB4, M9_UP = 0xB5, M9_DOWN = 0xB6, M9_RIGHT = 0xB7, M9_ENTER = 0x0D, M9_DEL = 0x08, M9_BACK = 0x86,
                 M9_HOME = 0x82, M9_CHATS = 0x81, M9_CONTACTS = 0x83, M9_ADVERT = 0x84, M9_MAP = 0x85, M9_QUICK = 0x88, M9_CTRL = 0x90 };
static Rotary rotary;
static HoldErase s_holdErase;

static void readKeys() {
  if (!keyboard.ok()) keyboard.begin(Wire);
  int8_t dx = 0, dy = 0;
  rotary.takeXY(dx, dy);
  bool backspace = false, anyKey = false;
  char chars[16];
  uint8_t nchars = 0;
  KeyEvent ev;
  while (keyboard.read(ev)) {
    if (!ev.pressed) continue;
    anyKey = true;
    if (ev.index == KEY_IDX_BACKSPACE) backspace = true;
    else if (ev.ch && nchars < sizeof(chars)) chars[nchars++] = ev.ch;
  }
  bool wake = false, lockIt = rotary.takeLongPress(), goHome = false;
  if (dimmer.asleep() && lockIt) { wake = true; lockIt = false; }
  if (m9kb::nav().enter) { m9kb::nav().enter = false; if (dimmer.asleep()) wake = true; }
  if (lockIt && nav.top() && !nav.top()->isHome() && !nav.top()->isLock()) { lockIt = false; goHome = true; }
  uint8_t action = m9kb::takeAction();
  if (dimmer.asleep()) {
    if (wake) {
      if (ui_settings.lockOnSleep) app::lock();
      nav.cancelTransition();
      nav.tick();
      nav.compose();
      dimmer.wakeInstant();
      fx::screenOn(nav.canvas());
      nav.invalidate();
    }
  } else if (lockIt) {
    nav.compose();
    fx::screenOff(nav.canvas());
    dimmer.sleepInstant();
    app::lock();
  } else {
    if (dx || dy) nav.roll(dx, dy);
    for (uint8_t i = 0; i < nchars; i++) {
      View* v = nav.top();
      if (chars[i] == '\n' && v && !v->wantsAllKeys()) nav.press();
      else nav.key(chars[i]);
    }
    if (backspace) { s_holdErase.pressed(nav.top()); nav.backspace(); }
    if (dx || dy || anyKey) dimmer.note();
  }
  if (keyboard.takeLongDel() && !dimmer.asleep()) { dimmer.note(); s_holdErase.pressed(nav.top(), true); HoldErase::erase(true); }
  if (s_holdErase.tick(!dimmer.asleep() && keyboard.backHeld())) dimmer.note();
  if (action == m9kb::MENU) {
    action = m9kb::NONE;
    if (!dimmer.asleep() && nav.top() && !nav.top()->isLock()) { dimmer.note(); if (!nav.top()->menuKey()) app::openUnread(); }
  }
  if (!dimmer.asleep() && (goHome || action) && !(nav.top() && nav.top()->isLock())) {
    dimmer.note();
    nav.popToHome();
    switch (action) {
      case m9kb::CHATS:    app::openChats(); break;
      case m9kb::CONTACTS: app::openContacts(); break;
      case m9kb::MAP:      app::openMap(); break;
      case m9kb::QUICK:    app::openQuickSettings(); break;
      case m9kb::ADVERT:   nav.toast(g_node && g_node->advertZeroHop() ? "advert sent to nodes nearby" : "advert failed"); break;
    }
  }
}
#else
static void readKeys() {}
#endif

// Let a screen run for a while (animations, a carousel settling) before the shot.
static void run(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 16) { sim::advance(16); readKeys(); nav.tick(); if (nav.top()) nav.top()->tick(); }
}

#if INW_M9
static void press(uint8_t code, int times = 1) { while (times--) { sim::m9keys.push(code); run(100); } }
static void type(const char* s) { for (; *s; s++) press((uint8_t)*s); }
#else
static void type(const char* s) { for (; *s; s++) nav.top()->key(*s); }
#endif
// What opens the highlighted row: the wheel's or ball's press, the M9's Enter.
static void enter() {
#if INW_M9
  press(M9_ENTER);
#else
  nav.top()->press();
#endif
}
// One frame of frameMs, as a board that draws a frame every frameMs would see it.
static void frameOf(uint32_t frameMs) { sim::advance(frameMs); nav.tick(); if (nav.top()) nav.top()->tick(); }

static void clearTo(View* base) {
  while (nav.top() && nav.top() != base) nav.pop();
}

// ---- a finger, for touchscreen boards -------------------------------------------------------
static Gestures s_finger;
static void feedTouch(bool down, int x, int y) {
  TouchEvent e;
  while (s_finger.feed(down, x, y, millis(), e)) navTouch(e);
}
static void tap(int x, int y) { feedTouch(true, x, y); run(60); feedTouch(false, x, y); run(500); }
static void doubleTap(int x, int y) {
  feedTouch(true, x, y); run(40); feedTouch(false, x, y); run(120);
  feedTouch(true, x, y); run(40); feedTouch(false, x, y); run(500);
}
static void swipe(int x0, int y0, int x1, int y1, int steps = 8) {
  feedTouch(true, x0, y0);
  for (int k = 1; k <= steps; k++) { sim::advance(16); feedTouch(true, x0 + (x1 - x0) * k / steps, y0 + (y1 - y0) * k / steps); }
  feedTouch(false, x1, y1);
  run(500);
}
static void drag(int x0, int y0, int x1, int y1) {   // slow: a scroll, not a flick
  feedTouch(true, x0, y0);
  for (int k = 1; k <= 20; k++) { sim::advance(40); feedTouch(true, x0 + (x1 - x0) * k / 20, y0 + (y1 - y0) * k / 20); }
  feedTouch(false, x1, y1);
  run(500);
}

#if INW_M9
// The M9 used by its keys alone, in the first theme: every step is a picture to check, and
// where each key should have led is checked too. Returns how many of those went wrong.
static int keysTour(View* base) {
  int bad = 0;
  auto check = [&](bool ok, const char* what) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) bad++; };
  auto home = [&] { if (nav.top() != base) press(M9_HOME); run(300); };
  ui_settings.themeId = 0;
  app::applyTheme();
  populateHistory();
  clearTo(base);
  run(300);
  check(keyboard.ok() && keyboard.address() == 0x6D, "the keyboard driver found the v1.1 controller");
  // Locking, waking, unlocking.
  press(M9_HOME); run(300);
  check(dimmer.asleep() && nav.top()->isLock(), "Home on the home screen: locked, screen off");
  type("x"); press(M9_CHATS);
  check(dimmer.asleep() && nav.top()->isLock(), "other keys do nothing while it is dark");
  press(M9_ENTER); run(600);
  check(!dimmer.asleep() && nav.top()->isLock(), "Enter wakes it, onto the lock screen");
  shot("keys_00_woken_locked");
  press(M9_CHATS);
  check(nav.top()->isLock(), "the picture keys don't get past the lock screen");
  type("x"); run(300);                  shot("keys_01_lock_other_key");
  press(M9_ENTER); run(500);
  check(nav.top() == base, "Enter unlocks");
  shot("keys_02_home");
  // The home screen's highlight, and a chat from it.
  press(M9_DOWN);                       shot("keys_03_home_highlight");
  press(M9_DOWN, 3); press(M9_RIGHT);   shot("keys_04_home_dock");
  press(M9_UP); press(M9_UP, 2);
  press(M9_ENTER); run(300);            shot("keys_05_chat");
  check(nav.top() != base, "Enter opens the highlighted chat");
  press(M9_ENTER); run(300);            shot("keys_06_chat_enter_empty");
  press(M9_BACK); run(200);
  press(M9_UP); run(200);               shot("keys_07_chat_message_picked");
  press(M9_ENTER); run(300);            shot("keys_08_chat_message_actions");
  press(M9_BACK); run(200); press(M9_DOWN, 2);
  type("On my way, $5 for coffee"); run(200); shot("keys_09_chat_typed");
  press(M9_DEL, 6); run(200);           shot("keys_10_chat_deleted");
  press(M9_ENTER); run(300);            shot("keys_11_chat_enter");
  // Del held: words while it is down, one word where the line says nothing, and never out of the chat.
  View* chat = nav.top();
  auto typedNow = [&] { int n = 0; const char* t = nav.top()->typed(n); return String(t ? t : "?"); };
  type("one two three four"); run(700);
  press(M9_DEL); run(600);
  check(typedNow() == "one two three fou", "a tap on Del takes one letter");
  press(0x89); run(600);
  check(typedNow() == "one two three ", "Del held, line silent: one word");
  sim::m9keys.down = true; press(M9_DEL); press(0x89); run(2500); sim::m9keys.down = false; run(100);
  check(typedNow() == "" && nav.top() == chat, "Del held: all of it, and the chat stays open");
  // Emoji into a message already begun: Ctrl, and down from the text.
  type("hi "); press(M9_CTRL); run(300);   shot("keys_11a_ctrl_emoji");
  press(M9_RIGHT); press(M9_ENTER); run(300); shot("keys_11b_emoji_in_draft");
  run(700); press(M9_DOWN); run(300);      shot("keys_11c_down_emoji");
  press(M9_BACK); run(300);
  run(700); press(M9_UP); press(M9_CTRL); run(300); shot("keys_11d_ctrl_actions");
  press(M9_BACK); run(300); press(M9_BACK); press(M9_DEL, 4); run(200);
  home();
  check(nav.top() == base, "Home goes to the home screen");
  // The keys with pictures on them.
  press(M9_CHATS); run(300);            shot("keys_12_chats");
  press(M9_CONTACTS); run(300);         shot("keys_13_contacts");
  press(M9_DOWN); press(M9_ENTER); run(300); shot("keys_14_contact");
  press(M9_MAP); run(300);              shot("keys_15_map");
  press(M9_DOWN); run(300);             shot("keys_16_map_down");
  press(M9_QUICK); run(300);            shot("keys_17_quick");
  const uint8_t was = app::brightnessNow();
  press(M9_ENTER); press(M9_RIGHT); run(200); shot("keys_18_quick_brightness");
  check(app::brightnessNow() != was, "quick settings: the arrows change the brightness");
  press(M9_ADVERT); run(300);
  check(nav.top() == base, "the pin sends its advert from the home screen");
  shot("keys_19_advert");
  run(4000);
  // Every tile in Settings, and what is under it.
  static const char* TILE[] = {"profile", "radio", "channels", "contacts", "bluetooth", "wifi", "gps", "clock", "display",
                               "theme", "sound", "notifications", "messages", "telemetry", "backups", "battery", "system", "about"};
  type("s"); run(300);                  shot("set_00");
  View* grid = nav.top();
  check(grid != base, "s opens Settings");
  for (int i = 0; i < 18; i++) {
    if (i) { if (i % 2) press(M9_RIGHT); else { press(M9_LEFT); press(M9_DOWN); } }
    press(M9_ENTER); run(400);
    char n[48];
    snprintf(n, sizeof(n), "set_%02d_%s", i + 1, TILE[i]); shot(n);
    check(nav.top() != grid, n);
    // The rest of a long page, a screenful at a time.
    if (nav.top() != grid) { press(M9_DOWN, 9); run(200); snprintf(n, sizeof(n), "set_%02d_%s_2", i + 1, TILE[i]); shot(n); }
    while (nav.top() != grid && nav.top() != base) press(M9_BACK);
  }
  home();
  // Tools, and what is under it.
  type("t"); run(300);                  shot("tools_0");
  press(M9_DOWN, 9); run(200);          shot("tools_1");
  home();
  for (int i = 0; i < 3; i++) {
    DiscoverHit& h = g_node->discovered[i];
    memcpy(h.pub, g_node->contacts[i].id.pub_key, 32);
    h.type = ADV_TYPE_REPEATER; h.theirSnr4 = 40 - 30 * i; h.ourSnr4 = 32 - 36 * i; h.rssi = -70 - 12 * i; h.at = millis();
  }
  g_node->discoveredCount = 3;
  type("td"); press(M9_ENTER); run(13000); shot("tools_2_discover");
  home();
  openHardwareCheck(); run(300);        shot("check_0");
  type("h"); run(200);                  shot("check_1_key");
  home();
  // Pop-ups over the home screen.
  nav.banner("Ridge Runner", COUNT_ME_IN, 6000); run(400);   shot("overlay_banner");
  nav.toast("not a contact yet - it will be once it adverts", 6000); run(400); shot("overlay_toast_long");
  run(7000);
  // First-start setup, keeping what's there.
  startSetup(); run(300);               shot("setup_1_region");
  press(M9_ENTER); run(300);            shot("setup_2_zone");
  press(M9_ENTER); run(300);            shot("setup_3_units");
  clearTo(base);
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad ? 1 : 0;
}
#endif

namespace app { extern bool g_simFlow; extern uint32_t g_simNow; }
void addContactByKeyFlow(); void addPrivateChannelFlow();
extern bool g_simChannels;     // hw_node.cpp
#if SIM_PAGER
#include "draws.h"
#else
static int drawsMain(int, char**) { return 2; }
#endif
int gamesDemo(void (*shot)(const char*));    // games_demo.cpp
int gameSaves(void (*shot)(const char*));
int gameRules();
int mapTest(void (*save)(Canvas&, const char*));     // map_test.cpp
int shyTest(void (*shot)(const char*));      // shy_test.cpp
int shyPics(void (*shot)(const char*), int theme);
int chanTest(void (*shot)(const char*));     // chan_test.cpp
int matchTest(void (*shot)(const char*));    // match_test.cpp
int listsTest(void (*shot)(const char*));    // lists_test.cpp
int main(int argc, char** argv) {
  // None of them may be left running on the machine it is tried on. ("serve" is for a person to use.)
  if (argc > 2 && strcmp(argv[2], "serve") && !hwtest::wants(argv[2]))
    std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(3)); printf("FAIL  hung\nFAILED\n"); fflush(stdout); _Exit(3); }).detach();
  if (argc > 2 && hwtest::wants(argv[2])) return hwtest::run(argc, argv);
  if (argc > 1) s_out = argv[1];
  mkdir(s_out);
  if (argc > 2 && !strcmp(argv[2], "walk")) return walkMain(argc, argv);   // every screen, checked: sim/walk.py
  ui_settings.miles = true;
  ui_settings.tzZone = 3;            // Pacific, with DST (regional.cpp)
  ui_settings.setupDone = 1;
  history.begin();
  populate();
  nav.begin(&display, &theme);
  static const char* THEME_NAMES[] = {"squatch", "blocks", "hero", "aurora", "halloween", "squatchmas"};
  // "squatch_sim OUT virus [THEME]": Squatch and the SD card's virus (sdguard.h), a
  // frame every 40 ms (virus_000 ...).
  // "squatch_sim OUT slide": the highlight of a menu on its way. Every picture made of only the
  // rows that changed must be, to the pixel, the one drawn whole at that moment.
  if (argc > 2 && !strcmp(argv[2], "slide")) {
    app::g_simNow = app::now();           // "34m" becoming "35m" by itself is not what is looked at here
    app::g_simFlow = true;
    populateHistory(); nav.push(makeHomeView());
    const size_t SZ = (size_t)L::W * L::H * 2;
    std::vector<uint8_t> part(SZ);
    int bad = 0, seen = 0, shots = 0; long rowsSent = 0;
    auto settle = [&](const char* what, bool film) {
      int frames = 0, wrong = 0;
      for (int i = 0; i < 80; i++) {
        sim::advance(18);
        int y[4];
        if (nav.top()->dirty) { nav.compose(); nav.top()->dirty = false; frames++; continue; }
        const int k = nav.slideCanvas(y);
        if (!k) { if (i > 3) break; continue; }
        frames++; seen++;
        for (int j = 0; j < k; j++) rowsSent += y[j * 2 + 1] - y[j * 2];
        if (film) { char n[32]; snprintf(n, sizeof(n), "slide_%03d", shots++); savePPM(nav.canvas(), n); }
        memcpy(part.data(), nav.canvas().getBuffer(), SZ);
        nav.compose();
        const size_t bar = (size_t)L::W * L::STATUS_H * 2;       // its icons and clock go on by themselves
        if (memcmp(part.data() + bar, (uint8_t*)nav.canvas().getBuffer() + bar, SZ - bar)) {
          wrong++;
          if (wrong == 1) { savePPM(nav.canvas(), "want"); memcpy(nav.canvas().getBuffer(), part.data(), SZ); savePPM(nav.canvas(), "got"); }
        }
        memcpy(nav.canvas().getBuffer(), part.data(), SZ);
      }
      int y[4];
      const bool rest = !nav.top()->dirty && !nav.slideCanvas(y);
      if (wrong || !rest) { printf("FAIL  %s: %d of %d pictures differ%s\n", what, wrong, frames, rest ? "" : ", never at rest"); bad++; }
    };
    for (int t = 0; t < 6; t++) {
      ui_settings.themeId = t; app::applyTheme();
      app::openSettings(); nav.cancelTransition(); nav.top()->dirty = true; settle("settings opened", false);
      const int steps[] = {1, 1, 1, -1, 2, 3, -2, 1, 1, 1, 1, 1, -4, 5, -9, 1};
      for (int d : steps) { nav.top()->rotate(d); settle("settings", t == 3 && shots < 24); }
      nav.top()->rotate(-50); settle("top", false);
      const int home = nav.depth();
      for (int page = 0; page < 20; page++) {                     // every page of it
        nav.press(); nav.cancelTransition();
        if (nav.depth() > home) {
          nav.top()->dirty = true; settle("page opened", false);
          char w[24]; snprintf(w, sizeof(w), "page %d", page);
          for (int i = 0; i < 14; i++) { nav.top()->rotate(1); settle(w, false); }
          for (int i = 0; i < 5; i++) { nav.top()->rotate(-3); settle(w, false); }
          nav.top()->rotate(2); sim::advance(18); { int y[4]; nav.slideCanvas(y); } nav.top()->rotate(-1); settle("turned back halfway", false);
          while (nav.depth() > home) nav.pop();
          nav.cancelTransition(); nav.top()->dirty = true; settle("back", false);
        }
        nav.top()->rotate(1); settle("next page", false);
      }
      while (nav.depth() > 1) nav.pop();
      nav.cancelTransition();
    }
    for (int t = 0; t < 6; t++) {                                 // the two long lists
      ui_settings.themeId = t; app::applyTheme();
      for (int which = 0; which < 2; which++) {
        if (which) app::openContacts(); else app::openChats();
        const char* w = which ? "contacts" : "messages";
        const int before = seen;
        nav.cancelTransition(); nav.top()->dirty = true; settle(w, false);
        const int steps[] = {1, 1, 1, -1, 1, 1, -2, 1, 1, 1, 1, -3, 2, -1, -1, 1, 3, -1, -8, 1, -3, 1, 1, 1, 1, 1, 1, -6, 40, -1, -2, 1};
        for (int d : steps) { nav.top()->rotate(d); settle(w, t == 3 && shots < 24); }
        nav.top()->rotate(-1); sim::advance(18); { int y[4]; nav.slideCanvas(y); } nav.top()->rotate(1); settle("turned back halfway", false);
        for (const char* k = "sq"; *k; k++) { nav.top()->key(*k); settle("searched", false); nav.top()->rotate(1); settle("searched", false); nav.top()->rotate(-1); settle("searched", false); }
        if (!t) printf("%s: %d pictures\n", w, seen - before);
        while (nav.depth() > 1) nav.pop();
        nav.cancelTransition();
      }
    }
    {                                                             // switches and stepped values, of a menu of its own
      static bool on[3]; static int v = 98;
      auto* m = new MenuView("test");
      for (int i = 0; i < 3; i++) m->toggle("a switch", [i] { return on[i]; }, [i] { on[i] = !on[i]; });
      m->adjust("a number", [] { return String(v) + " %"; }, [](int d) { v += d; });
      for (int i = 0; i < 12; i++) m->toggle("more", [] { return on[0]; }, [] { on[0] = !on[0]; });
      nav.push(m); nav.cancelTransition(); m->dirty = true; settle("test menu", false);
      for (int i = 0; i < 3; i++) { m->press(); settle("switch", true); m->press(); sim::advance(20); m->rotate(1); settle("switch, and on at once", false); }
      m->press(); settle("number taken", false);
      for (int i = 0; i < 6; i++) { m->rotate(i < 4 ? -1 : 1); settle("number stepped", true); }
      m->press(); settle("number let go", false);
      m->press(); m->rotate(-1); m->press(); m->rotate(1); settle("stepped, let go, on", false);
      m->rotate(-3); m->press(); m->rotate(12); settle("switch, then off the page", false);
    }
    printf("%d pictures of part of the screen, %ld rows each on average, of %d\n%s\n", seen, seen ? rowsSent / seen : 0, L::H, bad ? "FAILED" : "ALL PASS");
    return bad;
  }
  if (argc > 2 && !strcmp(argv[2], "draws")) return drawsMain(argc, argv);
#if SIM_PAGER
  if (argc > 2 && !strcmp(argv[2], "parts")) return partsMain();   // the games, picture by picture
  if (argc > 2 && !strcmp(argv[2], "input")) return inputMain();   // the light, the wheel's press, backspace held
#endif
  // "squatch_sim OUT paste": copy and paste, and adding a contact and a private channel by key.
  if (argc > 2 && !strcmp(argv[2], "paste")) {
    populateHistory(); nav.push(makeHomeView()); app::openChats(); app::applyTheme();
    int bad = 0;
    auto pic = [&](const char* w) { nav.tick(); nav.compose(); savePPM(nav.canvas(), w); };
    auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); bad += !c; };
    auto type = [&](const char* s) { for (; *s; s++) nav.top()->key(*s); };
    auto box = [&](int* at = nullptr) { int b = 0; const char* s = nav.top()->typed(b); if (at) *at = b; return String(s ? s : ""); };
    g_simChannels = true;
    std::vector<std::pair<String, String>> got;
    auto* p = new PromptView("Box", "hint", "", 20, [&](const String& v) { got.push_back({"box", v}); });
    clip::text() = ""; nav.push(p);
    ok(!nav.top()->holds(), "nothing copied: a held wheel is only a press");
    type("helo wrld"); nav.top()->moveCursor(-1, false); nav.top()->moveCursor(-1, false); nav.top()->moveCursor(-1, false);
    type("o"); ok(box() == "helo world", "a letter goes in where the cursor is"); pic("box_cursor");
    nav.top()->key(' '); nav.top()->moveCursor(-4, true);
    ok(box() == "helo world", "the space that began the hold is taken back");
    int at; box(&at); ok(at == 3, "and the cursor moved from there"); type("l");
    ok(box() == "hello world", "typed there");
    nav.top()->moveCursor(-50, false); ok(nav.top()->backspace() && box() == "hello world", "backspace at the start takes nothing and the box stays");
    nav.top()->moveCursor(50, false); clip::copy("  a\nb  ", "message");
    ok(nav.top()->holds(), "something copied: a held wheel pastes"); nav.top()->hold(); ok(box() == "hello worlda b", "pasted as one line"); pic("box_pasted");
    clip::text() = "much too long for this box"; nav.top()->hold(); ok(box() == "hello worlda b", "too long: nothing is lost or cut");
    nav.press(); ok(got.size() == 1 && got[0].second == "hello worlda b", "saved");
    // a contact by its key
    const char* KEY = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    uint8_t pub[32]; clip::hexBytes(KEY, pub, 32);
    const int d0 = nav.depth();
    addContactByKeyFlow(); type("0011"); pic("key_short"); nav.press(); ok(nav.depth() == d0 + 1 && box() == "0011", "half a key: the box stays with what was typed");
    while (box().length()) nav.top()->backspace();
    clip::text() = KEY; nav.top()->hold(); pic("key_good"); nav.press();
    ok(nav.depth() == d0 + 1 && !box().length(), "a key: asks for the name"); nav.press(); ok(nav.depth() == d0 + 1, "no name: the box stays"); pic("key_noname");
    type("Pine Ridge"); nav.press(); ContactInfo* ci = g_node->contact(pub); ok(ci && !strcmp(ci->name, "Pine Ridge"), "the contact is there"); pic("contact_added");
    while (nav.depth() > d0) nav.pop();
    addContactByKeyFlow(); type("meshcore://contact/add?name=Bob%20J&public_key=1111111111111111111111111111111111111111111111111111111111111111&type=2"); nav.press();
    ok(box() == "Bob J", "a contact link brings its name"); nav.press(); memset(pub, 0x11, 32); ci = g_node->contact(pub); ok(ci && ci->type == 2, "and what it is");
    while (nav.depth() > d0) nav.pop();
    // a private channel, by hex and by base64
    auto channel = [&](const char* name, const char* key, const uint8_t* want, const char* say) {
      addPrivateChannelFlow(); type(name); nav.press(); type(key); pic(name); nav.press();
      ok(g_node->findChannelBySecret(want) >= 0, say); while (nav.depth() > d0) nav.pop();
    };
    uint8_t a[16], b[16]; clip::hexBytes("0123456789abcdef0123456789abcdef", a, 16); memset(b, 0xFF, 16);
    channel("byhex", "0123456789ABCDEF0123456789abcdef", a, "a private channel by hex");
    channel("bybase", "/////////////////////w==", b, "a private channel by base64");
    addPrivateChannelFlow(); type("wrong"); nav.press(); type("12345"); nav.press(); ok(box() == "12345", "not a key: the box stays"); pic("chan_bad");
    while (nav.depth() > d0) nav.pop();
    // in a chat
    app::openThreadForChannel(1); clip::text() = "pasted here"; ok(nav.top()->holds(), "in a chat a held wheel pastes"); nav.top()->hold();
    ok(box() == "pasted here", "into what is being written"); pic("chat_pasted");
    nav.top()->rotate(-1); ok(!nav.top()->holds(), "on a message it is a press, as before"); nav.press(); pic("message_menu");
    while (nav.depth() > 1) nav.pop();
    openTerminalFor(g_node->contacts[0].id.pub_key); clip::text() = "set name Ridge"; nav.top()->hold();
    ok(box() == "set name Ridge", "and in the console"); pic("console_pasted");
    printf(bad ? "FAILED\n" : "ALL PASS\n");
    return bad;
  }
  // "squatch_sim OUT hold": the wheel held on a chat in Messages, and each of its options.
  if (argc > 2 && !strcmp(argv[2], "hold")) {
    populateHistory(); nav.push(makeHomeView()); app::openChats(); app::applyTheme();
    int bad = 0; char n[32];
    auto pic = [&](const char* w) { nav.tick(); nav.compose(); savePPM(nav.canvas(), w); };
    auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); bad += !c; };
    pic("list"); nav.top()->rotate(3); pic("list3");
    ok(nav.top()->holds(), "a chat has options");
    const int d = nav.depth(); nav.top()->hold(); pic("menu");
    ok(nav.depth() == d + 1, "held: its menu opens");
    nav.top()->rotate(2); nav.press(); pic("pinned_on"); nav.pop(); nav.top()->resume(); pic("list_pinned");
    nav.top()->rotate(-20); 
    for (int i = 0; i < 12 && nav.top()->holds(); i++) nav.top()->rotate(1);
    ok(!nav.top()->holds(), "the new-message row has none");
    return bad;
  }
  // "squatch_sim OUT flow [THEME]": the colours behind the screens (flow.h), filmed.
  if (argc > 2 && !strcmp(argv[2], "flow")) {
    app::g_simFlow = true;
    static lgfx::LGFX_Sprite out;
    out.setColorDepth(16); out.createSprite(L::W, L::H);
    int f = 0;
    char n[40];
    auto pic = [&](const char* name) {
      nav.compose();
      memcpy(out.getBuffer(), nav.canvas().getBuffer(), (size_t)L::W * L::H * 2);
      if (nav.top()->flows()) flow::frame(), flow::bake((uint16_t*)out.getBuffer(), L::W, L::H);
      snprintf(n, sizeof(n), "%s_%03d", name, f++);
      savePPM(*(Canvas*)&out, n);
    };
    auto roll = [&](const char* name, int frames) { for (int i = 0; i < frames; i++) { sim::advance(80); flow::touched(); nav.tick(); pic(name); } };
    populateHistory();
    nav.push(makeHomeView());
    for (int t = 0; t < 6; t++) {
      ui_settings.themeId = t; app::applyTheme(); f = 0;
      char nm[16]; snprintf(nm, sizeof(nm), "t%d", t);
      nav.top()->resume(); nav.cancelTransition(); roll(nm, 14);
      app::openChats(); nav.cancelTransition(); roll(nm, 14);
      app::openThreadForChannel(1); nav.cancelTransition(); roll(nm, 14);
      app::openSettings(); nav.cancelTransition(); roll(nm, 14);
      while (nav.depth() > 1) nav.pop();
      nav.cancelTransition();
    }
    ui_settings.themeId = 3; app::applyTheme(); f = 0;
    app::openThreadForChannel(1); nav.cancelTransition();
    roll("react", 12); flow::ripple(L::W / 4, L::H - 70); roll("react", 26);
    flow::wave(); roll("react", 26); flow::heard(); roll("react", 26);
    const clock_t c0 = clock();
    for (int i = 0; i < 100; i++) flow::bake((uint16_t*)out.getBuffer(), L::W, L::H);
    printf("100 whole pictures here: %d ms\n", (int)((clock() - c0) * 1000 / CLOCKS_PER_SEC));
    // What must never change: every pixel that isn't the plain background or the highlight.
    nav.compose();
    const uint16_t* a = (const uint16_t*)nav.canvas().getBuffer(); uint16_t* b = (uint16_t*)out.getBuffer();
    memcpy(b, a, (size_t)L::W * L::H * 2); flow::bake(b, L::W, L::H);
    auto sw = [](uint16_t v) { return (uint16_t)(v << 8 | v >> 8); };
    int touched = 0, wrong = 0;
    for (int i = 0; i < L::W * L::H; i++) if (a[i] != b[i]) { touched++; if (a[i] != sw(theme.bg) && a[i] != sw(theme.focus)) wrong++; if (i < L::W * L::STATUS_H) wrong++; }
    printf("%s  only the background flows: %d pixels, %d others\n", wrong || !touched ? "FAIL" : "pass", touched, wrong);
    return wrong || !touched;
  }
  if (argc > 2 && !strcmp(argv[2], "saves")) return gameSaves(shot);
  if (argc > 2 && !strcmp(argv[2], "chan")) { populateHistory(); return chanTest(shot); }
  if (argc > 2 && !strcmp(argv[2], "match")) { populateHistory(); return matchTest(shot); }
  if (argc > 2 && !strcmp(argv[2], "lists")) { populateHistory(); return listsTest(shot); }
  if (argc > 2 && !strcmp(argv[2], "rules")) return gameRules();
  if (argc > 2 && !strcmp(argv[2], "asked")) { populateHistory(); return askedTest(shot); }
  if (argc > 2 && !strcmp(argv[2], "names")) return namesTest(shot);
  if (argc > 2 && !strcmp(argv[2], "leaks")) return leaksTest();
  if (argc > 2 && !strcmp(argv[2], "crash")) return crashTest();
  if (argc > 2 && !strcmp(argv[2], "map")) { populateHistory(); return mapTest(savePPM); }
  if (argc > 2 && !strcmp(argv[2], "faults")) return faultsTest();
  if (argc > 2 && !strcmp(argv[2], "shy")) return shyTest(shot);
  if (argc > 2 && !strcmp(argv[2], "sound")) return soundTest(s_out, shot);      // what the games sound like, as .wav files and by numbers
  if (argc > 2 && !strcmp(argv[2], "shypics")) return shyPics(shot, argc > 3 ? atoi(argv[3]) : 0);
  if (argc > 2 && !strcmp(argv[2], "play")) {
    if (argc > 3) ui_settings.themeId = atoi(argv[3]);
    app::applyTheme();
    return gamesDemo(shot);
  }
  if (argc > 2 && !strcmp(argv[2], "virus")) {
    ui_settings.themeId = argc > 3 ? atoi(argv[3]) : 0;
    app::applyTheme();
    sdguard::Found f;
    f.removed = 2;
    strlcpy(f.names, "autorun.inf, xlfqf.pif", sizeof(f.names));
    char n[32];
    for (uint32_t ms = 0, i = 0; ms < sdguard::FIGHT_MS; ms += 40, i++) {
      sdguard::drawFight(nav.canvas(), ms, f);
      snprintf(n, sizeof(n), "virus_%03u", (unsigned)i);
      savePPM(nav.canvas(), n);
    }
    return 0;
  }
  // "squatch_sim OUT homes NAME": each theme's home screen, the node named NAME
  // (home_squatch, home_blocks, home_hero, home_aurora) - the README's pictures.
  if (argc > 2 && !strcmp(argv[2], "homes")) {
    if (argc > 3) strlcpy(g_node->prefs().node_name, argv[3], sizeof(g_node->prefs().node_name));
    View* home = makeHomeView();
    nav.push(home);
    for (int t = 0; t < THEME_COUNT && t < 6; t++) {
      ui_settings.themeId = t;
      app::applyTheme();
      populateHistory();
      home->resume();
      run(900);
      char n[32];
      snprintf(n, sizeof(n), "home_%s", THEME_NAMES[t]);
      shot(n);
    }
    return 0;
  }
  // "squatch_sim OUT anim THEME NAME": the lock face as the site's animation - woken
  // after a good while, so he says hello - 110 frames, one every 50 ms (anim_NNN).
  if (argc > 2 && !strcmp(argv[2], "anim")) {
    ui_settings.themeId = argc > 3 ? atoi(argv[3]) : 0;
    randomSeed(1000 + ui_settings.themeId * 7919);    // a different hello for each theme
    app::applyTheme();
    populateHistory();
    {
      ConvKey keys[64];
      const uint16_t n = history.conversations(keys, 64);
      for (uint16_t i = 0; i < n; i++) history.markRead(keys[i]);
    }
    if (argc > 4) strlcpy(g_node->prefs().node_name, argv[4], sizeof(g_node->prefs().node_name));
    nav.push(makeHomeView());
    sim::advance(20UL * 60UL * 1000UL);
    nav.push(makeLockView());
    for (int k = 0; k < 110; k++) {
      run(50);
      char n[32];
      snprintf(n, sizeof(n), "anim_%03d", k);
      shot(n);
    }
    return 0;
  }
  // "squatch_sim OUT lockphoto THEME NAME": the lock face for a photo - everything read,
  // the node named NAME, and six wakes of him saying hello (lockphoto_0..5).
  if (argc > 2 && !strcmp(argv[2], "lockphoto")) {
    ui_settings.themeId = argc > 3 ? atoi(argv[3]) : 3;
    app::applyTheme();
    populateHistory();
    {
      ConvKey keys[64];
      const uint16_t n = history.conversations(keys, 64);
      for (uint16_t i = 0; i < n; i++) history.markRead(keys[i]);
    }
    if (argc > 4) strlcpy(g_node->prefs().node_name, argv[4], sizeof(g_node->prefs().node_name));
    nav.push(makeHomeView());
    for (int k = 0; k < 6; k++) {
      sim::advance(20UL * 60UL * 1000UL);            // dark a good while: hello, with a wave
      nav.push(makeLockView());
      run(1200 + k * 200);
      char n[32];
      snprintf(n, sizeof(n), "lockphoto_%d", k);
      shot(n);
      nav.pop();
    }
    return 0;
  }
#if BOARD_HAS_TOUCH
  // "squatch_sim OUT serve PORT": the T-Deck live, in a browser. The screens run in
  // real time; the page shows each frame as a PNG and sends back touches, keys and
  // the trackball. Listens on 127.0.0.1 only (reach it through `tailscale serve`).
  if (argc > 2 && !strcmp(argv[2], "serve")) {
    const int port = argc > 3 ? atoi(argv[3]) : 8124;
    if (!net_listen(port)) { printf("can't listen on 127.0.0.1:%d\n", port); return 1; }
    printf("live on 127.0.0.1:%d\n", port);
    ui_settings.themeId = 3;                           // Aurora, as posted
    app::applyTheme();
    populateHistory();
    View* base = makeHomeView();
    nav.push(base);
    nav.push(makeLockView());                          // starts locked: swipe up
    static const char PAGE[] = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<title>T-Deck simulator</title><style>
body{margin:0;background:#0b0f1a;color:#cfd8ff;font:15px system-ui,sans-serif;display:flex;flex-direction:column;align-items:center}
h1{font-size:15px;font-weight:600;margin:10px 0 0;color:#8f9bd6}
#s{width:min(96vw,960px);image-rendering:pixelated;touch-action:none;display:block;margin-top:8px;border-radius:10px;box-shadow:0 0 0 2px #2a3150;background:#040716}
.row{display:flex;gap:8px;margin:6px;flex-wrap:wrap;justify-content:center}
button{background:#1b2340;color:#dfe6ff;border:1px solid #33406b;border-radius:10px;padding:11px 15px;font-size:17px;min-width:50px;touch-action:manipulation}
button:active{background:#2c3a6b}
input{font-size:17px;padding:10px;border-radius:10px;border:1px solid #33406b;background:#111830;color:#fff;width:58vw;max-width:520px}
p{color:#7f89b8;font-size:13px;margin:4px 12px;text-align:center;max-width:640px}
</style></head><body>
<h1>Squatch Mesh T-Deck simulator</h1>
<canvas id=s width=320 height=240></canvas>
<div class=row><button data-r=-1>&#9650;</button><button data-r=1>&#9660;</button><button data-p=1>&#9679; click</button><button data-k=8>&#9003; back</button></div>
<div class=row><input id=tx placeholder="type, then Enter" autocomplete=off autocapitalize=off><button id=go>&#9166;</button></div>
<div class=row><button data-u="/lock">lock</button><button data-u="/home">home</button><button data-u="/msg">new message</button><button data-u="/plug">charger</button><button data-u="/theme">theme</button></div>
<p>The screen is the touchscreen: tap, drag, swipe up to unlock. Poke the sasquatch. On a computer, arrow keys are the trackball and typing goes to the keyboard.</p>
<script>
const c=document.getElementById('s'),g=c.getContext('2d');
async function frame(){try{const r=await fetch('/f?'+Date.now());if(r.ok){const im=await createImageBitmap(await r.blob());g.drawImage(im,0,0);}}catch(e){}setTimeout(frame,30);}
frame();
// One request at a time, in order; a run of drags collapses to the latest.
const q=[];let sending=false;
function send(u,move){if(move&&q.length&&q[q.length-1].m)q[q.length-1]={u,m:true};else q.push({u,m:!!move});pump();}
async function pump(){if(sending)return;sending=true;while(q.length){const x=q.shift();try{await fetch(x.u);}catch(e){}}sending=false;}
function pos(e){const r=c.getBoundingClientRect();return[Math.max(0,Math.min(319,Math.round((e.clientX-r.left)*320/r.width))),Math.max(0,Math.min(239,Math.round((e.clientY-r.top)*240/r.height)))];}
let down=false;
c.addEventListener('pointerdown',e=>{down=true;c.setPointerCapture(e.pointerId);const[x,y]=pos(e);send(`/t?d=1&x=${x}&y=${y}`);e.preventDefault();});
c.addEventListener('pointermove',e=>{if(!down)return;const[x,y]=pos(e);send(`/t?d=1&x=${x}&y=${y}`,true);e.preventDefault();});
function up(e){if(!down)return;down=false;const[x,y]=pos(e);send(`/t?d=0&x=${x}&y=${y}`);}
c.addEventListener('pointerup',up);c.addEventListener('pointercancel',up);
document.querySelectorAll('button[data-r]').forEach(b=>b.onclick=()=>send('/b?r='+b.dataset.r));
document.querySelectorAll('button[data-p]').forEach(b=>b.onclick=()=>send('/b?p=1'));
document.querySelectorAll('button[data-k]').forEach(b=>b.onclick=()=>send('/k?c='+b.dataset.k));
document.querySelectorAll('button[data-u]').forEach(b=>b.onclick=()=>send(b.dataset.u));
const tx=document.getElementById('tx');
function typeOut(){for(const ch of tx.value)send('/k?c='+ch.charCodeAt(0));send('/k?c=13');tx.value='';}
document.getElementById('go').onclick=typeOut;
tx.addEventListener('keydown',e=>{if(e.key==='Enter'){typeOut();e.preventDefault();}});
document.addEventListener('keydown',e=>{if(e.target===tx)return;
 const m={ArrowUp:'/b?r=-1',ArrowLeft:'/b?r=-1',ArrowDown:'/b?r=1',ArrowRight:'/b?r=1',Enter:'/k?c=13',Backspace:'/k?c=8',Escape:'/k?c=8'};
 if(m[e.key]){send(m[e.key]);e.preventDefault();}else if(e.key.length===1&&!e.ctrlKey&&!e.metaKey){send('/k?c='+e.key.charCodeAt(0));e.preventDefault();}});
</script></body></html>)HTML";
    static const char* MSGS[][2] = {
        {"Ridge Runner", "Anyone up on Mt Spokane?"}, {"Trailhead", "Made it to the top!"},
        {"Pine Marten", "Browne Mtn repeater looks good"}, {"Basecamp", "Coffee's on"},
        {"Ridge Runner", "Heard you 3 hops out"}};
    int msgN = 0;
    auto arg = [](const char* req, const char* key) -> int {
      const char* p = strstr(req, key);
      return p ? atoi(p + strlen(key)) : 0;
    };
    uint32_t last = net_ms(), acc = 0;
    char req[2048];
    for (;;) {
      // Real time, in the same 16 ms steps the other runs use.
      const uint32_t now = net_ms();
      acc += now - last > 250 ? 250 : now - last;
      last = now;
      while (acc >= 16) { sim::advance(16); nav.tick(); if (nav.top()) nav.top()->tick(); acc -= 16; }
      const int fd = net_poll(8, req, sizeof(req));
      if (fd < 0) continue;
      const char* path = req + 4;                      // after "GET "
      if (!strncmp(req, "GET / ", 6)) { net_reply(fd, 200, "text/html; charset=utf-8", PAGE, (int)strlen(PAGE)); continue; }
      if (!strncmp(path, "/f", 2)) {                   // the screen, as the panel would show it
        View* v = nav.top();
        Canvas& g = nav.canvas();
        g.fillScreen(theme.bg);
        if (v && !v->isLock()) drawStatusBar(g, theme, !hasClock(v));
        if (v) v->draw(g);
        nav.drawOverlays(g);
        // RGB888 rows for LovyanGFX's own PNG encoder (lgfx_miniz.c); a BMP if it fails.
        const int w = g.width(), h = g.height();
        static uint8_t* rgb = nullptr;
        if (!rgb) rgb = (uint8_t*)malloc((size_t)w * h * 3);
        for (int y = 0; y < h; y++)
          for (int x = 0; x < w; x++) {
            const uint16_t px = g.readPixel(x, y);
            uint8_t* o = rgb + ((size_t)y * w + x) * 3;
            o[0] = ((px >> 11) & 31) * 255 / 31; o[1] = ((px >> 5) & 63) * 255 / 63; o[2] = (px & 31) * 255 / 31;
          }
        size_t len = 0;
        void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb, w, h, 3, &len, 3, 0);
        if (png) { net_reply(fd, 200, "image/png", png, (int)len); free(png); continue; }
        static uint8_t* bmp = nullptr;
        const int row = w * 3, size = 54 + row * h;
        if (!bmp) bmp = (uint8_t*)malloc(size);
        memset(bmp, 0, 54);
        bmp[0] = 'B'; bmp[1] = 'M'; memcpy(bmp + 2, &size, 4); bmp[10] = 54; bmp[14] = 40;
        memcpy(bmp + 18, &w, 4); const int nh = -h; memcpy(bmp + 22, &nh, 4); bmp[26] = 1; bmp[28] = 24;
        for (int y = 0; y < h; y++)
          for (int x = 0; x < w; x++) {
            const uint8_t* i = rgb + ((size_t)y * w + x) * 3; uint8_t* o = bmp + 54 + y * row + x * 3;
            o[0] = i[2]; o[1] = i[1]; o[2] = i[0];
          }
        net_reply(fd, 200, "image/bmp", bmp, size);
        continue;
      }
      if (!strncmp(path, "/t?", 3)) {                  // a finger: d=1 down or moving, d=0 lifted
        feedTouch(arg(path, "d=") != 0, arg(path, "x="), arg(path, "y="));
      } else if (!strncmp(path, "/k?", 3)) {           // a key: 8 backspace, 13 enter
        const int k = arg(path, "c=");
        View* v = nav.top();
        if (k == 8) nav.backspace();
        else if (k == 13 || k == 10) {
          if (v && !v->wantsAllKeys() && !v->isHome() && !v->isLock()) nav.press();
          else nav.key('\n');
        } else if (k >= 32 && k < 127) nav.key((char)k);
      } else if (!strncmp(path, "/b?", 3)) {           // the trackball: r=+-1 rolls, p=1 clicks
        if (strstr(path, "p=1")) nav.press();
        else nav.rotate(arg(path, "r=") < 0 ? -1 : 1);
      } else if (!strncmp(path, "/lock", 5)) {
        if (!(nav.top() && nav.top()->isLock())) { sim::advance(60000); nav.push(makeLockView()); }
      } else if (!strncmp(path, "/home", 5)) {
        clearTo(base);
      } else if (!strncmp(path, "/msg", 4)) {          // a new message from someone
        const auto& m = MSGS[msgN++ % 5];
        const int ci = 3 + msgN % 2;
        const ConvKey k = ConvKey::contact(g_node->contacts[ci].id.pub_key);
        history.add(k, 0, ST_RECV, m[0], m[1], app::now(), 1, 30);
        uint8_t pub[PUB_KEY_SIZE];                     // tapping it opens the conversation, as on the T-Deck
        memcpy(pub, g_node->contacts[ci].id.pub_key, sizeof(pub));
        nav.banner(g_node->contacts[ci].name, m[1], 4500, [pub] { app::openThreadForContact(pub); });
      } else if (!strncmp(path, "/plug", 5)) {
        battery.plugged = !battery.plugged;
      } else if (!strncmp(path, "/theme", 6)) {
        ui_settings.themeId = (ui_settings.themeId + 1) % (THEME_COUNT < 4 ? THEME_COUNT : 4);
        app::applyTheme();
      } else { net_reply(fd, 404, "text/plain", "", 0); continue; }
      net_reply(fd, 204, "text/plain", "", 0);
    }
  }
  // "squatch_sim OUT promo": pictures of the sasquatch for posting - Aurora, each
  // moment as a still (st_*), and one run recorded at 15 frames a second (gif_NNN).
  if (argc > 2 && !strcmp(argv[2], "promo")) {
    ui_settings.themeId = 3;                          // Aurora
    app::applyTheme();
    populateHistory();
    {                                                 // all read: his eyes go amber only for the new one
      ConvKey keys[64];
      const uint16_t n = history.conversations(keys, 64);
      for (uint16_t i = 0; i < n; i++) history.markRead(keys[i]);
    }
    nav.push(makeHomeView());
    int frame = 0;
    auto rec = [&](uint32_t ms) {                     // record ms of it, a frame every 66 ms
      for (uint32_t t = 0; t < ms; t += 66) { run(66); char n[32]; snprintf(n, sizeof(n), "gif_%03d", frame++); shot(n); }
    };
    auto finger = [&](int x, int y) {                 // a tap, recorded
      feedTouch(true, x, y); rec(66); feedTouch(false, x, y);
    };
    const uint32_t morning = sim::epoch;              // 9:41 am
    // The recorded run: he wakes and waves hello, walks a little, gets poked, then
    // poked three times and sees stars.
    sim::advance(20UL * 60UL * 1000UL);
    nav.push(makeLockView());
    rec(5200);
    rec(1500);
    finger(255, 125); rec(3000);
    rec(5600);                                        // past the 8 s window: the next three count afresh
    finger(255, 125); rec(400); finger(255, 125); rec(400); finger(255, 125); rec(3600);
    nav.pop();
    // Stills, each from a fresh wake so he has something to say.
    auto wake = [&]() { sim::advance(20UL * 60UL * 1000UL); nav.push(makeLockView()); };
    wake(); run(1300); shot("st_1_morning_wave"); run(8000);
    run(1000); tap(scenes::MASCOT_X + 5, scenes::GROUND - 45); run(200); shot("st_2_poke");
    run(9000); tap(scenes::MASCOT_X + 5, scenes::GROUND - 45); tap(scenes::MASCOT_X + 5, scenes::GROUND - 45); tap(scenes::MASCOT_X + 5, scenes::GROUND - 45); run(600); shot("st_3_dizzy");
    run(9000);
    const ConvKey trail = ConvKey::contact(g_node->contacts[3].id.pub_key);
    history.add(trail, 0, ST_RECV, "Trailhead", "Made it to the top!", app::now(), 1, 30);
    run(1100); shot("st_4_message"); run(9000);
    battery.plugged = true; run(2300); shot("st_5_charger"); run(9000);
    nav.pop();
    battery.plugged = false;
    history.markRead(trail);
    sim::epoch = morning + 14UL * 3600UL;             // 11:41 pm
    wake(); run(700); shot("st_6_late_yawn"); run(1500); shot("st_7_late_said"); run(8000);
    nav.pop();
    sim::epoch = morning + 5UL * 3600UL;              // 2:41 pm, and nearly flat
    battery.pct = 12;
    wake(); run(1500); shot("st_8_low_battery");
    nav.pop();
    battery.pct = 87;
    printf("%d gif frames\n", frame);
    return 0;
  }
  // "squatch_sim OUT squatch": the lock face's sasquatch only - hello on waking, a
  // poke, three pokes (stars), a tap somewhere else - in each theme.
  if (argc > 2 && !strcmp(argv[2], "squatch")) {
    nav.push(makeHomeView());
    for (int t = 0; t < THEME_COUNT && t < 6; t++) {
      ui_settings.themeId = t;
      app::applyTheme();
      const char* tn = THEME_NAMES[t];
      char n[64];
      sim::advance(20UL * 60UL * 1000UL);            // dark a good while: he says hello
      nav.push(makeLockView());
      run(1100);  snprintf(n, sizeof(n), "sq_%s_1_hello", tn); shot(n);
      run(5000);  snprintf(n, sizeof(n), "sq_%s_2_walking", tn); shot(n);
      tap(scenes::MASCOT_X + 5, scenes::GROUND - 45); snprintf(n, sizeof(n), "sq_%s_3_poke", tn); shot(n);
      run(900);   snprintf(n, sizeof(n), "sq_%s_4_poke_said", tn); shot(n);
      tap(scenes::MASCOT_X + 5, scenes::GROUND - 45); tap(scenes::MASCOT_X + 5, scenes::GROUND - 45);
      run(300);   snprintf(n, sizeof(n), "sq_%s_5_dizzy", tn); shot(n);
      run(6000);
      tap(60, 110); snprintf(n, sizeof(n), "sq_%s_6_tap_elsewhere", tn); shot(n);
      run(4000);
      nav.pop();
    }
    return 0;
  }
#endif
  // "squatch_sim OUT spooky": the Halloween theme's lock face - every costume, in
  // every place (sp_COSTUME_PLACE), then one of them waking, talking and with a
  // message waiting.
  if (argc > 2 && !strcmp(argv[2], "spooky")) {
    if (argc > 3) strlcpy(g_node->prefs().node_name, argv[3], sizeof(g_node->prefs().node_name));
    ui_settings.themeId = 4;
    app::applyTheme();
    populateHistory();
    nav.push(makeHomeView());
    char n[64];
    for (int c = 0; c < spooky::COSTUMES; c++)
      for (int p = 0; p < spooky::PLACES; p++) {
        spooky::costume() = c; spooky::place() = p;
        nav.push(makeLockView());
        run(9000 + c * 700 + p * 1900);
        snprintf(n, sizeof(n), "sp_%s_%s", spooky::costumeName(c), spooky::placeName(p)); shot(n);
        nav.pop();
      }
    {
      ConvKey keys[64];
      const uint16_t k = history.conversations(keys, 64);
      for (uint16_t i = 0; i < k; i++) history.markRead(keys[i]);
    }
    for (int c = 0; c < spooky::COSTUMES; c++) {
      spooky::costume() = c; spooky::place() = c % spooky::PLACES;
      sim::advance(20UL * 60UL * 1000UL);            // dark a good while: hello, with a wave
      nav.push(makeLockView());
      run(1300);
      snprintf(n, sizeof(n), "sphello_%s", spooky::costumeName(c)); shot(n);
      nav.pop();
    }
    for (int k = 0; k < 4; k++) {                    // each start moves on to the next of both
      themes::load();
      printf("start %d: %s, %s\n", k, spooky::costumeName(spooky::costume()), spooky::placeName(spooky::place()));
    }
    return 0;
  }
  // "squatch_sim OUT spookyanim NAME": the Halloween lock face as the site's animation -
  // four restarts' worth, a different costume and place in each, 36 frames apiece, one
  // every 50 ms (anim_NNN). The first wakes after a good while, so he says hello.
  if (argc > 2 && !strcmp(argv[2], "spookyanim")) {
    ui_settings.themeId = 4;
    randomSeed(1000 + 4 * 7919);
    app::applyTheme();
    populateHistory();
    {
      ConvKey keys[64];
      const uint16_t k = history.conversations(keys, 64);
      for (uint16_t i = 0; i < k; i++) history.markRead(keys[i]);
    }
    if (argc > 3) strlcpy(g_node->prefs().node_name, argv[3], sizeof(g_node->prefs().node_name));
    nav.push(makeHomeView());
    static const uint8_t SHOW[4][2] = {{spooky::WITCH, spooky::STREET}, {spooky::GHOST, spooky::GRAVEYARD},
                                       {spooky::PUMPKIN, spooky::PATCH}, {spooky::SKELETON, spooky::WOODS}};
    int frame = 0;
    for (int s = 0; s < 4; s++) {
      spooky::costume() = SHOW[s][0]; spooky::place() = SHOW[s][1];
      if (s == 0) sim::advance(20UL * 60UL * 1000UL);
      nav.push(makeLockView());
      if (s) run(3000 + s * 900);
      for (int k = 0; k < (s == 0 ? 56 : 36); k++) {
        run(50);
        char n[32];
        snprintf(n, sizeof(n), "anim_%03d", frame++);
        shot(n);
      }
      nav.pop();
    }
    return 0;
  }
  // "squatch_sim OUT spookyfx": the Halloween theme's own screen changes, eight moments
  // of each (fx_KIND_N), as the USB check would step through them, and the power-down.
  if (argc > 2 && !strcmp(argv[2], "spookyfx")) {
    ui_settings.themeId = 4;
    app::applyTheme();
    populateHistory();
    spooky::costume() = spooky::WITCH; spooky::place() = spooky::STREET;
    static Canvas home, chats, lock, out;
    for (Canvas* c : {&home, &chats, &lock, &out}) { c->setColorDepth(16); c->createSprite(L::W, L::H); }
    nav.push(makeHomeView()); run(900);
    nav.compose(); nav.canvas().pushSprite(&home, 0, 0);
    app::openChats(); run(300);
    nav.compose(); nav.canvas().pushSprite(&chats, 0, 0);
    nav.push(makeLockView()); run(1500);
    nav.compose(); nav.canvas().pushSprite(&lock, 0, 0);
    struct { const char* name; fx::Trans kind; Canvas* from; Canvas* to; int ms; } K[] = {
      {"forward", fx::Trans::Forward, &home, &chats, 420}, {"back", fx::Trans::Back, &chats, &home, 440},
      {"unlock", fx::Trans::Unlock, &lock, &home, 760},    {"lock", fx::Trans::Lock, &home, &lock, 900},
      {"wake", fx::Trans::Wake, &lock, &lock, 320},        {"sleep", fx::Trans::Sleep, &lock, &lock, 280}};
    char n[48];
    for (auto& k : K)
      for (int i = 0; i < 8; i++) {
        fx::transitionFrame(k.kind, *k.from, *k.to, out, k.ms * (i * 2 + 1) / 16);
        snprintf(n, sizeof(n), "fx_%s_%d", k.name, i); savePPM(out, n);
      }
    for (int i = 0; i < 8; i++) {
      fx::render(2, lock, out, (i * 2 + 1) / 16.0f);
      snprintf(n, sizeof(n), "fx_powerdown_%d", i); savePPM(out, n);
    }
    return 0;
  }
  // "squatch_sim OUT jolly": the Squatchmas theme's lock face - every outfit in every
  // place (xm_OUTFIT_PLACE), then a walk of 90 frames, 33 ms apart, in each place in a
  // different outfit (xmwalk_PLACE_NNN), for the GIFs.
  // "squatch_sim OUT qr": the "show my QR code" screen (qr_plain, and qr_long with a long
  // name full of characters that need encoding), to check it scans.
  // "squatch_sim OUT chattext": a conversation at each chat text size (GitHub #14),
  // bubbles and compact, plus one long message with emoji to check wrapping and lines.
  if (argc > 2 && !strcmp(argv[2], "chattext")) {
    ui_settings.themeId = 0;
    app::applyTheme();
    populateHistory();
    const ConvKey inw = ConvKey::channel(g_node->channels[1].channel.secret);
    history.add(inw, 0, ST_RECV, "Pine Marten", "Snow at the summit \xF0\x9F\x91\x8D" " bring chains, the road past the lodge is icy and the repeater hut door is frozen shut again", sim::epoch - 120, 3, 14);
    nav.push(makeHomeView());
    run(300);
    char n[48];
    for (int compact = 0; compact < 2; compact++)
      for (int size = 0; size < 3; size++) {
        ui_settings.compactChat = compact; ui_settings.chatText = size;
        app::openThreadForChannel(1); run(400);
        snprintf(n, sizeof(n), "chat_%s_%d", compact ? "compact" : "bubbles", size); shot(n);
        if (!compact) {                                // a draft in the box you type in
          for (const char* c = "On my way up, see you at the lodge"; *c; c++) nav.key(*c);
          run(100);
          snprintf(n, sizeof(n), "chat_typing_%d", size); shot(n);
          // The cursor moved back 11 (to before "the lodge"), "old " typed there.
          nav.top()->moveCursor(-9, false);
          for (const char* c = "old "; *c; c++) nav.key(*c);
          run(100);
          snprintf(n, sizeof(n), "chat_cursor_%d", size); shot(n);
        }
        nav.pop(); run(100);
      }
    return 0;
  }
  if (argc > 2 && !strcmp(argv[2], "qr")) {
    ui_settings.themeId = 0;
    app::applyTheme();
    nav.push(makeHomeView());
    run(300);
    qr::showMine(); run(500); shot("qr_plain"); nav.pop();
    strlcpy(g_node->prefs().node_name, "Squatch T-Deck & friends #1", sizeof(g_node->prefs().node_name));
    qr::showMine(); run(500); shot("qr_long"); nav.pop();
    printf("link %s\n", qr::contactLink().c_str());
    return 0;
  }
  // "squatch_sim OUT trees": the lock face in every scene with trees, walking long enough
  // for a few to pass behind him (tr_SCENE_NNN, every third frame of the pager's 42 ms).
  if (argc > 2 && !strcmp(argv[2], "trees")) {
    populateHistory();
    {
      ConvKey keys[64];
      const uint16_t k = history.conversations(keys, 64);
      for (uint16_t i = 0; i < k; i++) history.markRead(keys[i]);
    }
    nav.push(makeHomeView());
    struct { uint8_t theme, place; const char* name; } S[] = {
      {0, 0, "squatch"}, {3, 0, "aurora"}, {4, spooky::WOODS, "halloween_woods"},
      {5, jolly::CABIN, "xm_cabin"}, {5, jolly::TREEFARM, "xm_treefarm"}, {5, jolly::LAKE, "xm_lake"}, {5, jolly::TOWER, "xm_tower"}};
    char n[64];
    for (const auto& s : S) {
      ui_settings.themeId = s.theme;
      app::applyTheme();
      if (s.theme == 4) { spooky::costume() = 0; spooky::place() = s.place; }
      if (s.theme == 5) { jolly::outfit() = jolly::SANTA; jolly::place() = s.place; }
      nav.push(makeLockView());
      run(3000);
      for (int f = 0; f < 150; f++) {
        frameOf(42);
        if (f % 3 == 0) { snprintf(n, sizeof(n), "tr_%s_%03d", s.name, f / 3); shot(n); }
      }
      nav.pop();
    }
    return 0;
  }
  if (argc > 2 && !strcmp(argv[2], "jolly")) {
    ui_settings.themeId = 5;
    app::applyTheme();
    populateHistory();
    {
      ConvKey keys[64];
      const uint16_t k = history.conversations(keys, 64);
      for (uint16_t i = 0; i < k; i++) history.markRead(keys[i]);
    }
    nav.push(makeHomeView());
    char n[64];
    for (int c = 0; c < jolly::OUTFITS; c++)
      for (int p = 0; p < jolly::PLACES; p++) {
        jolly::outfit() = c; jolly::place() = p;
        nav.push(makeLockView());
        run(9000 + c * 700 + p * 1900);
        snprintf(n, sizeof(n), "xm_%s_%s", jolly::outfitName(c), jolly::placeName(p)); shot(n);
        nav.pop();
      }
    static const uint8_t WALK[4] = {jolly::SANTA, jolly::ELF, jolly::REINDEER, jolly::SNOWMAN};
    for (int p = 0; p < jolly::PLACES; p++) {
      jolly::outfit() = WALK[p]; jolly::place() = p;
      sim::advance(20UL * 60UL * 1000UL);            // dark a good while: he says hello
      nav.push(makeLockView());
      for (int f = 0; f < 90; f++) {
        frameOf(42);                                   // the pager's lock frame
        snprintf(n, sizeof(n), "xmwalk_%s_%03d", jolly::placeName(p), f); shot(n);
      }
      nav.pop();
    }
    return 0;
  }
  // "squatch_sim OUT jollyfx": the Squatchmas screen changes frame by frame, 20 ms apart
  // (xfx_KIND_NNN), and its wake, sleep and power-down, for the GIFs.
  if (argc > 2 && !strcmp(argv[2], "jollyfx")) {
    ui_settings.themeId = 5;
    app::applyTheme();
    populateHistory();
    jolly::outfit() = jolly::SANTA; jolly::place() = jolly::CABIN;
    static Canvas home, chats, lock, out;
    for (Canvas* c : {&home, &chats, &lock, &out}) { c->setColorDepth(16); c->createSprite(L::W, L::H); }
    nav.push(makeHomeView()); run(900);
    nav.compose(); nav.canvas().pushSprite(&home, 0, 0);
    app::openChats(); run(300);
    nav.compose(); nav.canvas().pushSprite(&chats, 0, 0);
    nav.push(makeLockView()); run(1500);
    nav.compose(); nav.canvas().pushSprite(&lock, 0, 0);
    struct { const char* name; fx::Trans kind; Canvas* from; Canvas* to; int ms; } K[] = {
      {"forward", fx::Trans::Forward, &home, &chats, 600}, {"back", fx::Trans::Back, &chats, &home, 620},
      {"unlock", fx::Trans::Unlock, &lock, &home, 950},    {"lock", fx::Trans::Lock, &home, &lock, 1250}};
    char n[48];
    for (auto& k : K)
      for (int ms = 0, i = 0; ms <= k.ms + 25; ms += 25, i++) {   // 25 ms apart: the pager's 41 fps
        fx::transitionFrame(k.kind, *k.from, *k.to, out, ms, 25);
        snprintf(n, sizeof(n), "xfx_%s_%03d", k.name, i); savePPM(out, n);
      }
    struct { const char* name; uint8_t kind; int ms; } R[] = {{"wake", 0, 640}, {"sleep", 1, 520}, {"powerdown", 2, 1150}};
    for (auto& r : R)
      for (int ms = 0, i = 0; ms <= r.ms; ms += 25, i++) {
        fx::render(r.kind, lock, out, (float)ms / r.ms);
        snprintf(n, sizeof(n), "xfx_%s_%03d", r.name, i); savePPM(out, n);
      }
    return 0;
  }
  // "squatch_sim OUT owntheme": the owner's own themes (themestore.h), as a USB line
  // would bring them: kept, listed, read back after a "restart", replaced by name,
  // taken off, a fifth refused. Prints each check; own_* are the pictures.
  // "squatch_sim OUT sdreset": Settings > Backups and the three new SD actions' confirms.
  if (argc > 2 && !strcmp(argv[2], "games")) {
    // Each game: its start page, a few seconds of play, and whatever that ends in.
    extern void openGames();
    ui_settings.themeId = 0; app::applyTheme();
    nav.push(makeHomeView()); run(300);
    openGames(); run(400); shot("games_menu");
    const char* names[] = {"run", "snake", "2048"};
    for (int k = 0; k < 3; k++) {
      nav.top()->press(); run(400);
      shot((String("game_") + names[k] + "_start").c_str());
      nav.top()->press(); run(100);
      if (k == 0) {
        run(900); nav.top()->press(); run(200); shot("game_run_jump"); run(500); shot("game_run_land");
        run(9000); shot("game_run_over");
      } else if (k == 1) {
        for (const char* p = "sdsdwd"; *p; p++) { nav.top()->key(*p); run(420); }
        shot("game_snake_play"); run(6000); shot("game_snake_over");
      } else {
        for (int i = 0; i < 60; i++) { nav.top()->key("asda"[i % 4]); run(40); }
        shot("game_2048_play");
        for (int i = 0; i < 1500; i++) { nav.top()->key("asdw"[i % 4]); if (i % 50 == 0) run(40); }
        run(600); shot("game_2048_over");
      }
      nav.pop(); run(400);
      nav.top()->rotate(1); run(100);
    }
    return 0;
  }
  if (argc > 2 && !strcmp(argv[2], "sdreset")) {
    extern SdState g_simSd;
    ui_settings.themeId = 0; app::applyTheme(); populateHistory();
    View* home = makeHomeView();
    nav.push(home); run(300);
    app::openSettings(); run(300);
    type("bb"); run(200);
    shot("sd_settings");
    enter(); run(400);
    shot("sd_backups");
    const char* steps[][2] = {{"f", "sd_confirm_format"}, {"e", "sd_confirm_erase"}, {"r", "sd_confirm_reset"}};
    for (auto& st : steps) {
      type(st[0]); run(200);
      shot((String(st[1]) + "_focus").c_str());
      enter(); run(400);
      shot(st[1]);
      nav.pop(); run(300);
    }
    // From the top again: "erase sd backups", over to Yes ("No" is what it opens on).
    nav.pop(); enter(); run(400);
    type("e"); enter(); run(400);
#if INW_M9
    press(M9_RIGHT);
#else
    nav.top()->rotate(1);
#endif
    run(200);
    shot("sd_confirm_erase_yes");
    enter(); run(600);
    shot("sd_after_erase");
    clearTo(home);
    g_simSd = SD_UNREADABLE;
    sdWriteFailed("sim");             // dataio.cpp has it mounted: let it go
    app::openSettings(); run(300);
    type("bb"); enter(); run(400);
    shot("sd_backups_unreadable");
    return 0;
  }
  if (argc > 2 && !strcmp(argv[2], "owntheme")) {
    int bad = 0;
    auto check = [&](bool ok, const char* what) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) bad++; };
    const char* DUSK = "1 3 1a0f1f2a17304a2a4fff9e5eb0477af6e1d0a78a95ffd166ff5a6efff6ec331c385a2a4a7ec8e33d21464a3418 Dusk Ridge";
    const char* PAPER = "1 0 f4efe6e9e2d4cfc6b4b3261e7a5c582a26226f675c8a5a00c62828000000e2dccff3c9c41f5fbfead9c8f7e2a6 Paper";
    CustomTheme t;
    themes::load();
    check(themes::count() == THEME_COUNT, "nothing kept yet: the menu lists the built-in ones");
    check(themeline::parse(DUSK, t) && themes::put(t) == themes::CUSTOM_BASE, "the first goes in slot 0 (id 16)");
    check(themeline::parse(PAPER, t) && themes::put(t) == themes::CUSTOM_BASE + 1, "the second in slot 1 (id 17)");
    check(themes::count() == THEME_COUNT + 2 && themes::idAt(THEME_COUNT) == 16 && themes::idAt(THEME_COUNT + 1) == 17, "the menu lists both, the owner's after the built-in ones");
    check(!strcmp(themes::spec(16).name, "Dusk Ridge") && themes::spec(16).style == STYLE_AURORA && themes::spec(16).palette.green == 0xff9e5e,
          "its name, its look and its colours are what the menu and the screens read");
    check(themes::spec(16).msg == themes::spec(3).msg ? true : !strcmp(themes::spec(16).msg->name, THEMES[3].msg->name), "it sounds like the look it wears");
    themes::load();                                    // a restart: read again from what was kept
    check(themes::count() == THEME_COUNT + 2 && !strcmp(themes::spec(17).name, "Paper") && themes::spec(17).palette.bg == 0xf4efe6 &&
          themes::spec(17).palette.mentionBg == 0xf7e2a6, "after a restart both are still there, every colour as sent");
    CustomTheme again = *themes::custom(16);
    again.colour[3] = 0x00ffcc;
    strcpy(again.name, "dusk ridge");                  // the same name in other letters
    check(themes::put(again) == 16 && themes::count() == THEME_COUNT + 2 && themes::spec(16).palette.green == 0x00ffcc, "the same name again replaces it, in its slot");
    strcpy(t.name, "Three"); check(themes::put(t) == 18, "a third");
    strcpy(t.name, "Four"); check(themes::put(t) == 19, "a fourth");
    strcpy(t.name, "Five"); check(themes::put(t) == -1 && themes::count() == THEME_COUNT + 4, "a fifth is refused, and nothing changes");
    check(themes::remove(17) && !themes::valid(17) && themes::count() == THEME_COUNT + 3 && themes::idAt(THEME_COUNT + 1) == 18, "one taken off: its id is gone and the list closes up");
    check(!themes::remove(2) && !themes::remove(17) && !themes::remove(99), "a built-in one, or one that isn't there, can't be taken off");
    check(!strcmp(themes::spec(17).name, THEMES[0].name) && !strcmp(themes::spec(200).name, THEMES[0].name), "an id that isn't there reads as the first theme");
    strcpy(t.name, "Five"); check(themes::put(t) == 17, "and the free slot takes the next one");
    themes::load();
    check(themes::count() == THEME_COUNT + 4 && !strcmp(themes::spec(17).name, "Five") && !strcmp(themes::spec(16).name, "dusk ridge"), "after another restart: all four, as left");
    printf("%s\n", bad ? "FAILED" : "ALL PASS");

    // The pictures: Dusk Ridge showing, and the Theme menu with the owner's in it.
    themes::remove(17); themes::remove(18); themes::remove(19);
    themeline::parse(DUSK, t); themes::put(t);
    themeline::parse(PAPER, t); themes::put(t);
    populateHistory();
    View* home = makeHomeView();
    nav.push(home);
    ui_settings.themeId = 16;
    app::applyTheme();
    home->resume(); run(900);
    shot("own_home");
    sim::advance(20UL * 60UL * 1000UL);
    nav.push(makeLockView()); run(2600);
    shot("own_lock");
    nav.pop();
    app::openThreadForChannel(1); run(300);
    shot("own_thread");
    clearTo(home);
#if BOARD_HAS_TOUCH
    app::openSettings(); run(300);
    nav.top()->key('t'); nav.top()->press(); run(400);
    shot("own_theme_menu");
    clearTo(home);
    ui_settings.themeId = 17;                          // the light one
    app::applyTheme();
    home->resume(); run(600);
    shot("own_home_light");
    app::openThreadForChannel(1); run(300);
    shot("own_thread_light");
    clearTo(home);
#endif
    return bad ? 1 : 0;
  }
  // "squatch_sim OUT basis": what the website's theme maker is made from
  // (tools/theme_atlas.py). Each look's screens, drawn over and over without a moment
  // passing: once in fifteen dark colours, then fifteen times with one of them nearly
  // white. Nearly everything the screens do with a colour is a sum (a fill, a blend,
  // a fade), so from those sixteen any palette's picture can be worked out, to the
  // pixel. The pictures after them are real palettes, to hold that sum against.
  if (argc > 2 && !strcmp(argv[2], "basis")) {
    strlcpy(g_node->prefs().node_name, argc > 3 ? argv[3] : "Squatch Mesh", sizeof(g_node->prefs().node_name));
    View* home = makeHomeView();
    nav.push(home);
    const uint32_t shown = sim::epoch;                 // every picture says 9:41
    static const int KINDS = 22;
    auto palette = [](int look, int k, CustomTheme& t) {
      t.look = (uint8_t)look;
      strcpy(t.name, "basis");
      // 0: fifteen dark colours, no two the same and none of them black (two colours
      // alike, or one that is the library's "see-through", would draw differently:
      // text whose colour is its background's gets no background). 1-15: the same with
      // one of them nearly white. tools/theme_atlas.py has these same numbers.
      for (int i = 0; i < 15; i++)
        t.colour[i] = ((uint32_t)((1 + i % 3) << 3) << 16) | ((uint32_t)((2 + i % 5) << 2) << 8) | (uint32_t)((1 + i % 2) << 3);
      if (k >= 1 && k <= 15) t.colour[k - 1] = 0xF0F0E8;
      else if (k >= 16 && k <= 19) {                   // 16: this look's own; then the other three's
        const Palette& p = THEMES[(look + k - 16) % 4].palette;
        const uint32_t c[15] = {p.bg, p.panel, p.line, p.green, p.greenDim, p.txt, p.dim, p.amber,
                                p.red, p.white, p.bubbleIn, p.bubbleOut, p.blue, p.focus, p.mentionBg};
        memcpy(t.colour, c, sizeof(c));
      } else if (k == 20) {                            // a light one: paper, ink, a red accent
        const uint32_t c[15] = {0xf4efe6, 0xe9e2d4, 0xcfc6b4, 0xb3261e, 0x7a5c58, 0x2a2622, 0x6f675c, 0x8a5a00,
                                0xc62828, 0x000000, 0xe2dccf, 0xf3c9c4, 0x1f5fbf, 0xead9c8, 0xf7e2a6};
        memcpy(t.colour, c, sizeof(c));
      } else if (k == 21) {                            // anything at all
        uint32_t h = 0x9e3779b9u * (uint32_t)(look + 7);
        for (uint32_t& c : t.colour) { h ^= h << 13; h ^= h >> 17; h ^= h << 5; c = h & 0xFFFFFF; }
      }
    };
    auto use = [&](int look, int k) {
      CustomTheme t;
      palette(look, k, t);
      ui_settings.themeId = (uint8_t)themes::put(t);   // the same name each time: the same slot
      app::applyTheme();
    };
    auto pictures = [&](int look, const char* screen) {
      static uint8_t* rgb = nullptr;
      for (int k = 0; k < KINDS; k++) {
        use(look, k);
        if (nav.top()) nav.top()->resume();            // anything a screen keeps drawn is drawn again
        sim::epoch = shown - (millis() - 100000) / 1000;
        View* v = nav.top();
        Canvas& g = nav.canvas();
        g.fillScreen(theme.bg);
        if (v && !v->isLock()) drawStatusBar(g, theme, !hasClock(v));
        if (v) v->draw(g);
        nav.drawOverlays(g);
        const int w = g.width(), h = g.height();
        if (!rgb) rgb = (uint8_t*)malloc((size_t)w * h * 3);
        for (int y = 0; y < h; y++)
          for (int x = 0; x < w; x++) {
            const uint16_t px = g.readPixel(x, y);
            uint8_t* o = rgb + ((size_t)y * w + x) * 3;
            o[0] = ((px >> 11) & 31) * 255 / 31; o[1] = ((px >> 5) & 63) * 255 / 63; o[2] = (px & 31) * 255 / 31;
          }
        size_t len = 0;
        void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb, w, h, 3, &len, 6, 0);
        char path[512];
        snprintf(path, sizeof(path), "%s/b%d_%s_%02d.png", s_out, look, screen, k);
        FILE* f = png ? fopen(path, "wb") : nullptr;
        if (f) { fwrite(png, 1, len, f); fclose(f); }
        else printf("can't write %s\n", path);
        free(png);
      }
      use(look, 16);
    };
    // The messages, a few minutes old by the clock the pictures show.
    auto fresh = [&] {
      sim::epoch = shown;
      populateHistory();
      // Someone says your name, so that colour is in the picture.
      const ConvKey inw = ConvKey::channel(g_node->channels[1].channel.secret);
      char msg[64];
      snprintf(msg, sizeof(msg), "@[%s] bring the long antenna", g_node->prefs().node_name);
      history.add(inw, HF_MENTION, ST_RECV, "Trailhead", msg, sim::epoch - 120, 1, 28);
      // And you answer, so the colour of your own bubbles is in it too.
      history.add(inw, HF_OUT, ST_DELIVERED, g_node->prefs().node_name, "Packed. See you at 10", sim::epoch - 60);
      history.markRead(inw);
    };
    for (int look = 0; look < 4; look++) {
      use(look, 16);
      fresh();
      clearTo(home);
      home->resume();
      run(900);
      pictures(look, "home");
      randomSeed(4242 + look);
      sim::advance(20UL * 60UL * 1000UL);              // dark a good while: he says hello
      nav.push(makeLockView());
      run(2600);                                       // and has finished saying it
      pictures(look, "lock");
      nav.pop();
      fresh();
      app::openChats(); run(300);
      pictures(look, "chats");
      app::openThreadForChannel(1); run(300);
      pictures(look, "thread");
      clearTo(home);
#if BOARD_HAS_TOUCH
      app::openSettings(); run(300);
      pictures(look, "settings");
      clearTo(home);
#endif
      printf("look %d done\n", look);
    }
    return 0;
  }
  // The boot screen, half way through starting, and the power-off teardown.
  for (int t = 0; t < THEME_COUNT && t < 6; t++) {
    ui_settings.themeId = t;
    app::applyTheme();
    Canvas& g = nav.canvas();
    boot::drawLogo(g);
    g.fillRect(boot::BAR_X + 1, boot::BAR_Y + 1, (boot::BAR_W - 2) * 7 / 12, 3, theme.green);
    boot::drawMark(g, 0, 0, 900, true);
    char n[48];
    snprintf(n, sizeof(n), "%s_boot", THEME_NAMES[t]); savePPM(g, n);
    if (t == 0) {
      boot::drawGoodbye(g, 1200, -1); savePPM(g, "goodbye_saving");
      boot::drawGoodbye(g, 1500, 280); savePPM(g, "goodbye_teardown");
    }
  }
  View* home = makeHomeView();       // the bottom of the stack, as on the pager: never popped
  nav.push(home);
  for (int t = 0; t < THEME_COUNT && t < 6; t++) {
    ui_settings.themeId = t;
    app::applyTheme();
    populateHistory();
    home->resume();
    char n[64];
    const char* tn = THEME_NAMES[t];
    run(600);
#if BOARD_HOME_DASHBOARD
    snprintf(n, sizeof(n), "%s_home", tn); shot(n);
    home->rotate(1); run(200);           // the trackball's highlight appears
    home->rotate(4); run(200);
    snprintf(n, sizeof(n), "%s_home_trackball", tn); shot(n);
    run(16000);                          // left alone, the highlight goes
#else
    snprintf(n, sizeof(n), "%s_home_messages", tn); shot(n);
    static const char* TILE[] = {"contacts", "map", "tools", "settings"};
    for (int i = 0; i < 4; i++) {
      home->rotate(1); run(900);
      snprintf(n, sizeof(n), "%s_home_%s", tn, TILE[i]); shot(n);
    }
    for (int i = 0; i < 4; i++) home->rotate(-1);
    run(900);
#endif

    View* lock = makeLockView();
    nav.push(lock);
    run(1200);
    snprintf(n, sizeof(n), "%s_lock", tn); shot(n);
    nav.pop();

    app::openChats(); run(300);
    snprintf(n, sizeof(n), "%s_chats", tn); shot(n);
    app::openThreadForChannel(1); run(300);
    snprintf(n, sizeof(n), "%s_thread_inw", tn); shot(n);
    clearTo(home);
    app::openThreadForContact(g_node->contacts[3].id.pub_key); run(300);
    snprintf(n, sizeof(n), "%s_thread_trailhead", tn); shot(n);
    clearTo(home);
  }

#if INW_M9
  return keysTour(home);
#endif
#if BOARD_HAS_TOUCH
  // A finger's tour, in the first theme: every step is a picture to check.
  ui_settings.themeId = (argc > 2 && !strcmp(argv[2], "aurora")) ? 3 : 0;   // "squatch_sim OUT aurora": the tour in Aurora
  app::applyTheme();
  populateHistory();
  home = nullptr;
  clearTo(nullptr == home ? nav.top() : home);
  View* base = nav.top();
  nav.push(makeLockView()); run(600);
  shot("touch_0_locked");
  tap(40, 100);                        shot("touch_1_tap_says_swipe");   // off the character: a tap on him is a poke
  swipe(160, 200, 160, 80);            shot("touch_2_swiped_up");
  tap(8 + 28, 200);                    shot("touch_3_tapped_chats");
  tap(160, 42 + 22);                   shot("touch_4_tapped_first_chat");
  drag(160, 90, 160, 190);             shot("touch_5_dragged_older");
  swipe(4, 120, 150, 120);             shot("touch_6_edge_swipe_back");
  tap(20, 30);                         shot("touch_7_header_back");
  tap(160, 62 + 3 + 34 + 17);          shot("touch_8_tapped_second_row");
  clearTo(base);
  // The status bar's right half: quick settings, a switch flipped in it, and a second
  // tap on the bar that mustn't open it twice.
  tap(250, 8);                         shot("touch_9_quick_settings");
  // The panel: brightness dragged down, volume tapped up, a tile switched off, sound
  // switched off, then the trackball rolled onto a tile and clicked onto a slider.
  drag(240, 72, 90, 72);               shot("touch_10_quick_brightness_dragged");
  tap(280, 114);                       shot("touch_11_quick_volume_tapped");
  tap(160, 158);                       shot("touch_11b_quick_bluetooth_off");
  tap(56, 212);                        shot("touch_11c_quick_sound_off");
  nav.rotate(1); nav.rotate(1); nav.rotate(1); nav.rotate(1); run(200);
                                       shot("touch_11d_quick_trackball_on_tile");
  nav.rotate(-1); nav.rotate(-1); nav.rotate(-1); nav.press(); run(200);
                                       shot("touch_11e_quick_trackball_holds_slider");
  tap(250, 8);                         shot("touch_11f_quick_still_one");
  swipe(160, 200, 160, 90);            shot("touch_11g_quick_swiped_away");
  clearTo(base);
  // Pulled down from the top edge: a quick flick, then a slow drag, each from the home
  // screen. Then a pull that starts lower down, which must stay the list's own scroll.
  swipe(160, 6, 160, 120);             shot("touch_12_flick_down_quick");
  clearTo(base);
  drag(120, 8, 120, 110);              shot("touch_13_slow_pull_quick");
  clearTo(base);
  app::openChats(); run(300);
  swipe(160, 80, 160, 190);            shot("touch_14_pull_in_list_not_quick");
  clearTo(base);

  // Tools > hardware check, part way through being tried: touch and keys done,
  // the ball rolled every way but right, not clicked yet.
  openHardwareCheck(); run(300);       shot("check_0_fresh");
  touchPanel.count = 14;
  keyboard.last = 'h';
  tdeck_tb::simCounts[0] = 4; tdeck_tb::simCounts[1] = 6; tdeck_tb::simCounts[2] = 3;
  tap(160, 120);                       shot("check_1_part_way");
  tdeck_tb::simCounts[3] = 2;
  nav.top()->press(); run(300);        shot("check_2_all_green");
  clearTo(base);

  // Tools > touch test: two rings tapped, then all four, then a unit whose
  // touch comes out mirrored left-right (the taps land on the far side).
  openTouchTest(); run(300);           shot("touchtest_0");
  drag(70, 110, 250, 170);
  tap(24, 42 + 24); tap(296, 42 + 24); shot("touchtest_1_two_rings");
  tap(296, 216); tap(24, 216);         shot("touchtest_2_lines_up");
  nav.top()->press(); run(100);
  tap(296, 42 + 24); tap(24, 42 + 24); tap(24, 216); tap(296, 216);
  shot("touchtest_3_mirrored_fixed");
  ui_settings.orient = 0;
  clearTo(base);

  // The dock's other screens, by finger: Settings, People, Map.
  app::openSettings(); run(300);          shot("dock_settings_0");
  drag(160, 210, 160, 90);                shot("dock_settings_1_dragged");
  clearTo(base);
  app::openContacts(); run(300);          shot("dock_people_0");
  tap(150, 42 + 12);                      shot("dock_people_1_sort_tapped");
  drag(160, 200, 160, 110);               shot("dock_people_2_dragged");
  clearTo(base);
  app::openMap(0, 0, nullptr); run(300);  shot("dock_map_0");
  tap(320 - 24, 18 + 30 + 42 + 18);       shot("dock_map_1_zoomed_out");
  drag(200, 140, 120, 110);               shot("dock_map_2_dragged");
  doubleTap(120, 150);                    shot("dock_map_3_double_tap");
  tap(8, 8);
  clearTo(base);

  // What's under the dock, by finger.
  app::openTools(); run(300);             shot("tools_0");
  // Discover: three answers already in, then the listening time runs out.
  for (int i = 0; i < 3; i++) {
    DiscoverHit& h = g_node->discovered[i];
    memcpy(h.pub, g_node->contacts[i].id.pub_key, 32);
    h.type = ADV_TYPE_REPEATER; h.theirSnr4 = 40 - 30 * i; h.ourSnr4 = 32 - 36 * i; h.rssi = -70 - 12 * i; h.at = millis();
  }
  g_node->discoveredCount = 3;
  tap(160, 42 + 3 * 28 + 14); run(13000); shot("tools_1_discover");
  clearTo(base);
  app::openSettings(); run(300);
  tap(8 + 149 + 6 + 70, 46 + 2 * 58 + 26); run(300);   shot("settings_wifi");
  tap(160, 42 + 2 * 28 + 14); run(300);                shot("settings_wifi_scan");
  clearTo(base);
  app::openSettings(); run(300);
  nav.top()->key('d'); nav.top()->press(); run(300);   shot("settings_display_0");
  drag(160, 220, 160, 60); drag(160, 220, 160, 60);    shot("settings_display_1_touch");
  clearTo(base);
  app::openContacts(); run(300);
  tap(160, 42 + 28 + 17); run(300);                    shot("contact_detail");
  clearTo(base);

  // Pop-ups over the home screen, and typing a password.
  nav.banner("Ridge Runner", COUNT_ME_IN, 6000); run(400);   shot("overlay_banner");
  nav.toast("not a contact yet - it will be once it adverts", 6000); run(400);      shot("overlay_toast_long");
  run(7000);
  app::openSettings(); run(300);
  tap(8 + 149 + 6 + 70, 46 + 2 * 58 + 26); run(300);
  tap(160, 42 + 2 * 28 + 14); run(300);
  tap(160, 42 + 14); run(300);
  for (const char* k = "hunter2"; *k; k++) nav.top()->key(*k);
  run(1200);                                           shot("prompt_password");
  clearTo(base);

  // Region scopes: Settings > Radio & Mesh > region scope, ask the repeaters,
  // pick one; then a channel of its own, and its chat header.
  app::openSettings(); run(300);
  tap(8 + 149 + 6 + 70, 46 + 26); run(300);           // the Radio & Mesh tile
  drag(160, 220, 160, 80);                             // five rows down
  run(300);                                            shot("regions_0_radio_menu");
  tap(160, 42 + 4 * 28 + 14); run(300);                shot("regions_1_scope_menu");
  tap(160, 42 + 2 * 28 + 14); run(13000);              shot("regions_2_asked");
  tap(160, 42 + 28 + 14); run(400);                    shot("regions_3_picked");
  clearTo(base);
  // Per channel, from its chat as in the app: its title shows the region; tapping
  // the title opens Set Region Scope.
  regions::setForChannel(g_node->channels[2].channel.secret, "wa");
  app::openThreadForChannel(2); run(300);              shot("regions_4_channel_header");
  tap(260, 18 + 12); run(300);                         shot("regions_5_channel_scope");
  tap(160, 42 + 28 + 14); run(400);                    shot("regions_6_cleared");
  clearTo(base);
  regions::setForChannel(g_node->channels[2].channel.secret, "");
  regions::setDefault("");
  clearTo(base);

  // First-start setup, all three steps, keeping what's there each time.
  startSetup(); run(300);                              shot("setup_1_region");
  tap(160, 42 + 14); run(300);                         shot("setup_2_zone");
  tap(160, 42 + 14); run(300);                         shot("setup_3_units");
  clearTo(base);

  // Tools' text pages at this width: signal, then device info.
  app::openTools(); run(300);
  drag(160, 220, 160, 80); run(200);                   // five rows down
  tap(160, 42 + 3 * 28 + 14); run(600);                shot("text_signal");
  clearTo(base);
  app::openTools(); run(300);
  drag(160, 220, 160, 80); drag(160, 220, 160, 80); run(200);
  tap(160, 42 + 2 * 28 + 14); run(600);                shot("text_device");
  clearTo(base);
#endif
  return 0;
}
