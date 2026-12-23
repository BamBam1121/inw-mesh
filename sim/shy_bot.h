// Somebody to play Camera Shy (src/camerashy.cpp, taken in here with its insides open): for
// its test (shy_test.cpp) and its moving picture (games_demo.cpp).
#pragma once
#include <vector>
#include <map>
#include <functional>
#include <algorithm>
#define private public
#define protected public
#include "camerashy.cpp"
#undef private
#undef protected

struct ShyPlayer {
  bool greedy = false;           // everything that can be picked up on the way, too
  bool fights = true;
  bool slow = false;             // more like a person: half a second to see who is there, turns no faster than a thumb
  int sees = 0;
  int stuck = 0;
  float lx = 0, ly = 0;
  uint32_t threw = 0;

  static int cell(float x, float y) { return (int)y * MAPW + (int)x; }
  // How far every square is from `goal`; a locked gate only with the key.
  static std::vector<int> flood(ShyGame& g, int goal, bool key) {
    std::vector<int> d(MAPW * MAPW, -1), q{goal};
    d[goal] = 0;
    for (size_t i = 0; i < q.size(); i++) for (int s : {1, -1, MAPW, -MAPW}) {
      const int to = q[i] + s;
      if (to < 0 || to >= MAPW * MAPW || d[to] >= 0) continue;
      const char c = g._m->map[to];
      if (ShyGame::wallish(c) || (c == 'L' && !key && !g._m->gate[g._m->gateAt[to]].open)) continue;
      d[to] = d[q[i]] + 1; q.push_back(to);
    }
    return d;
  }
  static int way(ShyGame& g) { for (int i = 0; i < MAPW * MAPW; i++) if (g._m->map[i] == 'X') return i; return -1; }

  int goal(ShyGame& g, std::vector<int>& d) {
    const int me = cell(g._x, g._y);
    int best = -1, near = 1 << 20;
    for (int i = 0; i < g._things; i++) {
      if ((g._taken >> i) & 1) continue;
      const auto& t = g._m->thing[i];
      const bool key = t.what == 'k', want = key || (greedy && ((t.what == 'c' && g._cones < 24) || (t.what == 'b' && g._hearts < HEARTS) || t.what == 'p'));
      if (!want) continue;
      auto e = flood(g, t.y * MAPW + t.x, g._hasKey);
      if (e[me] >= 0 && e[me] < near) { near = e[me]; best = t.y * MAPW + t.x; d = e; }
    }
    if (best >= 0) return best;
    const int x = way(g);
    d = flood(g, x, g._hasKey);
    return x;
  }
  static float off(ShyGame& g, float x, float y) {
    float a = atan2f(y - g._y, x - g._x) - g._a;
    while (a > 3.14159f) a -= 6.28319f;
    while (a < -3.14159f) a += 6.28319f;
    return a;
  }
  static void look(ShyGame& g, float a) { g._owed = 0; g.turnBy(constrain(a, -0.28f, 0.28f)); }
  void play(ShyGame& g) {
    g._stickX = g._stickY = 0;
    if (!g.playing() || !g._m) return;
    if (fights && g._cones) {
      int who = -1; float near = 6.5f;
      for (int i = 0; i < g._foes; i++) {
        const auto& e = g._m->foe[i];
        const float d = hypotf(e.x - g._x, e.y - g._y);
        if (e.state < ShyGame::OFF && d < near && g.clear(g._x, g._y, e.x, e.y)) { near = d; who = i; }
      }
      if (who >= 0) {
        const auto& e = g._m->foe[who];
        const float a = off(g, e.x, e.y);
        if (slow && ++sees < 16) return;
        if (slow) { g._owed = 0; g.turnBy(constrain(a, -0.09f, 0.09f)); } else look(g, a);
        if (fabsf(a) < 0.15f && !g._toss && millis() - threw > (slow ? 850 : 480)) { threw = millis(); g.toss(); }
        if (e.kind == ShyGame::BEAR && near < 2) g._stickY = -1;
        return;
      }
    }
    sees = max(0, sees - 2);
    std::vector<int> d;
    goal(g, d);
    const int me = cell(g._x, g._y);
    int to = me;
    for (int s : {1, -1, MAPW, -MAPW}) { const int n = me + s; if (n >= 0 && n < MAPW * MAPW && d[n] >= 0 && d[me] >= 0 && d[n] < d[me]) to = n; }
    const float a = off(g, to % MAPW + 0.5f, to / MAPW + 0.5f);
    look(g, a);
    if (fabsf(a) < 0.6f) g._stickY = 1;
    // A step aside for whoever is in the way, or a corner.
    if (hypotf(g._x - lx, g._y - ly) < 0.004f) stuck++; else stuck = 0;
    lx = g._x; ly = g._y;
    if (stuck > 25) g._stickX = (stuck / 25) & 1 ? 1 : -1;
  }
};
