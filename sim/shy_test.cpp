// Camera Shy (src/camerashy.cpp) tried out:
//   sim/run_on_laptop.sh [--tdeck] shy            the rules, the places, the controls, the time a picture takes
//   sim/run_on_laptop.sh [--tdeck] shypics [T]    pictures of every place, in theme T
#include <stdio.h>
#include <time.h>
#include <math.h>
#include <string>
#include <chrono>
#define openCameraShy openCameraShyTest
#include "shy_bot.h"
#include "settings.h"
#include "Wire.h"
#include "sim.h"

#ifdef SIM_PAGER
// The pager's own keyboard.h, on a key controller that is written down here.
namespace realkb {
struct TwoWire {
  std::vector<uint8_t> fifo; uint8_t reg = 0; int left = 0;
  void beginTransmission(uint8_t) { left = 0; }
  void write(uint8_t v) { if (!left++) reg = v; }
  int endTransmission(bool = true) { return 0; }
  int requestFrom(uint8_t, uint8_t n) { return n; }
  int read() {
    if (reg == 0x03) return min<int>(fifo.size(), 10);
    if (reg != 0x04 || fifo.empty()) return 0;
    const int v = fifo[0]; fifo.erase(fifo.begin()); return v;
  }
  void key(int index, bool down) { if (fifo.size() < 10) fifo.push_back((index + 1) | (down ? 0x80 : 0)); }
};
static TwoWire Wire;
#define KEY_IDX_ALT R_KEY_IDX_ALT
#undef ADDR_TCA8418_KB
#define ADDR_TCA8418_KB 0x34
#include "keyboard_real.h"
}
#endif

typedef void (*Shot)(const char*);
static const clock_t s_began = clock();
static bool late() { return clock() - s_began > 150 * CLOCKS_PER_SEC; }      // nothing is left running on the laptop

int shyPics(Shot shot, int theme) {
  ui_settings.themeId = theme; app::applyTheme();
  char n[48];
  auto* g = new ShyGame();
  nav.push(g); nav.cancelTransition();
  g->_state = GameView::READY; sim::advance(50);
  while (!g->painted(1000000)) {}
  shot("start");
  g->press();
  // The figures, all on one sheet, on the plain background.
  {
    Canvas& c = nav.canvas();
    extern void savePicture(const char*);
    g->_since = 5000; g->mix();
    for (int page = 0; page < 2; page++) {
      c.fillScreen(nav.theme().line);
      for (int i = 0; i < 20; i++) if (page * 15 + i < PICS) g->stamp((uint16_t*)c.getBuffer() + TOP * W, 0, VH, g->_m->pic[page * 15 + i], (i % 5) * 64, (i / 5) * 64 , 64);
      snprintf(n, sizeof(n), "sheet_%d", page); savePicture(n);
    }
  }
  ShyPlayer p; p.greedy = true;
  for (int l = 1; l <= N_PLACES + 4; l++) {
    g->enter(l, 77 + l); g->_hearts = 4; g->_cones = 12; g->arrive(); g->_state = GameView::PLAY; while (!g->painted(1000000)) {}
    int kept = 0;
    for (int i = 0; i < 1500 && kept < 5 && !late(); i++) {
      sim::advance(33); dimmer.note(); p.play(*g); g->step(33);
      if (g->_level != l || g->_state != GameView::PLAY) break;
      // A picture where there is something to see: someone near, or every so often.
      bool near = false;
      for (int k = 0; k < g->_foes; k++) { const auto& e = g->_m->foe[k]; near |= e.state < ShyGame::GONE && hypotf(e.x - g->_x, e.y - g->_y) < 3.2f && fabsf(ShyPlayer::off(*g, e.x, e.y)) < 0.4f; }
      if (i == 30 || (i > 60 && i % (near ? 24 : 150) == 0)) { snprintf(n, sizeof(n), "p%02d_%d", l, kept++); shot(n); }
    }
    if (l == 3 || l == 8) { g->_map = true; snprintf(n, sizeof(n), "map%02d", l); shot(n); g->_map = false; }
  }
  g->enter(1, 1); g->_state = GameView::PLAY; g->_since = 5000; while (!g->painted(1000000)) {}
  // Close up: each of them right in front, in every pose.
  static const char* const WHO[4] = {"tourist", "youngster", "drone", "bear"};
  g->_x = 4.6f; g->_y = 10.5f; g->_a = 0;
  for (int k = 0; k < 4; k++) for (int s = 0; s < 3; s++) {
    g->_foes = 1; g->_m->foe[0] = {6.0f, 10.5f, 6, 10.5f, (uint16_t)(s == 1 ? 390 : 500), 0, (uint8_t)k, 1, (uint8_t)(s == 0 ? ShyGame::HUNT : s == 1 ? ShyGame::AIM : k < 2 ? ShyGame::OFF : ShyGame::OUT), 0};
    g->_msg = nullptr; snprintf(n, sizeof(n), "near_%s_%d", WHO[k], s); shot(n);
  }
  g->_foes = 0; g->_flashAt = millis() - 60; shot("flash"); g->_flashAt = 0;
  g->_toss = 170; shot("throw"); g->_toss = 0;
  g->_half = true; shot("half"); g->_half = false;
  g->_state = GameView::PAUSED; shot("paused");
  nav.pop(); nav.cancelTransition();
  return 0;
}

int shyTest(Shot shot) {
  int bad = 0;
  auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); fflush(stdout); bad += !c; };
  srand(11);
  auto* gp = new ShyGame();
  ShyGame& g = *gp;
  nav.push(gp); nav.cancelTransition();
  dimmer.wake();
  while (!g.painted(1000000)) {}
  auto fresh = [&](int level, uint32_t seed) { g._hearts = 3; g._cones = 10; g._safe = g._toss = 0; g._stickX = g._stickY = 0; g.enter(level, seed); while (!g.painted(1000000)) {} g._state = GameView::PLAY; };

  printf("-- the places   (%.0f s)\n", (float)(clock() - s_began) / CLOCKS_PER_SEC);
  auto sound = [&](int l) {                                 // as the map was written, before it is taken apart
    int starts = 0, outs = 0; bool edge = true, wide = true;
    if (l <= N_PLACES) {
      const Place& p = PLACES[l - 1];
      for (int y = 0; y < p.h; y++) {
        wide &= strlen(p.rows[y]) == p.w;
        for (int x = 0; x < p.w; x++) {
          const char c = p.rows[y][x];
          starts += c && strchr("><^v", c) != nullptr; outs += c == 'X';
          if (!strchr("#%=X.><^vDLkcbptydBmfF", c)) { printf("      place %d: '%c'\n", l, c); wide = false; }
        }
      }
      if (starts != 1 || outs != 1) { printf("      place %d: %d starts, %d ways on\n", l, starts, outs); return false; }
    }
    for (int i = 0; i < g._w; i++) edge &= ShyGame::wallish(g.at(i, 0)) && ShyGame::wallish(g.at(i, g._h - 1));
    for (int i = 0; i < g._h; i++) edge &= ShyGame::wallish(g.at(0, i)) && ShyGame::wallish(g.at(g._w - 1, i));
    return edge && wide;
  };
  // A second telling of it, on the place as it is played: every square he can stand on, with
  // the key and without, and what lies on them.
  auto finish = [&](int l, bool say) {
    const int me = ShyPlayer::cell(g._x, g._y);
    int key = -1, locked = 0;
    for (int i = 0; i < g._things; i++) if (g._m->thing[i].what == 'k') key = g._m->thing[i].y * MAPW + g._m->thing[i].x;
    for (int i = 0; i < g._gates; i++) locked += g.at(g._m->gate[i].x, g._m->gate[i].y) == 'L';
    const auto shutD = ShyPlayer::flood(g, me, false), openD = ShyPlayer::flood(g, me, true);
    const int out = ShyPlayer::way(g);
    auto by = [&](const std::vector<int>& d) { for (int s : {1, -1, MAPW, -MAPW}) if (out + s >= 0 && out + s < MAPW * MAPW && d[out + s] >= 0) return true; return false; };
    bool fine = out >= 0 && by(openD) && (by(shutD) || (key >= 0 && shutD[key] >= 0));
    if (locked && (key < 0 || by(shutD))) { fine = false; if (say) printf("      place %d: the key isn't needed, or isn't there\n", l); }
    for (int i = 0; i < g._things; i++) if (openD[g._m->thing[i].y * MAPW + g._m->thing[i].x] < 0) { fine = false; if (say) printf("      place %d: a '%c' at %d,%d out of reach\n", l, g._m->thing[i].what, g._m->thing[i].x, g._m->thing[i].y); }
    for (int i = 0; i < g._foes; i++) if (g.shut((int)g._m->foe[i].x, (int)g._m->foe[i].y) || hypotf(g._m->foe[i].x - g._x, g._m->foe[i].y - g._y) < 2.5f) { fine = false; if (say) printf("      place %d: somebody in a wall or on top of him\n", l); }
    if (!g.room(g._x, g._y, BODY)) fine = false;
    return fine;
  };
  bool all = true, ways = true;
  for (int l = 1; l <= N_PLACES; l++) { fresh(l, 1); const bool a = sound(l), b = finish(l, true); if (!a || !b) printf("      place %d is wrong\n", l); all &= a; ways &= b; }
  ok(all, "the eight made by hand: closed all round, one start, one way on");
  ok(ways, "and every one can be finished, with everything in it within reach");
  all = ways = true; int most = 0, keys = 0, folk = 0; float longest = 0, total = 0; int fell = 0, shown = 0;
  for (int i = 0; i < 3000 && !late(); i++) {
    const int l = N_PLACES + 1 + i % 60;
    const uint32_t seed = rand() * 7919u + i;
    const auto t0 = std::chrono::steady_clock::now();
    g._level = l; g.makeUp(l, seed);
    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    longest = max(longest, ms); total += ms;
    fresh(l, seed);
    { const bool a = sound(l), b = finish(l, true); all &= a; ways &= b; if ((!a || !b) && shown++ < 5) { printf("      place %d seed %u: %d %d\n", l, (unsigned)g._seed, a, b); for (int y = 0; y < g._h; y++) printf("      %.*s\n", g._w, &g.at(0, y)); } }
    fell += g._w == PLACES[0].w && g._h == PLACES[0].h;
    most = max(most, g._things); folk = max(folk, g._foes); for (int k = 0; k < g._things; k++) keys += g._m->thing[k].what == 'k';
  }
  printf("      3000 made up: %d with a key, up to %d things and %d to meet, %.2f ms each here, the slowest %.1f, %d fell back on a made one\n", keys, most, folk, total / 3000, longest, fell);
  {
    const auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; k < KINDS; k++) for (int i = 0; i < WALLS; i++) for (int s = 0; s < 4; s++) paintWall(g._m->wall[i], k, i, s);
    const auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < PICS; i++) shyart::paint(g._m->pic[i], i);
    printf("      painting: %.2f ms a wall, %.2f ms a figure here\n", std::chrono::duration<float, std::milli>(t1 - t0).count() / KINDS / WALLS, std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t1).count() / PICS);
    g._dressed = -1;
  }
  ok(all && ways, "3000 made-up ones: the same");
  ok(!fell && keys > 1000 && keys < 2900, "none given up on, most of them with a key");

  printf("-- walls   (%.0f s)\n", (float)(clock() - s_began) / CLOCKS_PER_SEC);
  bool out = false, level = true; long steps = 0; float gone = 0;
  for (int run = 0; run < 60 && !late(); run++) {
    fresh(1 + run % (N_PLACES + 4), run * 31 + 5); g._foes = 0; g._hasKey = run & 1;
    for (int i = 0; i < 9000; i++) {
      if (i % 20 == 0) { g._stickX = rand() % 3 - 1; g._stickY = rand() % 5 ? 1 : -1; if (rand() % 3 == 0) g.turnBy((rand() % 600 - 300) / 100.0f); }
      const float x = g._x, y = g._y; const int was = g._level;
      g.walk(1 + rand() % 34);
      steps++; gone += hypotf(g._x - x, g._y - y);
      if (g._leave) { g._leave = false; }
      out |= !g.room(g._x, g._y, BODY - 0.001f) || hypotf(g._x - x, g._y - y) > 0.12f;
      level &= was == g._level;
      if (i % 40 == 0) for (int k = 0; k < g._gates; k++) if (g._m->gate[k].open) g._m->gate[k].open = GATE_MS;
    }
  }
  printf("      %ld steps, %.0f squares walked\n", steps, gone);
  ok(!out, "never in a wall, a closed gate or a leap ahead, whatever he does");
  {
    bool in = false; int fl = 0;
    fresh(5, 1);
    for (int i = 0; i < 40000 && !late(); i++) {
      if (i % 30 == 0) { g._stickY = 1; g.turnBy((rand() % 600 - 300) / 100.0f); g._cones = 9; g._hearts = 5; g._safe = 1000; }
      if (rand() % 6 == 0) g.toss();
      const int l = g._level; g.step(20 + rand() % 50); g._hearts = 5;
      if (g._level != l) fresh(1 + i % 12, i);
      for (int k = 0; k < g._foes; k++) in |= g._m->foe[k].state < ShyGame::GONE && g.shut((int)g._m->foe[k].x, (int)g._m->foe[k].y);
      for (auto& f : g._fly) if (f.on) { fl++; in |= g.shut((int)f.x, (int)f.y); }
      for (int k = 0; k < g._drops; k++) in |= g.shut((int)g._drop[k].x, (int)g._drop[k].y);
    }
    ok(!in && fl > 500, "nor is anyone else, nor anything thrown");
  }
  fresh(3, 1);
  g._x = 11.6f; g._y = 9.5f; g._a = 0; g._stickX = 0; g._stickY = 1; g._foes = 0;
  for (int i = 0; i < 60; i++) { sim::advance(33); g.step(33); }
  ok(g._x < 12 && !g._m->gate[g._m->gateAt[9 * MAPW + 12]].open, "a locked gate stays shut without the key");
  g._hasKey = true;
  for (int i = 0; i < 60; i++) { sim::advance(33); g.step(33); }
  ok(g._x > 13, "with it he walks through");

  printf("-- playing   (%.0f s)\n", (float)(clock() - s_began) / CLOCKS_PER_SEC);
  int lost = 0, done = 0, hearts = 0; float slow = 0;
  for (int pass = 0; pass < 8; pass++) for (int l = 1; l <= N_PLACES + 12 && !late(); l++) {
    fresh(l, 1000 + l * 7 + pass); ShyPlayer p; p.greedy = true;
    g._hearts = 5; g._cones = 14;
    int i = 0;
    for (; i < 12000 && g._level == l && g._state == GameView::PLAY; i++) { sim::advance(33); dimmer.note(); p.play(g); g.step(33); }
    if (g._level != l) { done++; hearts += g._hearts; slow = max(slow, i * 0.033f); }
    else { lost++; printf("      place %d (seed %u): %s after %.0f s at %.1f,%.1f, hearts %d\n", l, (unsigned)g._seed, g._state == GameView::OVER ? "caught" : "not finished", i * 0.033f, g._x, g._y, g._hearts);
      printf("        cones %d, key %d, %d cones about\n", g._cones, g._hasKey, g._drops);
      for (int k = 0; k < g._foes; k++) { const auto& e = g._m->foe[k]; if (e.state < ShyGame::OFF && hypotf(e.x - g._x, e.y - g._y) < 7) printf("        %d in state %d at %.2f,%.2f %s\n", e.kind, e.state, e.x, e.y, g.clear(g._x, g._y, e.x, e.y) ? "in sight" : ""); }
      for (int y = 0; y < g._h; y++) printf("        %.*s\n", g._w, &g.at(0, y)); }
  }
  printf("      a simple player finished %d of %d, %.1f hearts left on average, the longest took %.0f s\n", done, done + lost, done ? (float)hearts / done : 0, slow);
  ok(done >= 9 * lost, "a simple player that shoots what it sees finishes nine in ten");
  {
    // Whatever is met, the way through is there: with nobody about, every place is finished.
    int n = 0;
    for (int l = 1; l <= N_PLACES + 40 && !late(); l++) {
      fresh(l, l * 13); g._foes = 0; ShyPlayer p; int i = 0;
      for (; i < 9000 && g._level == l; i++) { sim::advance(33); p.play(g); g.step(33); g._foes = g._level == l ? 0 : g._foes; }
      if (g._level == l) printf("      place %d: stuck at %.1f,%.1f\n", l, g._x, g._y); else n++;
    }
    ok(n == N_PLACES + 40, "walked from start to way on in 48 places, by the same walking as a player's");
  }
  {
    // A whole game from the start, as it is played: how far the simple player gets.
    for (int slow = 0; slow < 2; slow++) {
      printf("      six games from the start, %s: caught in place", slow ? "a slower player" : "a quick one");
      for (int k = 0; k < 6; k++) {
        g._state = GameView::READY; g._endedAt = 0; g.go(); ShyPlayer p; p.greedy = true; p.slow = slow;
        float t = 0;
        for (int i = 0; i < 40000 && g._state == GameView::PLAY && g._level < 16 && !late(); i++, t += 0.033f) { sim::advance(33); dimmer.note(); while (!g.painted(1000000)) {} p.play(g); g.step(33); }
        printf(" %d (%lu, %.0f s)", g._level, (unsigned long)g._score, t);
      }
      printf("\n");
    }
    // And one who only stands there is caught, but not at once.
    int f = 0; float when = 0;
    for (int l = 2; l <= 8; l++) { fresh(l, 1); int i = 0; for (; i < 3000 && g._state == GameView::PLAY; i++) { sim::advance(33); g.step(33); } if (g._state == GameView::OVER) { f++; when += i * 0.033f; } }
    printf("      standing still: caught in %d of 7 places, after %.0f s on average\n", f, f ? when / f : 0);
  }

  printf("-- keeping   (%.0f s)\n", (float)(clock() - s_began) / CLOCKS_PER_SEC);
  {
    bool same = true, back = true; int n = 0;
    uint8_t a[SAVE_MAX], b[SAVE_MAX];
    ShyGame h;
    for (int l = 1; l <= N_PLACES + 8 && !late(); l++) {
      fresh(l, 900 + l); ShyPlayer p; p.greedy = l & 1; g._hearts = 5;
      for (int i = 0; i < 2500 && g._level == l && g._state == GameView::PLAY; i++) {
        sim::advance(33); p.play(g); if (i % 40 == 0) g.toss(); g.step(33);
        if (i % 17 || g._level != l || g._state != GameView::PLAY) continue;
        const size_t s = g.save(a);
        const bool r = h.load(a, s);
        if (!r && back) printf("      place %d refused at step %d\n", l, i);
        back &= r; same &= h.save(b) == s && !memcmp(a, b, s); n++;
      }
    }
    printf("      %d times, %u bytes\n", n, (unsigned)g.save(a));
    ok(back && same, "saved and read back at any moment: the same to the byte");
    fresh(6, 1); for (int i = 0; i < 90; i++) { sim::advance(33); g.step(33); }
    const size_t s = g.save(a);
    auto refuse = [&](std::function<void(ShyGame::Kept&)> f) { ShyGame::Kept k; memcpy(&k, a, sizeof(k)); f(k); ShyGame q; return !q.load((uint8_t*)&k, s); };
    typedef ShyGame::Kept K;
    ok(refuse([](K& k) { k.x = 0.5f; }) && refuse([](K& k) { k.x = NAN; }) && refuse([](K& k) { k.a = NAN; }) && refuse([](K& k) { k.y = 1e9f; }) && refuse([](K& k) { k.level = 0; }) &&
       refuse([](K& k) { k.level = 2; }) && refuse([](K& k) { k.hearts = 0; }) && refuse([](K& k) { k.hearts = 9; }) && refuse([](K& k) { k.foes--; }) && refuse([](K& k) { k.foe[0].kind ^= 1; }) &&
       refuse([](K& k) { k.foe[1].x = INFINITY; }) && refuse([](K& k) { k.foe[0].x = 0.4f; k.foe[0].y = 0.4f; }) && refuse([](K& k) { k.open[0] = 9999; }) && refuse([](K& k) { k.taken = ~0ULL; }) &&
       refuse([](K& k) { k.drops = 200; }) && refuse([](K& k) { k.fly[0].on = 1; k.fly[0].x = NAN; }) && refuse([](K& k) { k.nextDrop = 77; }), "a damaged one is refused: in a wall, no number, too many of anything");
    int crashed = 0, took = 0;
    for (int i = 0; i < 20000; i++) {                       // any bytes at all changed: refused, or a game that can go on
      uint8_t c[SAVE_MAX]; memcpy(c, a, s);
      for (int k = 1 + rand() % 4; k; k--) c[rand() % (i % 2 ? 60 : (int)s)] = rand();
      if (h.load(c, s)) { took++; h._state = GameView::PLAY; for (int k = 0; k < 3; k++) h.step(33); crashed += !h.room(h._x, h._y, BODY - 0.001f) && h._state == GameView::PLAY; }
    }
    h._state = GameView::READY;
    printf("      20000 with random bytes changed: %d taken, all of them went on\n", took);
    ok(!crashed, "random damage never puts him in a wall");
  }

  printf("-- the controls   (%.0f s)\n", (float)(clock() - s_began) / CLOCKS_PER_SEC);
  auto still = [&] { fresh(1, 1); g._x = 4.5f; g._y = 10.5f; g._a = 0; g._foes = g._things = 0; g._since = 5000; g._vx = g._vy = g._va = g._owed = 0; memset(g._push, 0, sizeof(g._push)); g._runOn = false; };
  auto run = [&](int ms) { for (int i = 0; i < ms; i += 33) { sim::advance(33); g.tick(); } };
#if BOARD_HAS_TOUCH
  auto thumb = [&](int n, int x0, int y0, int x1 = 0, int y1 = 0) { touchPanel.on = n; touchPanel.fx[0] = x0; touchPanel.fy[0] = y0; touchPanel.fx[1] = x1; touchPanel.fy[1] = y1; };
  auto landed = [&](int x, int y) { TouchEvent e = {}; e.type = TouchEvent::Down; e.x = x; e.y = y; g.touch(e); };
  still(); thumb(0, 0, 0); run(66);
  landed(60, 170); thumb(1, 60, 170); run(66); thumb(1, 60, 130); run(600);
  ok(g._x > 5.4f && fabsf(g._y - 10.5f) < 0.05f && fabsf(g._a) < 0.01f, "left thumb up: he walks ahead");
  const float x1 = g._x;
  thumb(2, 60, 130, 240, 150); run(66); thumb(2, 60, 130, 270, 150); run(66); thumb(2, 60, 130, 300, 150); run(300);
  ok(g._x > x1 + 0.3f && g._a > 0.2f && g._a < 0.8f, "right thumb across at the same time: he turns as he goes");
  thumb(1, 300, 150); run(300); const float x2 = g._x, y2 = g._y; run(200);
  ok(g._x == x2 && g._y == y2, "left thumb off: he stands, though the other one is still down");
  thumb(0, 0, 0); run(66);
  const int c0 = g._cones; landed(200, 140); thumb(1, 200, 140); run(66); thumb(0, 0, 0); run(66);
  ok(g._cones == c0 - 1, "a tap throws one");
  run(500); thumb(1, 200, 140); run(66); thumb(0, 0, 0); run(66);
  ok(g._cones == c0 - 1, "a finger that is somebody else's (a banner) throws none");
  run(500); landed(290, 60); thumb(1, 290, 60); run(66); thumb(0, 0, 0); run(66);
  ok(g._map && g._cones == c0 - 1, "a tap on the small map opens the big one");
  const float t0 = g._since; run(300); ok(g._since == t0, "and the woods wait");
  landed(200, 140); thumb(1, 200, 140); run(66); thumb(0, 0, 0); run(66); ok(!g._map && g._cones == c0 - 1, "a tap closes it");
  // Keys, with a controller that can tell which are down, and one that can't.
  still(); keyboard.tells = true; keyboard.held = "w"; g.key('w'); run(900); keyboard.held = ""; run(400);
  const float kx = g._x; run(300);
  ok(kx > 6 && g._x == kx, "w held: he walks for as long as it is down");
  still(); keyboard.held = "wd"; g.key('w'); g.key('d'); run(600); keyboard.held = ""; run(300);
  ok(g._x > 4.8f && g._a > 0.7f && g._a < 2.4f, "w and d: he walks and turns");
  still(); keyboard.held = "e"; g.key('e'); run(300); keyboard.held = ""; ok(g._y > 10.6f && fabsf(g._a) < 0.01f, "e: a step to the side");
  still(); keyboard.tells = false; g.key('w'); run(800); const float px = g._x - 4.5f;
  ok(px > 0.5f && px < 1.6f, "without releases: a press is a few steps"); printf("      %.2f squares\n", px);
  g.key('w'); run(100); g.key('w'); run(1500); const float rx = g._x; g.key('s'); run(700); const float sx = g._x; run(500);
  ok(rx - 4.5f > px + 2.5f && g._x == sx, "twice in a row: he keeps walking until another way is pressed");
  still(); g.roll(5, 0); run(300); ok(g._a > 0.4f && g._a < 0.7f, "the ball turns him");
  still(); g.roll(0, -4); run(600); ok(g._x > 4.9f, "and rolls him ahead");
  const int c1 = g._cones; run(300); g.press(); run(66); ok(g._cones == c1 - 1, "its click throws");
#elif BOARD_KEYS_ONLY
  // Through the M9's own driver: the key controller, and its line that says a key is down.
  auto loop = [&](int ms) {
    for (int i = 0; i < ms; i += 11) {
      sim::advance(11);
      KeyEvent e;
      while (keyboard.read(e)) if (e.ch) g.key(e.ch);
      auto& nv = m9kb::nav();
      if (nv.dx || nv.dy) { g.roll(nv.dx, nv.dy); nv.dx = nv.dy = 0; }
      g.tick();
    }
  };
  if (!keyboard.ok()) keyboard.begin(Wire);
  auto down = [&](uint8_t c) { sim::m9keys.push(c); sim::m9keys.down = true; };
  auto up = [&] { sim::m9keys.down = false; };
  still(); sim::m9keys.push(0xB5); loop(1200);
  const float px = g._x - 4.5f;
  printf("      %.2f squares for one press\n", px);
  ok(px > 0.5f && px < 1.6f, "a line that says nothing: a press of the arrow is a few steps");
  still(); loop(500); sim::m9keys.push(0xB5); loop(130); sim::m9keys.push(0xB5); loop(1500); const float rx = g._x; sim::m9keys.push(0xB6); loop(700); const float sx = g._x; loop(400);
  ok(rx - 4.5f > px + 1.5f && g._x == sx, "twice in a row: he keeps walking until another way is pressed");
  still(); loop(500); down(0xB5); loop(100); up(); loop(500);            // the first tap shows that the line works
  still(); down(0xB5); loop(1000); up(); loop(500); const float hx = g._x; loop(300);
  ok(hx > 6 && g._x == hx, "the line works: he walks for as long as the arrow is down");
  still(); down(0xB5); loop(300); down(0xB7); loop(500); const float a1 = g._a; loop(300); const float mx = g._x; up(); loop(300);
  ok(a1 > 0.15f && a1 < 0.4f && fabsf(g._a - a1) < 0.03f && mx > 5.6f, "right while walking: a bit of a turn, and he walks on");
  still(); down(0xB7); loop(700); up(); loop(200); const float a2 = g._a; loop(300);
  ok(a2 > 1 && a2 < 2.4f && fabsf(g._a - a2) < 0.01f, "right alone: he turns for as long as it is down");
  still(); const int c1 = g._cones; down(0xB5); loop(300); down(0x0D); loop(300); const float wx = g._x; loop(200); up();
  ok(g._cones == c1 - 1 && g._x > wx, "enter throws, and he walks on");
  loop(300); g.menuKey(); ok(g._map, "ctrl opens the map"); g.menuKey(); ok(!g._map, "and closes it");
#else
  // The pager: its keys tell when they are let go, the wheel turns, its press throws.
  still(); keyboard.tells = true; keyboard.held = "w"; g.key('w'); run(900); keyboard.held = ""; run(400);
  const float kx = g._x; run(300);
  ok(kx > 6 && g._x == kx, "w held: he walks for as long as it is down");
  still(); keyboard.held = "wd"; g.key('w'); g.key('d'); run(600); keyboard.held = ""; run(300);
  ok(g._x > 4.8f && g._a > 0.7f && g._a < 2.4f, "w and d: he walks and turns");
  still(); keyboard.held = "e"; g.key('e'); run(300); keyboard.held = ""; ok(g._y > 10.6f && fabsf(g._a) < 0.01f, "e: a step to the side");
  still(); run(300); g.rotate(3); run(400); const float ra = g._a;
  ok(ra > 0.3f && ra < 0.42f, "three clicks of the wheel: a bit of a turn");
  const int c1 = g._cones; g.press(); g.rotate(1); run(66);
  ok(g._cones == c1 - 1 && fabsf(g._a - ra) < 0.01f, "its press throws, and the click it makes under the finger turns nothing");
  run(500); g.rotate(-3); run(400); ok(fabsf(g._a) < 0.05f || g._a > 6.2f, "three back: as it was");
  g.key('m'); ok(g._map, "m opens the map"); const float s0 = g._since; run(300); ok(g._since == s0, "and the woods wait"); g.key('m'); ok(!g._map, "m closes it");
  {
    realkb::Keyboard kb; kb.begin(realkb::Wire); auto& w = realkb::Wire; realkb::KeyEvent e;
    auto take = [&] { while (kb.read(e)) {} };
    w.key(1, true); take(); bool fine = kb.down('w') && !kb.down('q') && kb.tellsHeld();
    w.key(12, true); take(); fine &= kb.down('w') && kb.down('d');
    w.key(1, false); take(); fine &= !kb.down('w') && kb.down('d');
    w.key(20, true); w.key(12, false); w.key(10, true); take(); fine &= !kb.down('d') && kb.down('a');      // with Orange held too
    ok(fine, "the pager's keyboard: which letters are down, from its presses and releases");
    w.key(20, false); w.key(1, true); take(); for (int i = 0; i < 12; i++) w.key(30, i % 2 == 0); w.key(1, false); take();
    ok(!kb.down('w'), "and one whose release was lost in a full queue is let go");
  }
#endif
  still(); g._state = GameView::PLAY; dimmer.note(); g.tick(); sim::advance(3700000); dimmer.tick(); g.tick();
  ok(g._state == GameView::PAUSED, "the screen dims: paused");
  g.dirty = g._fresh = false; for (int i = 0; i < 40; i++) { sim::advance(50); g.tick(); }
  ok(!g.dirty && !g.streams(), "and nothing is drawn after that");
  dimmer.wake(); g.press(); ok(g._state == GameView::PLAY, "a press goes on");

  printf("-- the time a picture takes, here   (%.0f s)\n", (float)(clock() - s_began) / CLOCKS_PER_SEC);
  sim::animate = true;
  for (int half = 0; half < 2; half++) {
    float worst = 0, sum = 0; int n = 0; int at = 0;
    for (int l = 1; l <= N_PLACES && !late(); l++) {
      fresh(l, 1); g._half = half; ShyPlayer p; g._hearts = 5;
      for (int i = 0; i < 400 && g._level == l && g._state == GameView::PLAY; i++) {
        sim::advance(33); p.play(g); g.step(33);
        if (i % 10) continue;
        const clock_t c = clock();
        for (int k = 0; k < 12; k++) g.paint(nav.canvas());
        const float ms = (float)(clock() - c) * 1000 / CLOCKS_PER_SEC / 12;
        sum += ms; n++; if (ms > worst) { worst = ms; at = l; }
      }
    }
    printf("      %s: %.2f ms on average, %.2f the most (place %d), %d pictures\n", half ? "every second column" : "every column", n ? sum / n : 0, worst, at, n);
    g._half = false;
  }
  // In bands, as it is sent: what each of them takes, next to the whole of it at once.
  {
    std::vector<double> band(VH / 12 + 1); double before = 0, all = 0, most = 0; int n = 0;
    Canvas c; c.setColorDepth(16); c.createSprite(W, 12);
    auto us = [] { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    for (int l = 1; l <= N_PLACES && !late(); l++) {
      fresh(l, 1); ShyPlayer p; g._hearts = 5;
      for (int i = 0; i < 400 && g._level == l && g._state == GameView::PLAY; i++) {
        sim::advance(33); p.play(g); g.step(33);
        if (i % 4) continue;
        double t0 = us(), sum = 0; g.beforeBands(); double t1 = us(); before += t1 - t0; sum = t1 - t0;
        for (int y = TOP, b = 0; y < H; y += 12, b++) { t0 = us(); c.setClipRect(0, 0, W, min(12, H - y)); g.band(c, y, min(12, H - y)); t1 = us(); band[b] += t1 - t0; sum += t1 - t0; }
        all += sum; most = max(most, sum); n++;
      }
    }
    printf("      in bands: %.2f ms on average, %.2f the most; the rays and who is where %.0f us, then by the band", all / n / 1000, most / 1000, before / n);
    for (double b : band) if (b) printf(" %.0f", b / n);
    printf("\n");
  }
  g._state = GameView::READY;
  nav.pop(); nav.cancelTransition();
  Preferences p; p.begin("inw-games", false); p.clear();
  ok(!late(), "all of it within its time");
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad;
}
