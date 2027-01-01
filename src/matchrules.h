// Two people, one board, over the mesh: the rules and what is written in the messages.
// Nothing here knows a screen, a radio or a flash: any board can take this file as it is
// (matches.cpp is the screens and the sending).
//
// One direct message a move. Words first, for whoever has no such firmware, and at its end
// the whole state in brackets:
//   Connect Four, move 5: column 3. Your turn! [SQ4 1f3a90c2 5 x/xo/x/o///]
//                                                 | |        | the board after the move
//                                                 | |        how many moves are on it, then ? or - (below)
//                                                 | the game: drawn by lot by who starts it
//                                                 4 Connect Four, T tic-tac-toe
// The one who invites is x and makes the first move in the invitation itself, so x has the odd
// moves. Connect Four: a column at a time, from the left, each from the bottom up. Tic-tac-toe:
// the nine squares as one reads, a dot for an empty one.
//   ?  the same state, and please send yours again      -  the same state, and I give up (or: no thanks)
// A message is only taken when it is the move that comes next on the board we have. So one that
// comes twice, late or out of turn changes nothing, and a lost one is sent again as it was.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace match {

enum Kind : uint8_t { FOUR = 0, THREE, KINDS };
enum : uint8_t { NONE = 0, X = 1, O = 2 };
constexpr int CELLS = 42, TEXT_MAX = 150;           // MeshCore takes 160 bytes; the last tries of a long one take less

inline const char* nameOf(uint8_t k) { return k == FOUR ? "Connect Four" : "Tic-tac-toe"; }
inline int cols(uint8_t k) { return k == FOUR ? 7 : 3; }
inline int rows(uint8_t k) { return k == FOUR ? 6 : 3; }
inline int spots(uint8_t k) { return k == FOUR ? 7 : 9; }     // what a move picks from: a column, a square

struct Board {
  uint8_t kind = FOUR, n = 0;                       // n: moves made
  uint8_t c[CELLS] = {};                            // row by row from the top
};
inline uint8_t turnOf(const Board& b) { return b.n & 1 ? O : X; }
inline int cellCount(const Board& b) { return cols(b.kind) * rows(b.kind); }

// Four (three) in a row: whose, and which cells. NONE: nobody's yet.
inline uint8_t winner(const Board& b, uint8_t* line = nullptr) {
  static const int8_t DX[4] = {1, 0, 1, 1}, DY[4] = {0, 1, 1, -1};
  const int nx = cols(b.kind), ny = rows(b.kind), need = b.kind == FOUR ? 4 : 3;
  for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) {
    const uint8_t who = b.c[y * nx + x];
    if (!who) continue;
    for (int d = 0; d < 4; d++) {
      const int ex = x + DX[d] * (need - 1), ey = y + DY[d] * (need - 1);
      if (ex >= nx || ey < 0 || ey >= ny) continue;
      int k = 1;
      while (k < need && b.c[(y + DY[d] * k) * nx + x + DX[d] * k] == who) k++;
      if (k < need) continue;
      if (line) for (int i = 0; i < need; i++) line[i] = (uint8_t)((y + DY[d] * i) * nx + x + DX[d] * i);
      return who;
    }
  }
  return NONE;
}
inline bool finished(const Board& b) { return b.n >= cellCount(b) || winner(b); }

// The cell a move at this spot fills; -1: it can't be made.
inline int landing(const Board& b, int spot) {
  if (spot < 0 || spot >= spots(b.kind)) return -1;
  if (b.kind != FOUR) return b.c[spot] ? -1 : spot;
  for (int y = rows(FOUR) - 1; y >= 0; y--) if (!b.c[y * 7 + spot]) return y * 7 + spot;
  return -1;
}
inline bool play(Board& b, int spot) {
  const int at = finished(b) ? -1 : landing(b, spot);
  if (at < 0) return false;
  b.c[at] = turnOf(b);
  b.n++;
  return true;
}
inline bool same(const Board& a, const Board& b) { return a.kind == b.kind && a.n == b.n && !memcmp(a.c, b.c, sizeof(a.c)); }
// The spot that leads from a to b in one move of whoever's turn it is; -1: no move does.
inline int stepBetween(const Board& a, const Board& b) {
  if (a.kind != b.kind || b.n != a.n + 1) return -1;
  for (int s = 0; s < spots(a.kind); s++) { Board t = a; if (play(t, s) && same(t, b)) return s; }
  return -1;
}

// ---- the message -------------------------------------------------------------------------------
struct Msg { Board b; uint32_t id = 0; char flag = 0; };

inline void boardText(const Board& b, char* o) {
  static const char S[] = ".xo";
  if (b.kind == FOUR) {
    for (int x = 0; x < 7; x++) {
      for (int y = 5; y >= 0 && b.c[y * 7 + x]; y--) *o++ = S[b.c[y * 7 + x]];
      if (x < 6) *o++ = '/';
    }
  } else for (int i = 0; i < 9; i++) *o++ = S[b.c[i]];
  *o = 0;
}

// Where the bracket starts, if a message has one that is right in every character. What comes
// from the air is not to be trusted: nothing is taken from it before all of it has been read.
inline const char* parse(const char* text, Msg& m) {
  if (!text) return nullptr;
  const size_t len = strnlen(text, 200);
  if (len < 20 || len > 160 || text[len - 1] != ']') return nullptr;
  const char* const tag = strrchr(text, '[');
  if (!tag || strncmp(tag, "[SQ", 3)) return nullptr;
  const char* p = tag + 3;
  Msg r;
  if (*p == '4') r.b.kind = FOUR; else if (*p == 'T') r.b.kind = THREE; else return nullptr;
  if (*++p != ' ') return nullptr;
  p++;
  for (int i = 0; i < 8; i++, p++) {
    const int v = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 : -1;
    if (v < 0) return nullptr;
    r.id = r.id << 4 | (uint32_t)v;
  }
  if (!r.id || *p++ != ' ') return nullptr;
  if (*p < '1' || *p > '9') return nullptr;
  int n = *p++ - '0';
  if (*p >= '0' && *p <= '9') n = n * 10 + *p++ - '0';
  if (*p == '?' || *p == '-') r.flag = *p++;
  if (*p++ != ' ') return nullptr;
  int has[3] = {};
  auto side = [](char c) { return c == 'x' ? X : c == 'o' ? O : NONE; };
  if (r.b.kind == FOUR) {
    for (int x = 0; x < 7; x++) {
      int y = 5;
      for (; side(*p); p++, y--) { if (y < 0) return nullptr; r.b.c[y * 7 + x] = side(*p); has[side(*p)]++; }
      if (*p++ != (x < 6 ? '/' : ']')) return nullptr;
    }
  } else {
    for (int i = 0; i < 9; i++, p++) { if (!side(*p) && *p != '.') return nullptr; r.b.c[i] = side(*p); has[side(*p)] += side(*p) != NONE; }
    if (*p++ != ']') return nullptr;
  }
  if (*p || has[X] + has[O] != n || has[X] - has[O] != (n & 1)) return nullptr;
  r.b.n = (uint8_t)n;
  m = r;
  return tag;
}

// The words of a message without the bracket, for the chat and the notices. False: not one of ours.
inline bool wordsOf(const char* text, char* out, size_t cap) {
  Msg m;
  const char* tag = parse(text, m);
  if (!tag || !cap) return false;
  while (tag > text && tag[-1] == ' ') tag--;
  size_t n = (size_t)(tag - text);
  if (n >= cap) n = cap - 1;
  memmove(out, text, n);
  out[n] = 0;
  return true;
}

// ---- one game, as one of the two has it -------------------------------------------------------
enum End : uint8_t { OPEN = 0, WON, LOST, DRAWN, I_QUIT, THEY_QUIT, ENDS };
struct Match {
  uint32_t id = 0;                                  // 0: none
  uint8_t pub[32] = {};                             // the other one's whole key: only their messages count
  uint8_t me = X;
  Board b;
  uint8_t end = OPEN;
  int8_t last = -1;                                 // the cell filled last
  bool wanted = false;                              // they asked for our last one again
  uint32_t hist = 0, ts = 0;                        // our last message in the history; when something last happened
};
inline bool myTurn(const Match& m) { return m.end == OPEN && turnOf(m.b) == m.me; }
inline bool lastMine(const Match& m) { return m.b.n && turnOf(m.b) != m.me; }
inline void settle(Match& m) {                      // is it over, by what is on the board?
  if (m.end != OPEN) return;
  if (const uint8_t w = winner(m.b)) m.end = w == m.me ? WON : LOST;
  else if (m.b.n >= cellCount(m.b)) m.end = DRAWN;
}
inline bool move(Match& m, int spot) {
  if (!myTurn(m)) return false;
  const int at = landing(m.b, spot);
  if (!play(m.b, spot)) return false;
  m.last = (int8_t)at; m.wanted = false;
  settle(m);
  return true;
}

// The message that says how it stands. flag: 0 a move (or the last one again), '?' or '-'.
inline void write(const Match& m, char flag, char* out, size_t cap) {
  char board[52], w[96], at[24], f[2] = {flag, 0};
  const char* nm = nameOf(m.b.kind);
  boardText(m.b, board);
  if (m.b.kind == FOUR) snprintf(at, sizeof(at), "column %d", m.last % 7 + 1);
  else snprintf(at, sizeof(at), "square %d", m.last + 1);
  if (flag == '?') snprintf(w, sizeof(w), "%s: I have %d move%s. Please send your last one again.", nm, m.b.n, m.b.n == 1 ? "" : "s");
  else if (flag == '-') snprintf(w, sizeof(w), m.b.n > 1 ? "%s: I give up, you win." : m.me == O ? "%s: no thanks." : "%s: never mind, another time.", nm);
  else if (m.b.n == 1) snprintf(w, sizeof(w), "Play %s with me? I start: %s. (Squatch Mesh game)", nm, at);
  else snprintf(w, sizeof(w), "%s, move %d: %s. %s", nm, m.b.n, at, m.end == WON ? "I win!" : m.end == DRAWN ? "A draw!" : "Your turn!");
  snprintf(out, cap, "%s [SQ%c %08lx %d%s %s]", w, m.b.kind == FOUR ? '4' : 'T', (unsigned long)m.id, m.b.n, f, board);
}

// A message from the one this game is with (the caller looked it up by their key and its id).
// What it changed; IGNORED: nothing, as with a late, doubled or impossible one.
enum Heard : uint8_t { IGNORED = 0, INVITED, MOVED, ASKED, NUDGED, QUIT };
inline Heard hear(Match& m, const Msg& g) {
  if (g.id != m.id || g.b.kind != m.b.kind) return IGNORED;
  const bool level = same(g.b, m.b);
  const bool behind = lastMine(m) && stepBetween(g.b, m.b) >= 0;          // they never got our last move
  const int next = lastMine(m) ? stepBetween(m.b, g.b) : -1;
  if (!level && !behind && next < 0) return IGNORED;
  if (m.end == I_QUIT) {                            // they play on: that we gave up never got there
    if (g.flag == '-' || (next < 0 && g.flag != '?')) return IGNORED;
    m.wanted = true;
    return ASKED;
  }
  bool moved = false;
  if (next >= 0 && m.end == OPEN) {
    m.last = (int8_t)landing(m.b, next);
    m.b = g.b;
    m.wanted = false;
    moved = true;
    settle(m);
  }
  if (g.flag == '-' && m.end == OPEN) { m.end = THEY_QUIT; m.wanted = false; return QUIT; }
  if (moved) return MOVED;
  if (g.flag != '?') return IGNORED;
  if (behind) { m.wanted = true; return ASKED; }
  return myTurn(m) ? NUDGED : IGNORED;
}
// The first of a game we don't know: only an invitation can be, one move on the board.
inline bool invited(Match& m, const Msg& g, const uint8_t* pub) {
  if (g.b.n != 1 || g.flag == '-') return false;
  m = Match();
  m.id = g.id; m.me = O; m.b = g.b;
  memcpy(m.pub, pub, 32);
  for (int i = 0; i < cellCount(g.b); i++) if (g.b.c[i]) m.last = (int8_t)i;
  return true;
}

// ---- kept ------------------------------------------------------------------------------------------
struct Kept { uint32_t id, hist, ts; uint8_t pub[32], kind, me, end, wanted; int8_t last; uint8_t c[11]; };     // four cells a byte
static_assert(sizeof(Kept) == 60, "as it lies in the flash");
inline Kept pack(const Match& m) {
  Kept k;
  memset(&k, 0, sizeof(k));
  k.id = m.id; k.hist = m.hist; k.ts = m.ts; k.kind = m.b.kind; k.me = m.me; k.end = m.end; k.wanted = m.wanted; k.last = m.last;
  memcpy(k.pub, m.pub, 32);
  for (int i = 0; i < CELLS; i++) k.c[i / 4] |= (uint8_t)(m.b.c[i] << (i % 4 * 2));
  return k;
}
inline bool unpack(const Kept& k, Match& out) {       // no to what can't be
  Match m;
  if (!k.id || k.kind >= KINDS || (k.me != X && k.me != O) || k.end >= ENDS) return false;
  m.id = k.id; m.hist = k.hist; m.ts = k.ts; m.b.kind = k.kind; m.me = k.me; m.wanted = k.wanted == 1;
  memcpy(m.pub, k.pub, 32);
  int has[4] = {};
  for (int i = 0; i < CELLS; i++) { const uint8_t v = k.c[i / 4] >> (i % 4 * 2) & 3; m.b.c[i] = v; has[v]++; if (v && i >= cellCount(m.b)) return false; }
  const int n = has[X] + has[O];
  if (has[3] || !n || has[X] - has[O] != (n & 1)) return false;
  if (k.kind == FOUR) for (int i = 0; i < 35; i++) if (m.b.c[i] && !m.b.c[i + 7]) return false;      // one in the air
  m.b.n = (uint8_t)n;
  m.last = k.last >= 0 && k.last < cellCount(m.b) && m.b.c[k.last] ? k.last : -1;
  settle(m);
  if (m.end == OPEN && (k.end == I_QUIT || k.end == THEY_QUIT)) m.end = k.end;
  out = m;
  return true;
}

}  // namespace match
