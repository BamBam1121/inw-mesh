// "squatch_sim OUT draws": Nav::draw() itself, with everything the loop does to it: wheel,
// keys, notices coming and going. Whatever way a picture was made (whole, a few rows of it,
// moved along), the panel must show, to the pixel, what a whole picture of that moment is.
// Prints what each kind of step costs: rows sent, and the time next to a whole picture's here.
#include <chrono>
#include <thread>
#include <map>
#include <algorithm>
#include <memory>
#include <functional>
namespace draws {
static int s_bad = 0, s_seen = 0;
static long s_sent = 0; static double s_us = 0; static int s_n = 0;
static double usNow() { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// The picture as it would be made whole now, colours and all; Nav is left as it was.
static void whole(std::vector<uint16_t>& out) {
  Canvas& g = nav._canvas;
  const size_t n = (size_t)L::W * L::H;
  std::vector<uint16_t> keep((uint16_t*)g.getBuffer(), (uint16_t*)g.getBuffer() + n);
  const bool w = nav._whole, d = nav.top()->dirty, k0 = nav._kept[0], k1 = nav._kept[1];
  int32_t cx, cy, cw, ch;
  g.getClipRect(&cx, &cy, &cw, &ch);         // one left behind by a screen is part of what is tested
  g.clearClipRect();
  nav.compose(false);
  g.clearClipRect(); nav.drawOverlays(g);
  g.setClipRect(cx, cy, cw, ch);
  nav._whole = w; nav._kept[0] = k0; nav._kept[1] = k1; nav.top()->dirty = d;
  out.assign((uint16_t*)g.getBuffer(), (uint16_t*)g.getBuffer() + n);
  memcpy(g.getBuffer(), keep.data(), n * 2);
  if (nav._sentFlows) flow::bake(out.data(), L::W, L::H);
}
static void save(const uint16_t* px, const char* name) {
  static Canvas c; if (!c.width()) { c.setColorDepth(16); c.createSprite(L::W, L::H); }
  memcpy(c.getBuffer(), px, (size_t)L::W * L::H * 2); savePPM(c, name);
}
static void frame(const char* what, uint32_t ms = 18) {
  sim::advance(ms);
  nav.tick();
  display.sim.sent = 0;
  const double t0 = usNow();
  for (int i = 0; i < 3 && (i == 0 || nav.top()->dirty); i++) nav.draw();
  s_us += usNow() - t0; s_sent += display.sim.sent / L::W; if (display.sim.sent) s_n++;
  if (fx::active()) return;                  // sparks go by chance: no two pictures of them are the same
  std::vector<uint16_t> want;
  whole(want);
  s_seen++;
  int y0 = -1, y1 = 0, n = 0;
  for (int i = 0; i < L::W * L::H; i++) if (want[i] != display.sim.px[i]) { if (y0 < 0) y0 = i / L::W; y1 = i / L::W; n++; }
  if (!n) return;
  static std::map<std::string, int> told;
  if (!told[what]++) {
    printf("FAIL  %s: %d pixels of the panel differ, rows %d to %d\n", what, n, y0, y1);
    save(want.data(), "want"); save(display.sim.px, "got");
    char f[48]; snprintf(f, sizeof(f), "want_%d", s_bad); save(want.data(), f);
    snprintf(f, sizeof(f), "got_%d", s_bad); save(display.sim.px, f);
    s_bad++;
  }
  // Told once: go on from a right picture.
  nav.top()->dirty = true; nav._statusDirty = true; nav.draw();
}
static void frames(const char* what, int n, uint32_t ms = 18) { while (n--) frame(what, ms); }
// What `n` frames of something cost, against a whole picture each.
static void cost(const char* what, std::function<void()> f) {
  s_us = 0; s_sent = 0; s_n = 0; f();
  const double us = s_n ? s_us / s_n : 0; const long rows = s_n ? s_sent / s_n : 0;
  double w = 0;
  for (int i = 0; i < 20; i++) { nav.top()->dirty = true; nav._statusDirty = true; const double t0 = usNow(); nav.draw(); w += usNow() - t0; }
  w /= 20;
  printf("cost  %-28s %3d pictures, %3ld rows sent, %5.0f us here; a whole one %5.0f us (%2.0f%%)\n", what, s_n, rows, us, w, w ? us * 100 / w : 0);
}
static void pic(const char* name) { save(display.sim.px, name); }

// The thread to scroll in: long and short ones, both ways, a mention, an emoji.
static void longThread() {
  const ConvKey k = ConvKey::channel(g_node->channels[1].channel.secret);
  static const char* T[] = {"ok", "Copy that, heading over now", "The repeater on Browne Mountain went quiet around noon; I will drive up on Saturday with a new battery and the long ladder, who is in?",
    "Snow \xF0\x9F\x91\x8D", "Nice", "What was the frequency of the Silver Valley room again, and is it on the hill or down in town?", "73"};
  for (int i = 0; i < 60; i++) {
    const bool out = i % 4 == 2;
    history.add(k, out ? HF_OUT : i % 9 == 1 ? HF_MENTION : 0, out ? (i % 8 == 2 ? ST_FAILED : ST_SENT) : ST_RECV, out ? NODE_NAME : i % 3 ? "Ridge Runner" : "Pine Marten", T[i % 7], sim::epoch - 5000 + i * 60, i % 5, 20);
  }
}
}  // namespace draws

// The pager's own backlight.h, on a pin that is written down: what the light does over time.
namespace real {
static uint32_t us = 0; static int pin = 1; static uint32_t lowAt = 0; static int dark = 0;
static int chip = 0; static uint32_t lit[17] = {}, since = 0;      // the step the chip itself is at, and how long it was at each
static uint32_t micros() { return us; }
static uint32_t millis() { return us / 1000; }
static void delayMicroseconds(uint32_t n) { us += n; }
static void pinMode(uint8_t, uint8_t) {}
static void digitalWrite(uint8_t, uint8_t v) {
  if (!v && pin) lowAt = us;
  if (v && !pin && us - lowAt > 2500) dark++;            // long enough that the chip went off
  if (v && !pin) { lit[chip] += us - since; since = us; chip = !chip || us - lowAt > 2500 ? 16 : chip > 1 ? chip - 1 : 16; }
  pin = v;
}
#ifndef portMUX_TYPE
#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#endif
#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(x)
#define portEXIT_CRITICAL(x)
#include "backlight_real.h"
}
#include "clip.h"
#include <atomic>
#include <mutex>
// a real lock for the threads that stand in for the two cores
static std::recursive_mutex g_mux;
#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(x) g_mux.lock()
#define portEXIT_CRITICAL(x) g_mux.unlock()
#include "wifiswitch.h"
#include "wheel_press.h"
#include "hold_erase.h"
namespace app { extern int g_simPress, g_simAsked; }
void openTerminalFor(const uint8_t* pub);
static int inputMain() {
  std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(3)); printf("FAIL  hung\nFAILED\n"); fflush(stdout); _Exit(3); }).detach();
  int bad = 0;
  auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); bad += !c; };
  auto fade = [&](int from, int to, int ms) {
    real::Backlight b; b.begin(1); b.setNow(from); real::dark = 0; b.fadeTo(to, ms);
    for (int i = 0; i < 400; i++) { real::us += 5000; b.tick(); }
    if (b.level() != to) real::dark = 99;
    return real::dark;
  };
  ok(fade(12, 3, 600) == 0, "light: dimming never goes through off");
  ok(fade(2, 14, 250) <= 1, "light: coming up goes through off once at the most");
  ok(fade(16, 12, 250) == 0, "light: at the start, from full to the owner's level");
  ok(fade(0, 12, 250) <= 1, "light: on from dark in one step");
  bool right = true; uint32_t bright = 0;
  for (int level = 1; level <= 16; level++) for (int was : {0, 1}) {      // the start: the pin low, or high from before
    real::us += 9000; real::pin = was; real::chip = was ? 9 : 0; real::lowAt = real::us - 5000; real::since = real::us; memset(real::lit, 0, sizeof(real::lit));
    real::Backlight b; b.begin(1, level);
    right &= real::chip == level && b.level() == level;
    uint32_t over = 0; for (int i = level + 1; i <= 16; i++) if (i != 9) over += real::lit[i];
    bright = max(bright, over);
  }
  ok(right, "light: the start is lit at the level that is set, each of the sixteen");
  ok(bright < 200, "light: and brighter for less than a fifth of a thousandth on the way there");

  app::g_simFlow = true; populateHistory(); nav.push(makeHomeView());
  {   // what an animation of the whole screen took, for the slow log: all of it, and once
    nav.compose(); Canvas& c = nav.canvas(); bool right = true, any = false;
    std::atomic<bool> run{true}; std::thread clock([&] { while (run) { sim::advance(1); std::this_thread::sleep_for(std::chrono::microseconds(200)); } });      // it plays by the clock
    for (int k = 1; k <= (int)fx::Trans::Sleep; k++) { const uint32_t t0 = millis(), p0 = fx::played(); fx::transition((fx::Trans)k, c, c); const uint32_t took = millis() - t0; any |= took > 100; const int off = (int)(fx::played() - p0) - (int)took; right &= abs(off) < 25; if (abs(off) >= 25) printf("      %d: %d ms off of %d\n", k, off, (int)took); }
    run = false; clock.join();
    ok(right && any, "an animation's time is counted once, whichever it is");
  }
  // The wheel as main.cpp's loop has it.
  WheelPress w;
  auto pass = [&](int detents, bool press, bool held) {
    if (w.waiting()) detents = 0;
    switch (w.tick(held, false)) { case WheelPress::PRESS: nav.press(); break; case WheelPress::HOLD: nav.top()->hold(); break; default: break; }
    if (detents) nav.rotate(detents);
    if (press) { if (nav.top()->holds()) w.down(nav.top()); else nav.press(); }
    sim::advance(20);
  };
  extern ConvKey g_openConv;
  auto opened = [&](int turn) {
    app::openChats(); pass(1, false, false); pass(0, true, true); pass(turn, false, true); pass(0, false, false);
    const ConvKey k = g_openConv; while (nav.depth() > 1) nav.pop(); return k;
  };
  const ConvKey a = opened(0);
  ok(a.type && opened(1) == a && opened(-1) == a, "a press that turns the wheel a little opens the chat it was made on");
  app::openChats(); const int d = nav.depth(); pass(0, true, true); for (int i = 0; i < 30; i++) pass(0, false, true);
  ok(nav.depth() == d + 1, "held: its menu, once"); while (nav.depth() > 1) nav.pop();

  // The console: the wheel held puts in what was copied, once, however long, and runs nothing;
  // a press then runs it. With nothing copied it is only a press.
  {
    uint8_t pub[32]; memcpy(pub, g_node->contacts[0].id.pub_key, 32);
    clip::text() = ""; openTerminalFor(pub);
    auto cmd = [&] { int n; return String(nav.top()->typed(n) ? nav.top()->typed(n) : ""); };
    const int d = nav.depth(), said = g_node->cliCount;
    ok(!nav.top()->holds(), "console, nothing copied: a held wheel is a press"); 
    clip::text() = "set name Ridge\n"; nav.key('>');  nav.backspace();
    pass(0, true, true); for (int i = 0; i < 60; i++) pass(i % 20 == 5, false, true); pass(0, false, false);
    ok(cmd() == "set name Ridge" && nav.depth() == d, "console: the wheel held pastes one line, once, though it turned a little");
    ok(g_node->cliCount == said, "and does not send it");
    pass(0, true, true); for (int i = 0; i < 30; i++) pass(0, false, true); pass(0, false, false);
    ok(cmd() == "set name Ridgeset name Ridge", "held again: again");
    clip::text() = "0123456789012345678901234567890123456789"; pass(0, true, true); for (int i = 0; i < 30; i++) pass(0, false, true); pass(0, false, false);
    ok(cmd() == "set name Ridgeset name Ridge", "too long for a command: none of it");
    pass(0, true, true); pass(0, false, false);
    ok(!cmd().length() && nav.depth() == d, "a short press runs what is in the box");
    clip::text() = ""; nav.pop();
  }

  // The Wi-Fi switch: pressed again and again while the radio starts and stops.
  {
    WifiSwitch s; std::atomic<int> two{0}, most{0}, runs{0}; std::atomic<bool> radio{false};
    auto spin = [](int most) { static std::atomic<uint32_t> r{1}; const int us = (r = r * 1103515245u + 12345u) / 65536 % most; const auto t = std::chrono::steady_clock::now() + std::chrono::microseconds(us); while (std::chrono::steady_clock::now() < t) std::this_thread::yield(); };
    auto slow = [&](bool up) { const int n = ++two; if (n > most) most = n; spin(300); radio = up; --two; runs++; };
    int wrong = 0, tasks = 0;
    for (int round = 0; round < 3000; round++) {
      bool want = false;
      for (int k = 0, n = 1 + rand() % 6; k < n; k++) {
        want = !s.on();
        if (s.set(want)) { tasks++; std::thread([&] { s.work([&] { slow(true); }, [&] { slow(false); }); }).detach(); }
        spin(400);
      }
      while (s.busy()) std::this_thread::yield();
      if (radio != want || s.on() != want) wrong++;
    }
    printf("      %d tasks, the radio started or stopped %d times\n", tasks, (int)runs);
    ok(!wrong, "wi-fi switched off and on while it starts: the radio ends as last asked");
    ok(most == 1, "and never two at it at once");
  }

  // Backspace held.
  app::openThreadForChannel(1);
  for (const char* k = "a draft here"; *k; k++) nav.key(*k);
  auto text = [&] { int n; return String(nav.top()->typed(n) ? nav.top()->typed(n) : ""); };
  HoldErase h;
  auto held = [&](int ms) { h.pressed(nav.top()); nav.backspace(); for (int i = 0; i < ms / 20; i++) { sim::advance(20); h.tick(true); } h.tick(false); };
  nav.rotate(-1); held(1200);
  ok(text() == "a draft here", "backspace held on a picked message lets go of it and leaves the draft");
  held(700); ok(text().length() < 11 && text().length() > 3, "held on the draft it erases that");
  held(4000); ok(!text().length() && nav.depth() == 2, "to nothing, and the chat stays open");
  // A press while a screen change plays: over at that frame, on the finished picture.
  {
    display.setRotation(0); display.clearClipRect();
    static Canvas from, to;
    for (Canvas* c : {&from, &to}) { c->setColorDepth(16); c->createSprite(L::W, L::H); }
    int late = 0, wrong = 0, whole = 0;
    for (int th = 0; th < 6; th++) {
      ui_settings.themeId = th; app::applyTheme();
      from.fillScreen(theme.panel); from.fillCircle(100, 100, 60, theme.green); to.fillScreen(theme.bg); to.fillCircle(300, 120, 70, theme.txt);
      for (fx::Trans k : {fx::Trans::Forward, fx::Trans::Back, fx::Trans::Unlock, fx::Trans::Lock}) {
        for (int at : {-1, 3}) {
          app::g_simPress = at;
          fx::transition(k, from, to);
          if (at > 0 && app::g_simAsked > at) late++;
          if (at < 0 && app::g_simAsked > 5) whole++;
          if (memcmp(display.sim.px, to.getBuffer(), (size_t)L::W * L::H * 2)) { wrong++; printf("      theme %d, change %d, press at %d\n", th, (int)k, at); }
        }
      }
    }
    app::g_simPress = -1;
    ok(whole >= 20, "screen changes play on their own when nothing is pressed");
    ok(!late, "a press ends one at the next frame"); ok(!wrong, "and either way the new screen is what is left");
  }
  nav.compose(); savePPM(nav.canvas(), "input");              // (the script that runs this fetches pictures)
  printf(bad ? "FAILED\n" : "ALL PASS\n");
  return bad;
}

void gamesPlayed(std::function<void(const char*, bool)> frame, std::function<void(const char*)> pic, int theme);   // games_demo.cpp
static int partsMain() {
  using namespace draws;
  app::g_simFlow = true; app::g_simNow = app::now();
  display.setRotation(0); display.clearClipRect();
  populateHistory(); nav.push(makeHomeView());
  srand(5);
  // His limbs (mascot.h wedge): LovyanGFX's own to the pixel, and nothing outside the clip.
  {
    Canvas lib, own; lib.setColorDepth(16); own.setColorDepth(16); lib.createSprite(120, 100); own.createSprite(120, 100);
    int odd = 0, out = 0;
    for (int i = 0; i < 20000; i++) {
      auto noise = [&](Canvas& c) { srand(i); for (int k = 0; k < 120 * 100; k += 1) ((uint16_t*)c.getBuffer())[k] = rand() * 7; };
      if (i % 50 == 0) { noise(lib); noise(own); }
      const int ax = rand() % 140 - 10, ay = rand() % 120 - 10, bx = rand() % 8 ? ax + rand() % 60 - 30 : ax, by = rand() % 8 ? ay + rand() % 60 - 30 : ay;
      const float ar = rand() % 80 / 10.0f, br = rand() % 3 ? ar : rand() % 80 / 10.0f; const uint16_t c = rand() * 5;
      lib.drawWedgeLine(ax, ay, bx, by, ar, br, c); mascot::wedge(own, ax, ay, bx, by, ar, br, c);
      // (A shade of difference is allowed: another order of sums. So is the last column and row of
      // one that begins at the very edge, which LovyanGFX leaves out.)
      const uint16_t *p = (uint16_t*)lib.getBuffer(), *q = (uint16_t*)own.getBuffer(); bool far = false;
      const bool edge = min(ax - ar, bx - br) < 1 || min(ay - ar, by - br) < 1;
      for (int k = 0; k < 12000 && !edge; k++) if (p[k] != q[k]) {
        const uint16_t u = p[k] << 8 | p[k] >> 8, v = q[k] << 8 | q[k] >> 8;
        far |= abs((u >> 11) - (v >> 11)) > 1 || abs(((u >> 5) & 63) - ((v >> 5) & 63)) > 1 || abs((u & 31) - (v & 31)) > 1;
      }
      odd += far; memcpy(lib.getBuffer(), own.getBuffer(), 120 * 100 * 2);
      if (i % 4) continue;
      // The same in pieces: what is left of a line and what is right of it, each once.
      const int cut = 1 + rand() % 118; const uint16_t col = rand() * 3;
      lib.setClipRect(0, 0, cut, 100); mascot::wedge(lib, ax, ay, bx, by, br, ar, col);
      lib.setClipRect(cut, 0, 120 - cut, 100); mascot::wedge(lib, ax, ay, bx, by, br, ar, col); lib.clearClipRect();
      mascot::wedge(own, ax, ay, bx, by, br, ar, col);
      if (memcmp(lib.getBuffer(), own.getBuffer(), 120 * 100 * 2)) { out++; memcpy(own.getBuffer(), lib.getBuffer(), 120 * 100 * 2); }
    }
    printf("%s  20000 limbs as LovyanGFX draws them: %d not, %d in pieces not\n", odd > 3 || out ? "FAIL" : "pass", odd, out);
    s_bad += odd > 3 || out;
  }
  std::map<std::string, std::vector<double>> sent;
  for (int t = 0; t < 12; t++) {                              // each theme twice, never the same games
    srand(5 + t);
    ui_settings.themeId = t % 6; app::applyTheme();
    gamesPlayed([&](const char* w, bool cost) { frame(w); if (cost) sent[w].push_back(100.0 * display.sim.sent / (L::W * L::H)); }, pic, t % 6);
  }
  for (auto& e : sent) {
    auto& v = e.second; double sum = 0; for (double x : v) sum += x;
    const size_t still = std::count(v.begin(), v.end(), 0.0);
    std::sort(v.begin(), v.end());
    printf("cost  %-8s %5d pictures, %4d with nothing sent; of a whole one %5.1f%% on average, half under %5.1f%%, 1 in 20 over %5.1f%%, most %5.1f%%\n", e.first.c_str(), (int)v.size(), (int)still,
           sum / max<size_t>(v.size() - still, 1), v[still + (v.size() - still) / 2], v[v.size() * 95 / 100], v.back());
  }
  printf("%d pictures looked at\n%s\n", s_seen, s_bad ? "FAILED" : "ALL PASS");
  return s_bad;
}

void openTerminalFor(const uint8_t* pub);
static int drawsMain(int argc, char** argv) {
  using namespace draws;
  app::g_simFlow = true; app::g_simNow = app::now();
  display.setRotation(0); display.clearClipRect();
  populateHistory(); longThread();
  nav.push(makeHomeView());
  char n[40];
  for (int t = 0; t < 7; t++) {                               // the last: the first again on a plain background
    const bool say = t == 0 || t == 6;
    if (t == 6) printf("--- the flowing background off\n");
    flow::setEnabled(t != 6);
    ui_settings.themeId = t % 6; app::applyTheme();
    auto open = [&](std::function<void()> f) { f(); nav.cancelTransition(); nav.top()->dirty = true; frames("opened", 12); };
    auto close = [&] { while (nav.depth() > 1) nav.pop(); nav.cancelTransition(); nav.top()->dirty = true; frames("closed", 3); };

    // The buttons whose words are in the background's colour: none of it may shine through.
    // (Asked of the picture before the colours go in: a pixel of exactly the background there.)
    auto holes = [&](int x, int y, int w, int h, const char* what) {
      const uint16_t* c = (const uint16_t*)nav._canvas.getBuffer(); const uint16_t bg = (uint16_t)(theme.bg << 8 | theme.bg >> 8);
      int k = 0; for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) k += c[j * L::W + i] == bg;
      if (k) { printf("FAIL  %s: %d pixels of the letters are holes for the background (theme %d)\n", what, k, t); s_bad++; }
    };
    open([] { confirm("Clear chat?", "messages with this contact are removed from this device", [] {}); });
    if (say) cost("yes chosen", [] { nav.rotate(1); frames("yes chosen", 14); nav.rotate(1); frames("no again", 14); });
    nav.rotate(1); frames("yes chosen", 14); snprintf(n, sizeof(n), "confirm_%d", t); pic(n);
    { auto* c = (ConfirmView*)nav.top(); holes(c->_x + c->_w / 2 + 20, c->_by + 3, 90, 20, "Yes button"); }
    nav.rotate(1); frames("no chosen", 14); close();
    open([] { app::openContacts(); }); nav.rotate(-1); nav.rotate(-1); frames("contacts, sort", 14); holes(18, L::BODY_Y + 5, 60, 16, "contacts' show button"); close();

    // The bar alone: a message in another chat while a page is open.
    open([] { app::openSettings(); });
    auto bar = [&] { for (int i = 0; i < 4; i++) { history.add(ConvKey::channel(g_node->channels[2].channel.secret), 0, ST_RECV, "Trailhead", "one more", sim::epoch, 1, 20); nav.statusChanged(); frames("the bar", 16); if (i == 1) { nav.banner("Trailhead", "one more", 300); } } };
    if (say) cost("the bar", bar); else bar();
    close();

    // Notices over a menu: a toast alone, a banner while a value rolls, one after the other.
    open([] { app::openSettings(); });
    auto toast = [&] { nav.toast("copied: message", 600); frames("toast over settings", 60); };
    if (say) cost("toast in and out", toast); else toast();
    nav.toast("copied", 500); frames("toast, wheel", 6); nav.rotate(1); frames("toast, wheel", 6); nav.rotate(1); frames("toast, wheel", 40);
    close();
    static int v; v = 98;
    open([] { auto* m = new MenuView("test"); m->adjust("a number", [] { return String(v) + " %"; }, [](int d) { v += d; }); for (int i = 0; i < 14; i++) m->action("a row of it", [] {}); nav.push(m); });
    nav.press(); frames("number taken", 4);
    nav.banner("Ridge Runner", "Anyone copy from the north side of the lake?", 900);
    for (int i = 0; i < 12; i++) { nav.rotate(i % 5 ? -1 : 1); frames("number stepped under a banner", 4); if (i == 5) { snprintf(n, sizeof(n), "banner_%d", t); pic(n); } }
    frames("number stepped under a banner", 30);
    nav.press(); nav.rotate(1); frames("menu", 20); close();

    // Writing, and the wheel through a long chat.
    for (int mode = 0; mode < 4; mode++) {                    // bubbles, lines, bigger, biggest
      ui_settings.compactChat = mode == 1; ui_settings.chatText = mode > 1 ? mode - 1 : 0;
      snprintf(n, sizeof(n), "chat %d: ", mode); const std::string w = n;
      open([] { app::openThreadForChannel(1); });
      { int k; while (nav.top()->typed(k) && *nav.top()->typed(k)) nav.backspace(); }        // half written the last time
      frames((w + "caret").c_str(), 70);
      auto typing = [&] { for (const char* k = "hello there, a line that is longer than the box is wide, so that it has to move along in it"; *k; k++) { nav.key(*k); frame((w + "typing").c_str()); } };
      auto up = [&] { for (int i = 0; i < 40; i++) { nav.rotate(-1); frame((w + "wheel up").c_str()); } };
      auto down = [&] { for (int i = 0; i < 40; i++) { nav.rotate(1); frame((w + "wheel down").c_str()); } };
      if (say) { cost((w + "typing").c_str(), typing); cost((w + "wheel up").c_str(), up); snprintf(n, sizeof(n), "scrolled_%d", mode); pic(n); cost((w + "wheel down").c_str(), down); }
      else { typing(); up(); if (!mode) { snprintf(n, sizeof(n), "thread_%d", t); pic(n); } down(); }
      for (int i = 0; i < 12; i++) nav.backspace(), frame((w + "erasing").c_str());
      nav.top()->moveCursor(-5, false); frames((w + "cursor").c_str(), 3); nav.key('x'); frame((w + "cursor").c_str());
      for (int d : {-1, -3, 2, -8, 5, -30, 12, -50, 3, -3, 100, -2, 1, -1, 1, 1, -1}) { nav.rotate(d); frame((w + "wheel, several at once").c_str()); }
      nav.rotate(-1); frame((w + "").c_str()); nav.key('y'); frames((w + "typed from a message").c_str(), 3);
      nav.rotate(-1); frame((w + "").c_str()); nav.backspace(); frames((w + "back from a message").c_str(), 3);
      {   // one arriving: it decrypts, its bubble alone; while typing, scrolled up, and scrolled in the middle of it
        const ConvKey k = ConvKey::channel(g_node->channels[1].channel.secret);
        auto come = [&](const char* s) { history.add(k, 0, ST_RECV, "Trailhead", s, app::now(), 1, 20); };
        while (nav.top()->typed(*std::make_unique<int>()) == nullptr) nav.backspace();
        if (say) cost((w + "decrypting").c_str(), [&] { come("Heading up now, back by ten, take chains and something warm to drink for all of us"); frames((w + "decrypting").c_str(), 44); });
        come("illi ill, till it's lit"); for (int i = 0; i < 20; i++) { if (i % 4 == 1) nav.key('i'); frame((w + "decrypting, typing").c_str()); }
        for (int i = 0; i < 5; i++) nav.backspace();
        come("ok"); frames((w + "decrypting").c_str(), 6); nav.rotate(-1); frames((w + "decrypting, wheel").c_str(), 6); nav.rotate(-1); frames((w + "decrypting, wheel").c_str(), 40);
        come("Snow on the pass"); frames((w + "one comes, scrolled up").c_str(), 50); nav.rotate(9); frames((w + "one comes, scrolled up").c_str(), 4);
      }
      close();
      for (int go = 0; go < 5; go++) {   // more new ones than fit, over two days: it opens at the first, and is read on from there
        const ConvKey k = ConvKey::channel(g_node->channels[1].channel.secret);
        for (int i = 0; i < 14; i++) history.add(k, i == 9 ? HF_MENTION : 0, ST_RECV, i % 3 ? "Trailhead" : "Ridge Runner", i % 4 ? "Snow on the pass" : "Heading up now, back by ten, take chains and something warm to drink for all of us", sim::epoch - (i < 6 ? 90000 : 60), 1, 20);
        open([] { app::openThreadForChannel(1); });
        const std::string what = w + "opened at the first unread";
        { int k; while (nav.top()->typed(k) && *nav.top()->typed(k)) nav.backspace(); }
        frames(what.c_str(), 40);
        if (!go) { snprintf(n, sizeof(n), "unread_%d_%d", t, mode); pic(n); }
        if (go == 1) { nav.key('a'); nav.key('b'); frames(what.c_str(), 3); nav.backspace(); frames(what.c_str(), 3); }
        if (go == 2) { history.add(k, 0, ST_RECV, "Trailhead", "one more under all that", sim::epoch, 1, 20); frames(what.c_str(), 50); }
        if (go == 3) { nav.rotate(-1); frames(what.c_str(), 3); nav.rotate(-2); frames(what.c_str(), 3); nav.rotate(1); frames(what.c_str(), 3); }
        if (go == 4) { nav.rotate(3); frames(what.c_str(), 3); nav.backspace(); frames(what.c_str(), 3); }
        for (int i = 0; i < 18; i++) { nav.rotate(1); frame(what.c_str()); }
        frames(what.c_str(), 3);
        if (go < 4) close();
      }
      nav.toast("copied", 700); frames((w + "toast").c_str(), 3); nav.rotate(-1); frames((w + "toast, wheel").c_str(), 5); nav.key('z'); frames((w + "toast, typing").c_str(), 60);
      nav.banner("Pine Marten", "Copy", 700); frames((w + "banner").c_str(), 20); nav.rotate(-2); frames((w + "banner, wheel").c_str(), 40);
      close();
    }
    ui_settings.compactChat = false; ui_settings.chatText = 0;

    // The signs no key has: one lit, then the next.
    open([] { openSigns([](char) {}); });
    auto signs = [&] { for (int d : {1, 1, 1, 1, 1, 1, 1, 1, -1, 9, -17, 3, 31, 2}) { nav.rotate(d); frame("signs"); } for (const char* k = "wasdssddwwa"; *k; k++) { nav.key(*k); frame("signs"); } };
    if (say) cost("signs", signs); else signs();
    snprintf(n, sizeof(n), "signs_%d", t); pic(n); close();

    // A name being typed; a password.
    open([] { nav.push(new PromptView("Join channel", "hashtag channel name", "#", 30, [](const String&) {})); });
    auto name = [&] { for (const char* k = "spokane-hikers-and-friends"; *k; k++) { nav.key(*k); frame("name typed"); } };
    if (say) cost("name typed", name); else name();
    nav.top()->moveCursor(-6, false); frames("name, cursor", 40); nav.key('q'); frames("name, cursor", 3); nav.backspace(); frames("name, cursor", 3);
    snprintf(n, sizeof(n), "prompt_%d", t); pic(n);
    close();
    open([] { prompt("Log in", "password (blank for guest)", "", 15, [](const String&) {}, true); });
    for (const char* k = "hunter2"; *k; k++) { nav.key(*k); frames("password", 4); }
    frames("password", 60); nav.rotate(1); frames("password shown", 4); close();

    // A repeater's console; the map with nothing to show; what a held chat offers.
    open([] { openTerminalFor(g_node->contacts[0].id.pub_key); });
    auto cmd = [&] { for (const char* k = "get flood.max and a lot more than fits in the line it has"; *k; k++) { nav.key(*k); frame("command typed"); } };
    if (say) cost("command typed", cmd); else cmd();
    for (int i = 0; i < 8; i++) { nav.backspace(); frame("command erased"); }
    frames("command", 40); snprintf(n, sizeof(n), "console_%d", t); pic(n); close();
    ui_settings.tileFetch = t & 1; // (each picture of the map looks for one more tile, the test's own too: compared once they are all looked for)
    app::openMap(); nav.cancelTransition(); for (int i = 0; i < 12; i++) { sim::advance(20); nav.tick(); nav.top()->dirty = true; nav.draw(); }
    frames("map", 8, 300); snprintf(n, sizeof(n), "map_%d", t); pic(n); close();
    open([] { app::openChats(); }); open([] { nav.top()->hold(); }); snprintf(n, sizeof(n), "chatmenu_%d", t); pic(n); close();

    // The emoji grid, the settings' tiles.
    open([] { app::openThreadForChannel(1); }); open([] { nav.press(); });
    auto emoji = [&] { for (int d : {1, 1, 1, 1, 8, 1, -1, 3, 5, 14, 11, -11, -30, 60, 1, 1, 1, -300, 2}) { nav.rotate(d); frames("emoji", 12); } };
    if (say) cost("emoji grid", emoji); else emoji();
    snprintf(n, sizeof(n), "emoji_%d", t); pic(n);
    close();
    open([] { app::openSettings(); });
    auto tiles = [&] { for (int d : {1, 1, 1, 1, 1, 1, 1, -1, -3, 5, 9, -2, 4}) { nav.rotate(d); frames("settings' tiles", 6); } };
    if (say) cost("settings' tiles", tiles); else tiles();
    snprintf(n, sizeof(n), "tiles_%d", t); pic(n);
    close();

    // Messages, with one coming in.
    open([] { app::openChats(); });
    for (int i = 0; i < 6; i++) {
      history.add(ConvKey::channel(g_node->channels[i % 3].channel.secret), 0, ST_RECV, "Trailhead", "one more", sim::epoch, 1, 20);
      frames("a message comes in", 5);
      if (t == 3 || t == 0) { snprintf(n, sizeof(n), "pop_%d_%d", t, i); pic(n); }
      nav.rotate(1); frames("a message comes in", 12);
    }
    close();
  }
  printf("%d pictures looked at\n%s\n", s_seen, s_bad ? "FAILED" : "ALL PASS");
  return s_bad;
}
