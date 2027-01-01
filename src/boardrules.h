// The rules of the bigger board games over the mesh: Reversi, checkers, mancala, five in a row.
// Knows no screen, radio or flash, like matchrules.h, which writes and reads the messages.
//
// A turn is one message, however many steps it has: jumps in checkers, sowing again in mancala.
// So x always has the odd turns. Who can't move in Reversi passes, and that is a turn too.
#pragma once
#include <stdint.h>
#include <string.h>

namespace brd {

enum Game : uint8_t { REVERSI = 0, CHECKERS, MANCALA, FIVE, FOUR, THREE, GAMES };
enum : uint8_t { NONE = 0, X = 1, O = 2, XKING = 3, OKING = 4 };       // XKING, OKING: kings
constexpr int MOST = 81, PASS = 64, TURNS_MAX = 150;             // checkers is a draw after so many turns
constexpr int PACKED = 27;                                       // letters the largest board takes

struct State {
  uint8_t game = REVERSI, n = 0;      // n: turns made
  uint8_t c[MOST] = {};               // mancala: stones; 0-5 x's pits, 6 x's store, 7-12 o's, 13 o's store
};
inline int cells(uint8_t g) { return g == REVERSI ? 64 : g == CHECKERS ? 32 : g == MANCALA ? 14 : g == FOUR ? 42 : g == THREE ? 9 : 81; }
inline uint8_t turnOf(const State& s) { return s.n & 1 ? O : X; }
inline bool same(const State& a, const State& b) { return a.game == b.game && a.n == b.n && !memcmp(a.c, b.c, sizeof(a.c)); }
inline State fresh(uint8_t g) {
  State s;
  s.game = g;
  if (g == REVERSI) { s.c[27] = s.c[36] = O; s.c[28] = s.c[35] = X; }
  else if (g == CHECKERS) for (int i = 0; i < 12; i++) { s.c[i] = O; s.c[31 - i] = X; }          // x sits below and goes up
  else if (g == MANCALA) for (int i = 0; i < 14; i++) s.c[i] = i % 7 == 6 ? 0 : 4;
  return s;
}

// ---- a turn being made ---------------------------------------------------------------------------
// `at` is what the last step touched; `chain`: this turn goes on (checkers: with the piece at `at`).
struct Turn { State s; int8_t at = -1; bool chain = false, done = false; };
struct Step { int8_t from, to; };                                // to alone, except in checkers

inline int sideOf(uint8_t v) { return v == XKING ? X : v == OKING ? O : v; }
inline int flips(const State& s, int at, uint8_t me, uint8_t* out = nullptr) {
  if (at < 0 || at >= 64 || s.c[at]) return 0;
  int all = 0;
  for (int d = 0; d < 9; d++) {
    const int dx = d % 3 - 1, dy = d / 3 - 1;
    if (!dx && !dy) continue;
    int x = at % 8 + dx, y = at / 8 + dy, k = 0;
    while (x >= 0 && x < 8 && y >= 0 && y < 8 && s.c[y * 8 + x] == 3 - me) { x += dx; y += dy; k++; }
    if (!k || x < 0 || x > 7 || y < 0 || y > 7 || s.c[y * 8 + x] != me) continue;
    if (out) for (int i = 1; i <= k; i++) out[all + i - 1] = (uint8_t)((at / 8 + dy * i) * 8 + at % 8 + dx * i);
    all += k;
  }
  return all;
}
inline bool canFlip(const State& s, uint8_t me) { for (int i = 0; i < 64; i++) if (flips(s, i, me)) return true; return false; }
// Checkers: 32 dark squares, row by row; the even rows start one to the right.
inline int colOf(int i) { return i % 4 * 2 + (i / 4 % 2 ? 0 : 1); }
inline int darkAt(int x, int y) { return x < 0 || x > 7 || y < 0 || y > 7 || (x + y) % 2 == 0 ? -1 : y * 4 + x / 2; }
inline int hops(const State& s, int from, bool jumps, Step* out) {      // most: 4
  const uint8_t v = s.c[from], me = (uint8_t)sideOf(v);
  int n = 0;
  if (!v) return 0;
  for (int d = 0; d < 4; d++) {
    const int dx = d & 1 ? 1 : -1, dy = d & 2 ? 1 : -1;
    if ((v == X && dy > 0) || (v == O && dy < 0)) continue;
    const int x = colOf(from), y = from / 4, a = darkAt(x + dx, y + dy), b = darkAt(x + 2 * dx, y + 2 * dy);
    if (jumps ? a >= 0 && b >= 0 && s.c[a] && sideOf(s.c[a]) != me && !s.c[b] : a >= 0 && !s.c[a]) out[n++] = {(int8_t)from, (int8_t)(jumps ? b : a)};
  }
  return n;
}
inline int stones(const State& s, uint8_t side) { int n = 0; for (int i = 0; i < 6; i++) n += s.c[(side == O ? 7 : 0) + i]; return n; }

// So many in a row. line: room for 5.
inline uint8_t row(const State& s, uint8_t* line = nullptr) {
  const int w = s.game == FOUR ? 7 : s.game == THREE ? 3 : 9, h = s.game == FOUR ? 6 : w, need = s.game == FOUR ? 4 : s.game == THREE ? 3 : 5;
  static const int8_t DX[4] = {1, 0, 1, 1}, DY[4] = {0, 1, 1, -1};
  for (int i = 0; i < w * h; i++) if (const uint8_t v = s.c[i]) for (int d = 0; d < 4; d++) {
    const int ex = i % w + DX[d] * (need - 1), ey = i / w + DY[d] * (need - 1);
    if (ex >= w || ey < 0 || ey >= h) continue;
    int k = 1;
    while (k < need && s.c[i + k * (DY[d] * w + DX[d])] == v) k++;
    if (k < need) continue;
    if (line) for (int j = 0; j < need; j++) line[j] = (uint8_t)(i + j * (DY[d] * w + DX[d]));
    return v;
  }
  return NONE;
}

// Every step the one whose turn it is may make now. out: room for MOST. 0 when the turn or the game is over.
inline bool finished(const State& s);
inline int steps(const Turn& t, Step* out) {
  const State& s = t.s;
  const uint8_t me = turnOf(s);
  int n = 0;
  if (t.done || (!t.chain && finished(s))) return 0;
  switch (s.game) {
    case REVERSI:
      for (int i = 0; i < 64; i++) if (flips(s, i, me)) out[n++] = {-1, (int8_t)i};
      if (!n) out[n++] = {-1, PASS};
      break;
    case CHECKERS:
      if (t.chain) return hops(s, t.at, true, out);
      for (int j = 1; j >= 0 && !n; j--) for (int i = 0; i < 32; i++) if (s.c[i] && sideOf(s.c[i]) == me) n += hops(s, i, j, out + n);
      break;
    case MANCALA:
      for (int i = 0; i < 6; i++) { const int p = (me == O ? 7 : 0) + i; if (s.c[p]) out[n++] = {-1, (int8_t)p}; }
      break;
    case FOUR:                                                   // a column's lowest free place
      for (int x = 0; x < 7; x++) for (int y = 5; y >= 0; y--) if (!s.c[y * 7 + x]) { out[n++] = {-1, (int8_t)(y * 7 + x)}; break; }
      break;
    default:
      for (int i = 0; i < cells(s.game); i++) if (!s.c[i]) out[n++] = {-1, (int8_t)i};
  }
  return n;
}
inline bool finished(const State& s) {
  Step o[MOST];
  switch (s.game) {
    case REVERSI: return !canFlip(s, X) && !canFlip(s, O);
    case CHECKERS: {
      if (s.n >= TURNS_MAX) return true;
      for (int i = 0; i < 32; i++) if (s.c[i] && sideOf(s.c[i]) == turnOf(s) && (hops(s, i, true, o) || hops(s, i, false, o))) return false;
      return true;
    }
    case MANCALA: return !stones(s, X) || !stones(s, O);
    default: return s.n >= cells(s.game) || row(s);
  }
}
inline int score(const State& s, uint8_t side) {
  if (s.game == MANCALA) return s.c[side == O ? 13 : 6];
  int n = 0;
  for (int i = 0; i < cells(s.game); i++) n += sideOf(s.c[i]) == side;
  return n;
}
// Who has won a finished game. NONE: a draw.
inline uint8_t winner(const State& s) {
  if (s.game >= FIVE) return row(s);
  if (s.game == CHECKERS) return s.n >= TURNS_MAX ? NONE : (uint8_t)(3 - turnOf(s));     // who can't move has lost
  const int x = score(s, X), o = score(s, O);
  return x > o ? X : o > x ? O : NONE;
}

inline void endTurn(Turn& t) {
  t.chain = false; t.done = true; t.s.n++;
  if (t.s.game == MANCALA && finished(t.s)) for (int side = 0; side < 2; side++) for (int i = 0; i < 6; i++) {      // the rest goes home
    t.s.c[side * 7 + 6] += t.s.c[side * 7 + i]; t.s.c[side * 7 + i] = 0;
  }
}
inline bool step(Turn& t, Step w) {
  Step o[MOST];
  const int n = steps(t, o);
  int k = 0;
  while (k < n && (o[k].to != w.to || o[k].from != w.from)) k++;
  if (k == n) return false;
  State& s = t.s;
  const uint8_t me = turnOf(s);
  t.at = w.to;
  switch (s.game) {
    case REVERSI: {
      if (w.to == PASS) break;
      uint8_t f[64];
      const int m = flips(s, w.to, me, f);
      s.c[w.to] = me;
      for (int i = 0; i < m; i++) s.c[f[i]] = me;
      break;
    }
    case CHECKERS: {
      const uint8_t v = s.c[w.from];
      const int y0 = w.from / 4, y1 = w.to / 4, x0 = colOf(w.from), x1 = colOf(w.to);
      const bool jump = y1 - y0 == 2 || y0 - y1 == 2, crown = (v == X && y1 == 0) || (v == O && y1 == 7);
      s.c[w.from] = NONE;
      if (jump) s.c[darkAt((x0 + x1) / 2, (y0 + y1) / 2)] = NONE;
      s.c[w.to] = crown ? (v == X ? XKING : OKING) : v;
      Step more[4];
      if (jump && !crown && hops(s, w.to, true, more)) { t.chain = true; return true; }
      break;
    }
    case MANCALA: {
      const int home = me == O ? 13 : 6, skip = me == O ? 6 : 13, low = home - 6;
      int p = w.to, left = s.c[p];
      s.c[p] = 0;
      while (left) { p = (p + 1) % 14; if (p != skip) { s.c[p]++; left--; } }
      if (p >= low && p < home && s.c[p] == 1 && s.c[12 - p]) { s.c[home] += 1 + s.c[12 - p]; s.c[p] = s.c[12 - p] = 0; }
      if (p == home && stones(s, X) && stones(s, O)) { t.chain = true; return true; }
      break;
    }
    default: s.c[w.to] = me;
  }
  endTurn(t);
  return true;
}
// Is `to` what one whole turn makes of `from`? `at`: what that turn touched last; `path`, if given,
// the steps of it. A long mancala turn has many ways, so the looking stops after `fuel` steps.
inline int leads(const Turn& t, const State& to, Step* path, int& fuel, int8_t* at, int depth = 0) {
  Step o[MOST];
  const int n = steps(t, o);
  for (int i = 0; i < n && fuel > 0 && depth < 24; i++, fuel--) {
    Turn u = t;
    if (!step(u, o[i])) continue;
    if (path) path[depth] = o[i];
    if (u.done) { if (same(u.s, to)) { if (at) *at = u.at; return depth + 1; } }
    else if (const int k = leads(u, to, path, fuel, at, depth + 1)) return k;
  }
  return 0;
}
inline bool follows(const State& from, const State& to, int8_t* at = nullptr, Step* path = nullptr) {
  if (from.game != to.game || to.n != from.n + 1) return false;
  Turn t;
  t.s = from;
  int fuel = 20000;
  return leads(t, to, path, fuel, at) > 0;
}

// ---- as letters: three cells of three kinds, two of five, or a pit ---------------------------------
inline char letter(int v) { return "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"[v]; }        // 52
inline int value(char c) { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : -1; }
inline int per(uint8_t g) { return g == MANCALA ? 1 : g == CHECKERS ? 2 : 3; }
inline int base(uint8_t g) { return g == MANCALA ? 49 : g == CHECKERS ? 5 : 3; }
inline int letters(uint8_t g) { return (cells(g) + per(g) - 1) / per(g); }
inline void pack(const State& s, char* o) {                      // room for PACKED + 1
  for (int i = 0; i < letters(s.game); i++) {
    int v = 0;
    for (int k = 0; k < per(s.game); k++) { const int j = i * per(s.game) + k; v = v * base(s.game) + (j < cells(s.game) ? s.c[j] : 0); }
    *o++ = letter(v);
  }
  *o = 0;
}
// From the air: false for anything that can't be a board after n turns.
inline bool unpack(uint8_t g, int n, const char* p, State& out) {
  State s;
  if (g >= GAMES || n < 0 || n > TURNS_MAX) return false;
  s.game = g; s.n = (uint8_t)n;
  for (int i = 0; i < letters(g); i++) {
    int v = value(p[i]), lim = 1;
    for (int k = 0; k < per(g); k++) lim *= base(g);
    if (v < 0 || v >= lim) return false;
    for (int k = per(g) - 1; k >= 0; k--, v /= base(g)) {
      const int j = i * per(g) + k, w = v % base(g);
      if (j < cells(g)) s.c[j] = (uint8_t)w; else if (w) return false;
    }
  }
  if (p[letters(g)]) return false;
  int x = 0, o = 0, all = 0;
  for (int i = 0; i < cells(g); i++) { all += s.c[i]; if (g != MANCALA) { x += sideOf(s.c[i]) == X; o += sideOf(s.c[i]) == O; } }
  if (g == REVERSI && (x + o < 4 || x + o > 4 + n || !s.c[27] || !s.c[28] || !s.c[35] || !s.c[36])) return false;
  if (g == CHECKERS && (x > 12 || o > 12 || x + o == 0)) return false;
  if (g == CHECKERS) for (int i = 0; i < 4; i++) if (s.c[i] == X || s.c[28 + i] == O) return false;      // would have been crowned
  if (g == FOUR) for (int i = 0; i < 35; i++) if (s.c[i] && !s.c[i + 7]) return false;                 // one in the air
  if (g == MANCALA && all != 48) return false;
  if (g >= FIVE && (x + o != n || x - o != (n & 1))) return false;
  out = s;
  return true;
}

}  // namespace brd
