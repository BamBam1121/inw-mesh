// The games playing themselves, for the site's and Discord's moving pictures:
//   sim/run_on_laptop.sh --tdeck play [THEME]     (then sim/games_gif.py)
// Their own code (src/games.cpp), taken in here with its insides open: the firmware has
// nothing of this in it.
#include <sstream>
#include <string>
#include <vector>
#include <functional>
#include <map>
#include <algorithm>
#include <Preferences.h>
#include <Arduino.h>
#include "app.h"
#include "ui.h"
#include "backlight.h"
#include "mascot.h"
#include "settings.h"
#define openGames openGamesDemo
#define private public
#define protected public
#include "games.cpp"
#undef private
#undef protected
#define openCameraShy openCameraShyDemo
#include "shy_bot.h"
#include "sim.h"

static void playRun(RunGame& g) {
  if (g._y > 0) return;
  const float speed = min(150.0f + g._dist / 45.0f, 300.0f);
  for (auto& o : g._o) if (o.w && o.x + o.w > RunGame::MX && o.x - (RunGame::MX + 9) < speed * 0.17f) { g.press(); return; }
}

static void playSnake(SnakeGame& g) {
  constexpr int NX = SnakeGame::NX, NY = SnakeGame::NY, N = SnakeGame::N;
  static const int DX[4] = {0, 1, 0, -1}, DY[4] = {-1, 0, 1, 0};
  const int head = g._b[g._head];
  auto room = [&](int from, int goal, int& first) {      // breadth first: how much can be reached, and the way to the goal
    std::vector<int> way(N, -1), q;
    std::vector<bool> seen(N, false);
    seen[from] = true; q.push_back(from);
    first = -1;
    for (size_t i = 0; i < q.size(); i++) {
      const int c = q[i];
      if (c == goal) { first = way[c]; break; }
      for (int d = 0; d < 4; d++) {
        const int x = c % NX + DX[d], y = c / NX + DY[d];
        if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
        const int n = y * NX + x;
        if (seen[n] || g._on[n]) continue;
        seen[n] = true; way[n] = c == from ? d : way[c]; q.push_back(n);
      }
    }
    return (int)q.size();
  };
  int d = -1;
  room(head, g._food, d);
  if (d < 0) {                                            // no way there: wherever leaves the most room
    int best = -1;
    for (int k = 0; k < 4; k++) {
      const int x = head % NX + DX[k], y = head / NX + DY[k];
      if (x < 0 || y < 0 || x >= NX || y >= NY || g._on[y * NX + x]) continue;
      int f; const int r = room(y * NX + x, -1, f);
      if (r > best) { best = r; d = k; }
    }
  }
  if (d >= 0) g.turn(d);
}

static bool slid(const uint8_t* in, int d, uint8_t* out, float& got) {
  bool moved = false;
  memset(out, 0, 16);
  for (int i = 0; i < 4; i++) {
    int n = 0; bool joined = false; uint8_t l[4] = {};
    for (int k = 0; k < 4; k++) {
      const uint8_t v = in[G2048::at(d, i, k)];
      if (!v) continue;
      if (n && l[n - 1] == v && !joined) { l[n - 1]++; got += 1 << l[n - 1]; joined = true; }
      else { l[n++] = v; joined = false; }
    }
    for (int k = 0; k < 4; k++) { const int c = G2048::at(d, i, k); out[c] = l[k]; moved |= l[k] != in[c]; }
  }
  return moved;
}
static float worth(const uint8_t* c) {
  static const float W8[16] = {0, 1, 2, 3, 7, 6, 5, 4, 8, 10, 13, 17, 60, 42, 30, 22};      // a snake from the bottom left
  float s = 0; int free = 0;
  for (int i = 0; i < 16; i++) { if (c[i]) s += W8[i] * (1 << c[i]); else free++; }
  return s + free * 90;
}
static float ahead(const uint8_t* c, int deep) {
  if (!deep) return worth(c);
  float best = -1e9f;
  for (int d = 0; d < 4; d++) {
    uint8_t o[16]; float got = 0;
    if (!slid(c, d, o, got)) continue;
    float sum = 0; int n = 0;
    for (int i = 0; i < 16; i++) if (!o[i]) { o[i] = 1; sum += ahead(o, deep - 1); o[i] = 0; n++; }
    const float v = got + (n ? sum / n : worth(o));
    if (v > best) best = v;
  }
  return best < -1e8f ? 0 : best;
}
static void play2048(G2048& g) {
  int best = -1; float top = -1e9f;
  for (int d = 0; d < 4; d++) {
    uint8_t o[16]; float got = 0;
    if (!slid(g._c, d, o, got)) continue;
    float sum = 0; int n = 0;
    for (int i = 0; i < 16; i++) if (!o[i]) { o[i] = 1; sum += ahead(o, 2); o[i] = 0; n++; }
    const float v = got + (n ? sum / n : worth(o));
    if (v > top) { top = v; best = d; }
  }
  if (best >= 0) g.slide(best);
}

// Squatch Blocks: the place that clears most and leaves the most room, gone to as a hand would:
// a finger where there is glass, else the keys.
struct BlocksPlayer {
  int slot = -1, x = 0, y = 0, at = 0, wait = 0;
  static float room(BlocksGame& g) {                      // of the board as it is: how much still fits, how ragged it is
    float s = 0;
    static const int BIG[] = {7, 8, 10, 11, 12, 5, 6, 17, 20};
    for (int k : BIG) for (int c = 0; c < 64; c++) if (g.can(k, c % 8, c / 8)) s += k == 10 ? 3 : 1;
    for (int c = 0; c < 64; c++) {
      if (c % 8 < 7) s -= 1.6f * (!g._c[c] != !g._c[c + 1]);
      if (c < 56) s -= 1.6f * (!g._c[c] != !g._c[c + 8]);
      s -= g._c[c] ? 1.0f : 0;
    }
    return s;
  }
  static float best(BlocksGame& g, const uint8_t* hand, int& bs, int& bx, int& by, int deep) {
    float top = -1e6f;
    for (int i = 0; i < 3; i++) {
      if (hand[i] == BlocksGame::NONE) continue;
      const auto& s = BlocksGame::shape(hand[i]);
      for (int c = 0; c < 64; c++) {
        if (!g.can(hand[i], c % 8, c / 8)) continue;
        uint8_t was[64], rows, cols, rest[3] = {hand[0], hand[1], hand[2]};
        memcpy(was, g._c, 64);
        g.full(hand[i], c % 8, c / 8, rows, cols);
        for (int j = 0; j < s.h; j++) for (int k = 0; k < s.w; k++) if ((s.r[j] >> k) & 1) g._c[c + j * 8 + k] = 1;
        int n = 0;
        for (int k = 0; k < 8; k++) n += ((rows >> k) & 1) + ((cols >> k) & 1);
        for (int k = 0; k < 64; k++) if ((rows >> (k / 8)) & 1 || (cols >> (k % 8)) & 1) g._c[k] = 0;
        float v = 14 * n + room(g);
        rest[i] = BlocksGame::NONE;
        int a, b, d;
        if (deep && (rest[0] & rest[1] & rest[2]) != BlocksGame::NONE) { const float w = best(g, rest, a, b, d, 0); v = w < -1e5f ? v - 500 : v * 0.3f + w; }
        memcpy(g._c, was, 64);
        if (v > top) { top = v; bs = i; bx = c % 8; by = c / 8; }
      }
    }
    return top;
  }
  void play(BlocksGame& g) {
    if (!g.playing()) { slot = -1; return; }
    if (wait > 0) { wait--; return; }
    if (slot < 0) { best(g, g._hand, slot, x, y, 1); at = 0; if (slot < 0) return; }
#if BOARD_HAS_TOUCH
    using G = BlocksGame;
    const auto& s = G::shape(g._hand[slot]);
    const float x0 = G::slotX(slot) + G::SW / 2, y0 = G::slotY(slot) + G::SH / 2;
    float ty = y * G::C + G::BY + s.h * G::C + 28;       // where the finger is when the piece hangs there
    if (ty > H - 84) for (ty = H - 84; ty < H - 1; ty++) { g._fy = (int)ty; float a, b; g.hang(g._hand[slot], a, b); if (b >= G::BY + y * G::C) break; }
    const float tx = G::BX + x * G::C + s.w * G::C / 2.0f;
    TouchEvent e = {};
    const float p = at / 13.0f, q = p * p * (3 - 2 * p);
    e.x = (int)(x0 + (tx - x0) * q); e.y = (int)(y0 + (ty - y0) * q);
    e.type = !at ? TouchEvent::Down : at <= 13 ? TouchEvent::Drag : TouchEvent::Up;
    if (at > 13) { e.x = (int)tx; e.y = (int)ty; }
    g.touch(e);
    if (at++ > 13) { slot = -1; wait = 6; }
#else
    wait = 1;
    if (g._held < 0) { if (g._sel != slot) g.key('s'); else g.press(); }
    else if (g._x != x) g.key(g._x < x ? 'd' : 'a');
    else if (g._y != y) g.key(g._y < y ? 's' : 'w');
    else { g.press(); slot = -1; wait = 6; }
#endif
  }
};

// Rockslide: the lowest, flattest place without holes.
struct RocksPlayer {
  uint32_t of = 0;
  int rot = 0, x = 0, wait = 0;
  static constexpr int NX = RocksGame::NX, NY = RocksGame::NY;
  void think(RocksGame& g) {
    float top = -1e9f;
    for (int r = 0; r < 4; r++) for (int at = -2; at < NX; at++) {
      int y = g._y;
      if (!g.fits(g._kind, r, at, y) && !g.fits(g._kind, r, at, ++y)) continue;
      while (g.fits(g._kind, r, at, y + 1)) y++;
      uint8_t c[NY][NX];
      memcpy(c, g._c, sizeof(c));
      const auto f = RocksGame::cells(g._kind, r);
      for (int i = 0; i < 4; i++) c[y + f.y[i]][at + f.x[i]] = 1;
      int lines = 0, holes = 0, high = 0, rough = 0, last = -1, tallest = 0;
      for (int j = 0; j < NY; j++) { bool all = true; for (uint8_t v : c[j]) all &= v != 0; if (all) { lines++; memmove(c[1], c[0], j * NX); memset(c[0], 0, NX); } }
      for (int i = 0; i < NX; i++) {
        int h = 0;
        for (int j = 0; j < NY; j++) { if (c[j][i] && !h) h = NY - j; if (!c[j][i] && h) holes++; }
        high += h; tallest = max(tallest, h);
        if (last >= 0) rough += abs(h - last);
        last = h;
      }
      const float v = 7.6f * lines - 5.1f * high / 2 - 9.0f * holes - 1.9f * rough - 0.5f * tallest;
      if (v > top) { top = v; rot = r; x = at; }
    }
  }
  void play(RocksGame& g) {
    if (!g.playing()) return;
    if (of != g._count) { of = g._count; think(g); wait = 5; }
    if (wait-- > 0) return;
    wait = 2;
    if (g._rot != rot) g.turn();
    else if (g._x != x) { const int was = g._x; g.move(x > g._x ? 1 : -1); if (g._x == was) g.drop(); }
    else if (g._count % 3) g.drop();
    else { g.lower(); wait = 0; }
  }
};

int gamesDemo(void (*shot)(const char*)) {
  sim::animate = true;                                  // the slides and the crumbling too
  auto film = [&](const char* name, GameView* v, int moves, std::function<void(uint32_t)> play) {
    nav.push(v); nav.cancelTransition();
    char n[48];
    int f = 0;
    auto pic = [&] { snprintf(n, sizeof(n), "%s_%04d", name, f++); shot(n); };
    for (int i = 0; i < 8; i++) { sim::advance(66); pic(); }         // the start page
    v->press();
    const uint32_t t0 = millis();
    for (int i = 0; i < moves && v->_state == GameView::PLAY; i++) {
      for (int k = 0; k < 2; k++) { sim::advance(33); dimmer.note(); play(millis() - t0); v->tick(); }
      pic();
    }
    printf("%s: %d pictures, score %lu, %s\n", name, f, (unsigned long)v->_score, v->_state == GameView::PLAY ? "still going" : "over");
    nav.pop(); nav.cancelTransition(); nav.tick();
  };
  auto* r = new RunGame();
  film("run", r, 230, [r](uint32_t) { playRun(*r); });
  auto* s = new SnakeGame();
  film("snake", s, 380, [s](uint32_t) { playSnake(*s); });
  auto* g = new G2048();
  uint32_t last = 0;
  film("2048", g, 460, [g, &last](uint32_t t) { if (t - last >= 125 || t < last) { last = t; play2048(*g); } });
  auto* b = new BlocksGame();
  BlocksPlayer bp;
  film("blocks", b, 420, [b, &bp](uint32_t) { bp.play(*b); });
  auto* k = new RocksGame();
  RocksPlayer kp;
  film("rocks", k, 420, [k, &kp](uint32_t) { kp.play(*k); });
  auto* c = new ShyGame();
  while (!c->painted(1000000)) {}
  ShyPlayer cp; cp.greedy = true; cp.slow = true;
  film("shy", c, 460, [c, &cp](uint32_t) { while (!c->painted(1000000)) {} cp.play(*c); });
  return 0;
}

// "parts": every game played for a while, `frame` looking at each picture: the panel must be, to
// the pixel, what a whole picture of that moment is, though only what changed was sent.
void gamesPlayed(std::function<void(const char*, bool cost)> frame, std::function<void(const char*)> pic, int theme) {
  auto play = [&](const char* name, GameView* v, int frames, std::function<void(int)> move) {
    nav.push(v); nav.cancelTransition();
    frame(name, false); v->press(); frame(name, false);
    char n[40];
    for (int i = 0; i < frames; i++) {
      dimmer.note();
      if (v->_state == GameView::PLAY) move(i);
      if (i == frames / 2) { snprintf(n, sizeof(n), "%s_t%d", name, theme); pic(n); }
      if (i == frames / 3) nav.toast("copied: message", 700);
      if (i == frames / 3 + 60) nav.banner("Ridge Runner", "Anyone copy from the north side?", 900);
      frame(name, !(i >= frames / 3 && i < frames / 3 + 130) && v->_state == GameView::PLAY);
      if (i == frames * 2 / 3) { v->resume(); for (int k = 0; k < 4; k++) frame(name, false); v->press(); }
      if (v->_state == GameView::OVER) {
        snprintf(n, sizeof(n), "%s_over_t%d", name, theme); pic(n);
        for (int k = 0; k < 60; k++) frame(name, false);
        v->press();
      }
    }
    nav.pop(); nav.cancelTransition();
  };
  auto* r = new RunGame(); play("run", r, 420, [&](int) { playRun(*r); });
  auto* s = new SnakeGame(); play("snake", s, 900, [&](int i) { if (i % 300 > 280) s->rotate(rand() % 3 - 1); else playSnake(*s); });
  auto* g = new G2048(); play("2048", g, 500, [&](int i) { if (i % 3 == 0) g->rotate(rand() % 3 - 1); if (i % (i < 250 ? 13 : 4) == 0) g->press(); });
  auto* b = new BlocksGame(); BlocksPlayer bp;
  play("blocks", b, 700, [&](int i) {
    if (i < 400) { bp.play(*b); return; }
    const int k = rand() % 12;
    if (k < 5) b->rotate(rand() % 5 - 2); else if (k == 5) b->press(); else if (k == 6) b->key(' '); else if (k == 7) b->backspace(); else if (k < 10) b->key("wasd"[rand() % 4]);
  });
  auto* k = new RocksGame(); RocksPlayer kp;
  play("rocks", k, 1100, [&](int i) {
    if (i == 500) { k->_layers = 200; k->dirty = true; }                    // as quick as it gets
    if (i < 800) { kp.play(*k); return; }
    const int w = rand() % 14;
    if (w < 3) k->rotate(rand() % 5 - 2); else if (w == 3) k->press(); else if (w == 4) k->key('s'); else if (w == 5 && rand() % 3 == 0) k->key(' ');
  });
  // Sent in bands: a place of each kind, the map opened and closed on the way.
  auto* c = new ShyGame(); while (!c->painted(1000000)) {}
  ShyPlayer cp; cp.greedy = true;
  play("shy", c, 1000, [&](int i) {
    if (i % 250 == 249) { c->_score += 10; c->enter(2 + i / 250 + theme % 3, 40 + i); c->arrive(); c->_hearts = 4; c->dirty = true; return; }
    if (i % 90 == 40 || i % 90 == 48) { c->key('m'); return; }
    if (c->_map) return;
    c->_half = i > 700 && i < 760;
    while (!c->painted(1000000)) {}
    cp.play(*c);
  });
}

// "saves": each game is played, closed, opened again and must be just as it was, paused; and
// what is damaged, from another board or finished must not come back.
int gameSaves(void (*shot)(const char*)) {
  int bad = 0;
  auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); bad += !c; };
  auto open = [&](GameView* v) { nav.push(v); nav.cancelTransition(); return v; };
  auto shut = [&] { nav.pop(); nav.cancelTransition(); nav.tick(); };
  auto play = [&](GameView* v, int n, std::function<void()> f) {
    for (int i = 0; i < n && v->_state == GameView::PLAY; i++) { sim::advance(33); dimmer.note(); f(); v->tick(); }
  };
  auto state = [](GameView* v) { static uint8_t b[SAVE_MAX]; const size_t n = v->save(b); return std::string((char*)b, n) + "/" + std::to_string(v->_score); };
  auto poke = [](const char* k, std::function<void(std::string&)> f) {   // changes the stored bytes
    Preferences p; p.begin("inw-games", false);
    std::string b(p.getBytesLength(saveKey(k).c_str()), 0);
    p.getBytes(saveKey(k).c_str(), &b[0], b.size()); f(b);
    p.putBytes(saveKey(k).c_str(), b.data(), b.size());
  };
  auto has = [](const char* k) { Preferences p; return p.begin("inw-games", true) && p.isKey(saveKey(k).c_str()); };
  auto cycle = [&](const char* name, const char* key, std::function<GameView*()> make, int steps, std::function<void(GameView*)> move) {
    printf("-- %s\n", name);
    GameView* v = open(make());
    ok(v->_state == GameView::READY, "nothing kept: the start page");
    shut(); ok(!has(key), "opened and closed without playing: nothing kept");
    v = open(make()); v->press(); play(v, steps, [&] { move(v); });
    ok(v->_state == GameView::PLAY, "still going when it is closed");
    std::string was = state(v); shut();
    v = open(make());
    ok(v->_state == GameView::PAUSED && state(v) == was, "opened again: paused, all as it was");
    char n[40]; snprintf(n, sizeof(n), "save_%s", key); shot(n);
    shut(); v = open(make()); ok(state(v) == was, "closed while paused: still there");
    v->press(); play(v, 3, [&] { move(v); });
    ok(v->_state == GameView::PLAY && v->_score >= 0, "a press goes on with it");
    dimmer.wake(); was = state(v); v->resume(); 
    ok(v->_state == GameView::PAUSED && has(key), "covered by another page: kept at once");
    v->key('n'); ok(v->_state == GameView::PLAY && v->_score == 0 && state(v) != was, "n: a new game");
    shut();
    const auto dud = [&](const char* w, std::function<void(std::string&)> f) {
      v = open(make()); v->_state = GameView::PAUSED; shut(); poke(key, f);
      v = open(make()); ok(v->_state == GameView::READY && v->_score == 0, w); v->press(); play(v, 5, [&] { move(v); }); v->_state = GameView::READY; shut();
    };
    dud("cut short: a fresh game", [](std::string& b) { b.resize(b.size() - 1); });
    dud("from another version: a fresh game", [](std::string& b) { b[0] = 99; });
    dud("rubbish in it: a fresh game", [](std::string& b) { for (size_t i = sizeof(SaveHead); i < b.size(); i++) b[i] = (char)0xFF; });
    v = open(make()); v->startOver(); v->keep(); v->over();
    ok(!has(key), "over: nothing kept"); shut();
    v = open(make()); ok(v->_state == GameView::READY, "and the next one starts fresh"); shut();
  };
  uint32_t k = 0;
  cycle("Sasquatch Run", "run", [] { return new RunGame(); }, 200, [](GameView* v) { playRun(*(RunGame*)v); });
  cycle("Snake", "snake", [] { return new SnakeGame(); }, 900, [](GameView* v) { playSnake(*(SnakeGame*)v); });
  cycle("2048", "2048", [] { return new G2048(); }, 200, [&k](GameView* v) { if (!(k++ % 4)) play2048(*(G2048*)v); });
  BlocksPlayer bp;
  cycle("Squatch Blocks", "blocks", [] { return new BlocksGame(); }, 400, [&bp](GameView* v) { bp.play(*(BlocksGame*)v); });
  RocksPlayer kp;
  cycle("Rockslide", "rocks", [] { return new RocksGame(); }, 400, [&kp](GameView* v) { kp.play(*(RocksGame*)v); });
  ShyPlayer cp;
  cycle("Camera Shy", "shy", [] { auto* g = new ShyGame(); while (!g->painted(1000000)) {} return g; }, 400, [&cp](GameView* v) { cp.play(*(ShyGame*)v); });
#if BOARD_HAS_TOUCH
  auto* g = new G2048(); open(g); g->press(); g->_c[0] = 9; shut();
  g = new G2048(); open(g);
  TouchEvent e = {}; e.type = TouchEvent::Tap; e.y = TOP + (H - TOP) / 2; e.x = W / 4;
  g->touch(e); ok(g->_state == GameView::PLAY && g->_c[0] == 9, "a tap on 'go on' goes on"); shut();
  g = new G2048(); open(g); e.x = W * 3 / 4; g->touch(e);
  int sum = 0; for (uint8_t c : g->_c) sum += c;
  ok(g->_state == GameView::PLAY && sum <= 4, "a tap on 'new game' starts one"); shut();
#endif
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad;
}

// "sound", second half: every game played by itself while the speaker is listened to, picture
// and sound in step. hear: the next 33 ms. Answers how many things were wrong.
int gameSounds(void (*shot)(const char*), std::function<std::vector<int16_t>(int)> hear, std::function<void(const char*, const std::vector<int16_t>&)> keepIt) {
  int bad = 0;
  auto ok = [&](bool c, const std::string& w) { printf("%s  %s\n", c ? "pass" : "FAIL", w.c_str()); fflush(stdout); bad += !c; };
  auto listen = [&](const char* name, GameView* v, int n, int least, std::function<void(int)> move) {
    printf("-- %s\n", name);
    static int theme = 0;
    ui_settings.themeId = theme++ % 6; app::applyTheme();
    nav.push(v); nav.cancelTransition();
    { char s[48]; snprintf(s, sizeof(s), "%s_start", name); shot(s); }
    std::vector<int16_t> all;
    auto frames = [&](int k, bool plays) {
      std::vector<int16_t> part;
      for (int i = 0; i < k; i++) {
        sim::advance(33); dimmer.note();
        if (plays && v->_state == GameView::PLAY) move(i);
        v->tick();
        const auto w = hear(33); part.insert(part.end(), w.begin(), w.end());
      }
      all.insert(all.end(), part.begin(), part.end());
      int p = 0; for (int s : part) p = max(p, abs(s));
      return p;
    };
    ok(frames(20, false) == 0, "the start page is quiet");
    const int from = gsnd::simAsked();
    v->press();
    int peak = 0, i = 0;
    for (; i < n; i += 100) { peak = max(peak, frames(100, true)); if (v->_state != GameView::PLAY) { frames(50, false); v->press(); } }
    const int made = gsnd::simAsked() - from;
    double e = 0; for (int s : all) e += (double)s * s;
    printf("      %d s, %d sounds, peak %.1f dB, loudness %.1f dB, score %lu\n", (int)(all.size() / 16000), made, 20 * log10(max(1, peak) / 32768.0), 20 * log10(sqrt(e / all.size()) / 32768 + 1e-6), (unsigned long)v->_score);
    ok(made >= (gsnd::speaker() ? least : least / 6) && peak > 300 && peak < 31500, "it is heard, and not too loud");
    const std::string pic = std::string("game_") + name; keepIt(pic.c_str(), all);
    if (v->_state != GameView::PLAY) v->press();
    // V in the middle of it, or once it rests where every key plays.
    if (v->everyKey()) { v->key('v'); ok(!ui_settings.gamesQuiet && v->_state == GameView::PLAY, "v while it runs: plays, as ever"); v->resume(); }
    const auto was = v->_state;
    v->key('v'); ok(ui_settings.gamesQuiet && v->_state == was, "v: quiet, and the game is as it was");
    if (v->_state != GameView::PLAY) v->press();
    frames(4, false);
    ok(frames(100, true) == 0, "nothing is heard of it any more");
    v->resume(); { char s[48]; snprintf(s, sizeof(s), "%s_quiet", name); shot(s); }
    v->key('v'); ok(!ui_settings.gamesQuiet, "v again: with sound");
    ok(frames(12, false) > 100, "and it says so"); frames(50, false);
    ok(frames(60, false) == 0, "paused: quiet, wind and all");
#if BOARD_HAS_TOUCH
    TouchEvent t = {}; t.x = W / 2; t.y = GameView::BOX_Y + GameView::BOX - 12;
    auto finger = [&] { bool u = false; for (auto w : {TouchEvent::Down, TouchEvent::Up, TouchEvent::Tap}) if (w != TouchEvent::Up) { t.type = w; u |= v->touch(t); } return u; };       // as Nav hands it on
    ok(finger() && ui_settings.gamesQuiet && v->_state == GameView::PAUSED, "a tap on it in the box: quiet, and still paused");
    { char s[48]; snprintf(s, sizeof(s), "%s_paused", name); v->press(); shot(s); }
    t.x = v->_speakerX; t.y = L::HEAD_Y + 10;
    ok(finger() && !ui_settings.gamesQuiet && v->_state == GameView::PLAY, "a tap on the one beside the title: with sound, and it goes on");
#endif
    nav.pop(); nav.cancelTransition(); nav.tick();
    const auto w = hear(300); int p = 0; for (int s : w) p = max(p, abs(s));
    ok(p == 0 && !gsnd::can(), "closed: nothing, and nothing kept");
  };
  auto* r = new RunGame(); listen("run", r, 900, 60, [&](int i) { if (i % 90 != 89) playRun(*r); });
  auto* s = new SnakeGame(); listen("snake", s, 900, 15, [&](int) { playSnake(*s); });
  auto* g = new G2048(); listen("2048", g, 900, 80, [&](int i) { if (i % 8 == 0) play2048(*g); });
  auto* b = new BlocksGame(); BlocksPlayer bp; listen("blocks", b, 900, 30, [&](int) { bp.play(*b); });
  auto* k = new RocksGame(); RocksPlayer kp; listen("rocks", k, 900, 30, [&](int) { kp.play(*k); });
  auto* c = new ShyGame(); while (!c->painted(1000000)) {}
  ShyPlayer cp; cp.greedy = true; cp.slow = true;
  listen("shy", c, 2400, GAME_TOUCH ? 100 : 15, [&](int) { while (!c->painted(1000000)) {} c->_hearts = max(c->_hearts, 2); cp.play(*c); });
  return bad;
}

// "rules": the two block games against a second, plainer telling of their rules.
int gameRules() {
  int bad = 0;
  auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); bad += !c; };
  srand(7);
  {
    printf("-- Squatch Blocks\n");
    using G = BlocksGame;
    auto on = [](int k, int x, int y) { const auto& s = G::shape(k); return x >= 0 && y >= 0 && x < s.w && y < s.h && ((s.r[y] >> x) & 1); };
    auto name = [&](int k) { std::string n; for (int y = 0; y < 5; y++) { for (int x = 0; x < 5; x++) n += on(k, x, y) ? '#' : '.'; n += '/'; } return n; };
    std::map<std::string, int> all;
    bool tight = true, turns = true;
    for (int k = 0; k < G::KINDS; k++) {
      const auto& s = G::shape(k);
      all[name(k)]++;
      bool l = false, r = false, t = false, b = false;
      for (int i = 0; i < 5; i++) { l |= on(k, 0, i); r |= on(k, s.w - 1, i); t |= on(k, i, 0); b |= on(k, i, s.h - 1); tight &= !(s.r[i] >> s.w) && (i < s.h || !s.r[i]); }
      tight &= l && r && t && b && s.w <= 5 && s.h <= 5 && s.ink < 7;
    }
    for (int k = 0; k < G::KINDS; k++) {                      // turned a quarter it is one of them too
      const auto& s = G::shape(k);
      std::string n;
      for (int y = 0; y < 5; y++) { for (int x = 0; x < 5; x++) n += on(k, y, s.h - 1 - x) ? '#' : '.'; n += '/'; }
      turns &= all.count(n) == 1;
    }
    ok(tight && all.size() == G::KINDS, "37 pieces, all different, none with an empty edge");
    ok(turns, "every piece turned a quarter is there too");

    G g;
    g._state = GameView::PLAY;
    auto brute = [&](int k, int x, int y) { for (int j = 0; j < 5; j++) for (int i = 0; i < 5; i++) if (on(k, i, j) && (x + i < 0 || y + j < 0 || x + i > 7 || y + j > 7 || g._c[(y + j) * 8 + x + i])) return false; return true; };
    bool same = true, lands = true, reach = true, wheel = true;
    for (int k = 0; k < G::KINDS; k++) {
      int places = 0;
      for (int y = -3; y < 11; y++) for (int x = -3; x < 11; x++) {
        g.restart(); g._score = 0;
        const bool c = g.can(k, x, y);
        same &= c == brute(k, x, y);
        if (!c) continue;
        places++;
        g._hand[0] = k; g._hand[1] = 0;
        g.place(0, x, y, 0, 0);
        int n = 0;
        for (int i = 0; i < 64; i++) { const bool m = on(k, i % 8 - x, i / 8 - y); n += m; lands &= (g._c[i] != 0) == m; }
        lands &= (int)g._score == n && g._hand[0] == G::NONE && g._state == GameView::PLAY;
        // A finger can put it there: somewhere on the glass it hangs over just that place.
        g.restart();
        bool can = false;
        for (int fy = TOP; fy < H && !can; fy++) for (int fx = 0; fx < G::SIDE && !can; fx += 2) {
          float px, py; int lx, ly;
          g._fx = fx; g._fy = fy; g.hang(k, px, py);
          can = g.landing(k, px, py, lx, ly) && lx == x && ly == y;
        }
        reach &= can;
      }
      g.restart(); g._keys = true; g._hand[0] = k; g._sel = 0; g.take();
      std::map<int, int> seen;
      for (int i = 0; i < places; i++) { seen[g._y * 8 + g._x]++; g.rotate(1); }
      wheel &= (int)seen.size() == places;
      for (int i = 0; i < places; i++) g.rotate(-1);
      wheel &= g._held == 0 && g.can(k, g._x, g._y);
    }
    ok(same, "every piece at and over every edge: allowed just where all of it is on the board");
    ok(lands, "placed there: those squares, and no others, one point each");
    ok(reach, "a finger reaches every one of those places");
    ok(wheel, "a wheel goes through every one of them");

    bool cross = true;
    for (int r = 0; r < 8; r++) for (int c = 0; c < 8; c++) {
      g.restart(); g._score = 0;
      const int far = ((r + 3) % 8) * 8 + (c + 5) % 8;
      for (int i = 0; i < 64; i++) g._c[i] = (i / 8 == r || i % 8 == c) && i != r * 8 + c ? 1 : 0;
      g._c[far] = 5;
      g._hand[0] = 0; g._hand[1] = 0;
      g.place(0, c, r, 0, 0);
      for (int i = 0; i < 64; i++) cross &= g._c[i] == (i == far ? 5 : 0);
      cross &= g._score == 1 + 30 && g._streak == 1;
      g._c[far] = 0;
    }
    ok(cross, "a row and a column that meet go together, from any square; the rest stays");
    g.restart(); g._score = 0;
    for (int i = 0; i < 64; i++) g._c[i] = i / 8 < 3 && i % 8 > 2;
    for (int i = 24; i < 64; i++) g._c[i] = i % 8 < 3;
    g._hand[0] = 10; g._hand[1] = 0;
    g.place(0, 0, 0, 0, 0);
    int left = 0; for (uint8_t v : g._c) left += v != 0;
    ok(!left && g._score == 9 + 6 * 7 * 5 + 100, "three rows and three columns at once: all gone, and the bonus for an empty board");

    // A thousand games with any legal move, next to a second board kept by the plain rules.
    int games = 0, moves = 0, most = 0; bool agree = true, ends = true, back = true, bag = true;
    std::map<int, int> dealt;
    for (; games < 1000; games++) {
      g.restart(); g._score = 0; g._state = GameView::PLAY;
      std::vector<int> board(64, 0);
      uint32_t score = 0; int streak = 0, dry = 0, n = 0;
      while (g._state == GameView::PLAY && n < 3000) {
        std::vector<int> can;
        for (int i = 0; i < 3; i++) if (g._hand[i] != G::NONE) for (int c = 0; c < 64; c++) if (brute(g._hand[i], c % 8, c / 8)) can.push_back(i * 64 + c);
        if (can.empty()) { ends = false; break; }             // nothing fits, and it went on
        const int m = can[rand() % can.size()], k = g._hand[m / 64], x = m % 8, y = m % 64 / 8;
        for (int i = 0; i < 64; i++) if (on(k, i % 8 - x, i / 8 - y)) { agree &= !board[i]; board[i] = 1; score++; }
        int lines = 0;
        std::vector<int> gone(64, 0);
        for (int i = 0; i < 8; i++) {
          bool r = true, c = true;
          for (int j = 0; j < 8; j++) { r &= board[i * 8 + j] != 0; c &= board[j * 8 + i] != 0; }
          for (int j = 0; j < 8; j++) { if (r) gone[i * 8 + j] = 1; if (c) gone[j * 8 + i] = 1; }
          lines += r + c;
        }
        bool empty = true;
        for (int i = 0; i < 64; i++) { if (gone[i]) board[i] = 0; empty &= !board[i]; }
        if (lines) { streak = min(streak + 1, 99); dry = 0; score += lines * (lines + 1) * 5 * streak + (empty ? 100 : 0); }
        else if (streak && ++dry == 3) streak = dry = 0;
        g.place(m / 64, x, y, 0, 0);
        n++; moves++;
        for (int i = 0; i < 64; i++) agree &= !board[i] == !g._c[i];
        agree &= score == g._score && streak == g._streak;
        if (g._state == GameView::PLAY && n % 7 == 0) {
          uint8_t a[SAVE_MAX], b[SAVE_MAX]; const size_t len = g.save(a);
          G h; h.restart(); back &= h.load(a, len) && h.save(b) == len && !memcmp(a, b, len);
        }
      }
      if (g._state == GameView::OVER) for (int i = 0; i < 3; i++) for (int c = 0; c < 64; c++) ends &= g._hand[i] == G::NONE || !brute(g._hand[i], c % 8, c / 8);
      most = max(most, n);
    }
    printf("      %d games, %d pieces, the longest %d\n", games, moves, most);
    ok(agree, "the board, the score and the streak as the plain rules have them; no two pieces on one square");
    ok(ends, "over when nothing fits, and never before");
    ok(back, "saved and read back at any moment: the same to the byte");
    uint64_t b = 0;
    for (int r = 0; r < 200; r++) { std::map<int, int> s; for (int i = 0; i < G::KINDS; i++) s[fromBag(b, G::KINDS)]++; bag &= s.size() == G::KINDS && !b; }
    ok(bag, "every piece comes once before any comes again");
    BlocksPlayer p; long sum = 0; int longest = 0;
    for (int i = 0; i < 6; i++) {
      g.restart(); g._score = 0; g._state = GameView::PLAY;
      int n = 0, s, x, y;
      for (; g._state == GameView::PLAY && n < 1500; n++) { p.best(g, g._hand, s, x, y, 1); g.place(s, x, y, 0, 0); }
      sum += n; longest = max(longest, n);
    }
    printf("      played with some thought: %ld pieces a game, the longest %d (stopped at 1500)\n", sum / 6, longest);
    // Saves that can't be.
    uint8_t a[SAVE_MAX]; g.restart(); const size_t len = g.save(a);
    auto refuse = [&](std::function<void(G::Kept&)> f) { G::Kept k; memcpy(&k, a, sizeof(k)); f(k); G h; h.restart(); return !h.load((uint8_t*)&k, len); };
    ok(refuse([](G::Kept& k) { for (int i = 0; i < 8; i++) k.c[16 + i] = 1; }) && refuse([](G::Kept& k) { for (int i = 0; i < 8; i++) k.c[3 + i * 8] = 1; }) &&
       refuse([](G::Kept& k) { k.hand[1] = 37; }) && refuse([](G::Kept& k) { k.hand[0] = k.hand[1] = k.hand[2] = G::NONE; }) && refuse([](G::Kept& k) { k.c[5] = 8; }) &&
       refuse([](G::Kept& k) { for (int i = 0; i < 64; i++) k.c[i] = (i / 8 + i) % 2; k.hand[0] = k.hand[1] = k.hand[2] = 10; }),
       "a save with a full row or column, an unknown piece, an empty hand or nothing that fits is refused");
  }
  {
    printf("-- Rockslide\n");
    using G = RocksGame;
    constexpr int NX = G::NX, NY = G::NY;
    G g;
    g._state = GameView::PLAY;
    auto inside = [&](int k, int r, int x, int y) {
      const auto f = G::cells(k, r);
      for (int i = 0; i < 4; i++) { const int a = x + f.x[i], b = y + f.y[i]; if (a < 0 || b < 0 || a >= NX || b >= NY || g._c[b][a]) return false; }
      return true;
    };
    bool four = true, whole = true, same = true;
    std::map<std::string, int> kinds;
    for (int k = 0; k < 7; k++) for (int r = 0; r < 4; r++) {
      const auto f = G::cells(k, r), z = G::cells(k, r + 4);
      std::map<int, int> s; int linked = 0;
      int ox = 9, oy = 9;
      for (int i = 0; i < 4; i++) { s[f.y[i] * 8 + f.x[i]]++; four &= f.x[i] == z.x[i] && f.y[i] == z.y[i]; linked += __builtin_popcount(G::links(f, i)); ox = min(ox, (int)f.x[i]); oy = min(oy, (int)f.y[i]); }
      four &= s.size() == 4;
      whole &= linked == (k == 1 ? 8 : 6);                    // in one piece
      std::string n; for (auto& e : s) n += std::to_string(e.first - oy * 8 - ox) + ",";
      if (kinds.count(n)) same &= kinds[n] == k; else kinds[n] = k;      // no two kinds are one another turned
      memset(g._c, 0, sizeof(g._c));
      for (int y = -4; y < NY + 4; y++) for (int x = -4; x < NX + 4; x++) same &= g.fits(k, r, x, y) == inside(k, r, x, y);
    }
    ok(four && whole, "seven kinds of four squares in one piece; four turns are none");
    ok(same && kinds.size() == 19, "19 ways to lie, no kind twice; allowed just where all of it is in the shaft");

    // Every kind, every turn, pushed against each wall and the floor, and turned there.
    bool walls = true, free = true;
    auto put = [&](int k, int r) { memset(g._c, 0, sizeof(g._c)); g._kind = k; g._rot = r; g._x = 3; g._y = 5; g._low = 5; g._moves = 0; g._rest = 0; };
    for (int k = 0; k < 7; k++) for (int r = 0; r < 4; r++) for (int side = -1; side <= 1; side++) {
      put(k, r);
      if (side) for (int i = 0; i < 12; i++) g.move(side);
      else while (g.fits(k, r, g._x, g._y + 1)) g.lower();
      const auto f = G::cells(k, r);
      int lo = 99, hi = -99, deep = -99;
      for (int i = 0; i < 4; i++) { lo = min(lo, g._x + f.x[i]); hi = max(hi, g._x + f.x[i]); deep = max(deep, g._y + f.y[i]); }
      walls &= side < 0 ? lo == 0 : side > 0 ? hi == NX - 1 : deep == NY - 1;
      for (int q = 0; q < 8; q++) { const int was = g._rot; g.turn(); free &= g._rot == ((was + 1) & 3) && inside(k, g._rot, g._x, g._y); }
    }
    ok(walls, "each of them goes right up to both walls and the floor");
    ok(free, "and turns there, stepping aside, always inside");

    // Rows that don't touch: 1, 2, 3 and 4 of them, whatever lies between.
    bool rows = true;
    for (int mask = 1; mask < 256; mask++) {
      if (__builtin_popcount(mask) > 4) continue;
      g.restart(); memset(g._c, 0, sizeof(g._c)); g._score = 0; g._layers = 0;
      std::vector<std::vector<uint8_t>> want;
      for (int y = 0; y < 8; y++) {
        const bool all = (mask >> y) & 1;
        std::vector<uint8_t> r(NX, 0);
        for (int x = 0; x < NX; x++) r[x] = all || (x + y * 3) % 4 ? 1 + (x + y) % 7 : 0;
        memcpy(g._c[NY - 8 + y], r.data(), NX);
        if (!all) want.push_back(r);
      }
      g.clear();
      const int n = __builtin_popcount(mask), first = NY - (int)want.size();
      static const int W5[5] = {0, 10, 30, 60, 100};
      rows &= g._layers == n && (int)g._score == W5[n];
      for (int y = 0; y < NY; y++) for (int x = 0; x < NX; x++) rows &= g._c[y][x] == (y < first ? 0 : want[y - first][x]);
      for (int y = first, z = 0; y < NY; y++, z++) { while ((mask >> z) & 1) z++; rows &= g._fell[y] == y - (NY - 8 + z); }      // and is drawn coming from where it was
    }
    ok(rows, "one to four full layers, together or apart: gone, the rest comes down in order");

    // Games of any moves at all, checked at every one.
    int games = 0, pieces = 0; bool apart = true, sums = true, ends = true, back = true;
    for (; games < 300; games++) {
      g._score = 0; g.restart(); g._state = GameView::PLAY;
      sim::animate = games & 1;                             // with the crumbling, which holds the next one up, and without
      RocksPlayer p;
      for (int i = 0; i < 4000 && g._state == GameView::PLAY; i++) {
        const uint32_t was = g._count; int before = 0; const int layers = g._layers;
        for (auto& r : g._c) for (uint8_t v : r) before += v != 0;
        const int what = rand() % 8;
        if (games % 3 == 0) p.play(g);
        else if (what < 2) g.move(-1); else if (what < 4) g.move(1); else if (what < 6) g.turn(); else if (what == 6) g.lower(); else if (rand() % 3 == 0) g.drop();
        sim::advance(rand() % 40); g.step(33);
        int after = 0;
        for (auto& r : g._c) for (uint8_t v : r) after += v != 0;
        sums &= g._count - was <= 2 && after == before + 4 * (int)(g._count - was) - NX * (g._layers - layers);     // 4 more for each that landed: none lay on another
        pieces += g._count - was;
        const bool fits = inside(g._kind, g._rot, g._x, g._y);
        if (g._state == GameView::OVER) ends &= !fits; else apart &= fits;
        if (g._state == GameView::PLAY && i % 9 == 0) {
          uint8_t a[SAVE_MAX], b[SAVE_MAX]; const size_t len = g.save(a);
          G h; h.restart(); back &= h.load(a, len) && h.save(b) == len && !memcmp(a, b, len);
        }
      }
    }
    sim::animate = false;
    printf("      %d games, %d pieces\n", games, pieces);
    ok(apart, "the piece on its way is never in a wall or another one");
    ok(sums, "each that lands adds its four squares, each layer takes nine");
    ok(ends, "over when the next one has no room, and only then");
    ok(back, "saved and read back at any moment: the same to the byte");
    // It can't be held up for ever by turning it.
    g.restart(); g._state = GameView::PLAY; g._kind = 2;
    const uint32_t was = g._count; int ticks = 0;
    for (; g._count == was && ticks < 5000; ticks++) { sim::advance(33); g.turn(); g.step(33); }
    printf("      turned without end it lay after %.1f s\n", ticks * 0.033f);
    ok(g._count != was, "a piece turned without end lands all the same");
    bool pace = true; uint32_t last = 100000;
    for (int l = 0; l < 40; l++) { g._layers = l * G::LAYERS; const uint32_t q = g.pace(); pace &= q <= last && q >= 130 && (last == 100000 || q >= last * 0.88f); last = q; }
    ok(pace, "each level a little quicker, never by more than an eighth, never under 130 ms");
    RocksPlayer p; long sum = 0;
    for (int i = 0; i < 5; i++) {
      g._score = 0; g.restart(); g._state = GameView::PLAY; int n = 0;
      for (; g._state == GameView::PLAY && n < 3000; n++) { p.think(g); g._rot = p.rot; g._x = p.x; if (!g.fits(g._kind, g._rot, g._x, g._y)) g._y++; g.drop(); }
      sum += n;
    }
    printf("      played with some thought: %ld pieces a game (stopped at 3000)\n", sum / 5);
    uint8_t a[SAVE_MAX]; g._score = 0; g.restart(); const size_t len = g.save(a);
    auto refuse = [&](std::function<void(G::Kept&)> f) { G::Kept k; memcpy(&k, a, sizeof(k)); f(k); G h; h.restart(); return !h.load((uint8_t*)&k, len); };
    ok(refuse([](G::Kept& k) { memset(k.c[9], 1, NX); }) && refuse([](G::Kept& k) { k.c[9][3] = 1 | G::RIGHT; }) && refuse([](G::Kept& k) { k.c[NY - 1][3] = 1 | G::DOWN; }) &&
       refuse([](G::Kept& k) { k.c[9][NX - 1] = 1 | G::RIGHT; }) && refuse([](G::Kept& k) { k.x = -3; }) && refuse([](G::Kept& k) { k.y = NY; }) &&
       refuse([](G::Kept& k) { memset(k.c[0], 1, NX - 1); memset(k.c[1], 1, NX - 1); }) && refuse([](G::Kept& k) { k.kind = 7; }) && refuse([](G::Kept& k) { k.nx = NX + 1; }),
       "a save with a full layer, a boulder that goes on into nothing, or a piece in the wall is refused");
#if BOARD_HAS_TOUCH
    // By finger: right across, down, and a flick that must not take the next piece with it.
    g._score = 0; g.restart(); g._state = GameView::PLAY; sim::advance(1000);
    auto ev = [&](TouchEvent::Type ty, int dx, int dy, char dir = 0) { TouchEvent e = {}; e.type = ty; e.x = 160; e.y = 150; e.dx = dx; e.dy = dy; e.dir = dir; g.touch(e); };
    const int x0 = g._x, y0 = g._y;
    ev(TouchEvent::Down, 0, 0); ev(TouchEvent::Drag, 14, 0); ev(TouchEvent::Drag, 14, 2); ev(TouchEvent::Drag, 0, 30); ev(TouchEvent::Up, 0, 0);
    ok(g._x == x0 + 2 && g._y == y0 + 2, "a finger 28 px across and 30 down: two across, two down");
    const uint32_t c0 = g._count;
    sim::advance(400);
    ev(TouchEvent::Down, 0, 0); ev(TouchEvent::Drag, 0, 60); ev(TouchEvent::Drag, 0, 60); sim::advance(60); ev(TouchEvent::Up, 0, 0); ev(TouchEvent::Swipe, 0, 0, 'D');
    ok(g._count == c0 + 1 && g._y <= 0, "a flick drops it, and the next one stays at the top");
    ev(TouchEvent::Down, 0, 0); g.drop(); const int y1 = g._y; ev(TouchEvent::Drag, 0, 60); ev(TouchEvent::Tap, 0, 0);
    ok(g._y == y1 && g._rot == 0 && g._count == c0 + 2, "a finger still down when one lands leaves the next alone");
#endif
  }
  {
    printf("-- keys and pauses\n");
    auto* g = new BlocksGame();
    nav.push(g); nav.cancelTransition(); dimmer.wake();
    g->restart(); g->_score = 0; g->_state = GameView::READY; g->press(); g->_keys = true;
    const int first = g->_sel;
    g->key(' ');
    ok(g->_held < 0 && g->_sel != first, "space: the next piece");
    g->key('\n');
    const bool had = g->_held == g->_sel && g->can(g->_hand[g->_held], g->_x, g->_y);
    g->key(' ');
    ok(had && g->_held == g->_sel, "enter picks it up where it fits; space takes another instead");
    ok(g->backspace() && g->_held < 0 && !g->backspace(), "backspace puts it back; with none in hand it leaves as ever");
    g->key('\n');
    ok(g->menuKey() && g->_held >= 0, "the menu key is space there");
    for (int i = 0; i < 12; i++) { g->key('a'); g->key('w'); }
    const bool corner = !g->_x && !g->_y;
    for (int i = 0; i < 12; i++) { g->key('d'); g->key('s'); }
    const auto& s = BlocksGame::shape(g->_hand[g->_held]);
    ok(corner && g->_x == 8 - s.w && g->_y == 8 - s.h, "the keys stop at the edges");
    g->_c[63] = g->_c[62] = g->_c[55] = 1;
    const uint32_t score = g->_score;
    if (!g->can(g->_hand[g->_held], g->_x, g->_y)) { g->key('\n'); ok(g->_held >= 0 && g->_score == score, "no room there: it stays in hand"); }
    dimmer.wake(); g->_c[63] = g->_c[62] = g->_c[55] = 0;
    auto pause = [&](GameView* v, const char* w) {
      v->_state = GameView::PLAY;
      dimmer.note(); v->tick(); sim::advance(3700000); dimmer.tick(); v->tick();        // the simulator dims after an hour
      ok(v->_state == GameView::PAUSED, w);
      sim::advance(50); nav.top()->dirty = false; for (int i = 0; i < 40; i++) { sim::advance(50); v->tick(); }
      { View::Part p[View::PARTS]; int more = 0; for (int i = 0; i < 40; i++) { sim::advance(20); more += v->parts(p) != 0; if (more) v->draw(nav.canvas()); }
        ok(!v->dirty && more < 3, "and nothing is drawn after that"); }
      dimmer.wake();
    };
    pause(g, "the screen dims: paused");
    g->press();
    ok(g->_state == GameView::PLAY && g->_held < 0, "a press goes on, with the piece back in its place");
    nav.pop(); nav.cancelTransition();
    auto* r = new RocksGame();
    nav.push(r); nav.cancelTransition();
    r->_state = GameView::READY; r->press();
    pause(r, "Rockslide too");
    r->_state = GameView::READY; nav.pop(); nav.cancelTransition();
  }
  printf("-- colours\n");
  int least = 999;
  for (int th = 0; th < THEME_COUNT; th++) {
    ui_settings.themeId = th; app::applyTheme();
    const Inks k(nav.theme());
    for (int i = 0; i < 7; i++) for (int j = 0; j < i; j++) least = min(least, Inks::apart(k.face[i], k.face[j]));
  }
  ok(least >= Inks::NEAR, "seven colours that can be told apart in every theme");
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad;
}
