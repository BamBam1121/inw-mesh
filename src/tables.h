// A board game in a chat, a channel's too: what is written in the messages, and where a game stands,
// told from the chat alone. Knows no screen, radio or flash.
//
// Every message holds the whole board, so nothing is kept but the chat itself: whoever reads it has the
// game, the ones who only watch as well, and one lost message is made good by the next.
//   Reversi, move 5. Your turn! [SQR 1f3a90c2 5 AAAAAAAAAEN...]       - behind the number: I give up
// Connect Four and tic-tac-toe are written as matchrules.h does. In a channel there are only names, no
// keys. x is who invites. o is who answers first; when two do, x's moves say which one it was: behind the
// number, = and a mark made of the name of o (two may answer with the same move).
#pragma once
#include "boardrules.h"
#include "matchrules.h"
#include <stdio.h>

namespace table {

inline const char* nameOf(uint8_t g) {
  static const char* const N[] = {"Reversi", "Checkers", "Mancala", "Five in a Row", "Connect Four", "Tic-tac-toe"};
  return N[g < brd::GAMES ? g : 0];
}
struct Msg { brd::State s; uint32_t id = 0; bool quit = false; int with = -1; };       // with: the mark of o, -1 none
inline int markOf(const char* name) {                            // 12 bits, as three hex digits
  uint32_t h = 2166136261u;
  for (; *name; name++) h = (h ^ (uint8_t)*name) * 16777619u;
  return (int)((h ^ h >> 12 ^ h >> 24) & 0xfff);
}

inline int hexOf(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
inline const char* parse(const char* text, Msg& m) {
  // The mark is taken out first: what is left is as matchrules.h writes it.
  char bare[164];
  int with = -1;
  const char* at = text ? strrchr(text, '[') : nullptr;
  if (at && strnlen(text, 200) <= 160 && (at = strchr(at, '=')) && strlen(at) > 4) {
    if (strchr(at + 4, '=')) return nullptr;         // one only: a text full of them would go as deep as it is long
    with = 0;
    for (int i = 1; i <= 3; i++) { const int v = hexOf(at[i]); if (v < 0) return nullptr; with = with << 4 | v; }
    const size_t n = (size_t)(at - text);
    memcpy(bare, text, n); strcpy(bare + n, at + 4);
    const char* t = parse(bare, m);
    if (!t || m.with >= 0 || !(m.s.n & 1) || m.s.n < 3 || m.quit) return nullptr;
    m.with = with;
    return text + (t - bare);
  }
  match::Msg old;
  if (const char* tag = match::parse(text, old)) {
    if (old.flag == '?') return nullptr;
    Msg r;
    r.s.game = old.b.kind == match::FOUR ? brd::FOUR : brd::THREE;
    r.s.n = old.b.n; r.id = old.id; r.quit = old.flag == '-';
    memcpy(r.s.c, old.b.c, brd::cells(r.s.game));
    m = r;
    return tag;
  }
  const size_t len = text ? strnlen(text, 200) : 0;
  if (len < 20 || len > 160 || text[len - 1] != ']') return nullptr;
  const char* const tag = strrchr(text, '[');
  if (!tag || strncmp(tag, "[SQ", 3)) return nullptr;
  const char* const k = strchr("RCMF", tag[3]);
  if (!tag[3] || !k || tag[4] != ' ') return nullptr;
  const char* p = tag + 5;
  Msg r;
  for (int i = 0; i < 8; i++, p++) {
    const int v = hexOf(*p);
    if (v < 0) return nullptr;
    r.id = r.id << 4 | (uint32_t)v;
  }
  if (!r.id || *p++ != ' ' || *p < '1' || *p > '9') return nullptr;
  int n = 0;
  for (int i = 0; i < 3 && *p >= '0' && *p <= '9'; i++) n = n * 10 + *p++ - '0';
  if (*p == '-') { r.quit = true; p++; }
  if (*p++ != ' ') return nullptr;
  char b[brd::PACKED + 1];
  const uint8_t g = (uint8_t)(k - "RCMF" + brd::REVERSI);
  const size_t want = brd::letters(g);
  if (strlen(p) != want + 1) return nullptr;
  memcpy(b, p, want); b[want] = 0;
  if (!brd::unpack(g, n, b, r.s)) return nullptr;
  m = r;
  return tag;
}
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
// o: who x plays with, in a channel. At most 110 characters: a channel puts a name of up to 32 before it, and 160 is all there is.
inline void write(const brd::State& s, uint32_t id, bool quit, bool chan, char* out, size_t cap, const char* o = nullptr) {
  char w[72], b[60];
  const char* nm = nameOf(s.game);
  if (quit) snprintf(w, sizeof(w), s.n > 1 ? "%s: I give up, you win." : "%s: never mind.", nm);
  else if (s.n == 1) snprintf(w, sizeof(w), chan ? "Who plays %s with me? (Squatch Mesh game)" : "Play %s with me? (Squatch Mesh game)", nm);
  else if (!brd::finished(s)) snprintf(w, sizeof(w), "%s, move %d. Your turn!", nm, s.n);
  else { const uint8_t v = brd::winner(s); snprintf(w, sizeof(w), "%s, move %d. %s", nm, s.n, !v ? "A draw!" : v == brd::turnOf(s) ? "You win!" : "I win!"); }
  if (s.game >= brd::FOUR) {
    match::Board o;
    o.kind = s.game == brd::FOUR ? match::FOUR : match::THREE; o.n = s.n;
    memcpy(o.c, s.c, brd::cells(s.game));
    match::boardText(o, b);
  } else brd::pack(s, b);
  char mk[8] = "";
  if (quit) strcpy(mk, "-");
  else if (chan && o && *o && (s.n & 1) && s.n >= 3) snprintf(mk, sizeof(mk), "=%03x", (unsigned)markOf(o));
  snprintf(out, cap, "%s [SQ%c %08lx %d%s %s]", w, "RCMF4T"[s.game], (unsigned long)id, s.n, mk, b);
}

// ---- where a game stands ---------------------------------------------------------------------------
// The chat is read from its oldest message on: hear() each. `mine`: sent from here.
struct Game {
  uint32_t id = 0;                    // 0: nothing heard of it
  brd::State s;
  char x[24] = "", o[24] = "";        // "": not known (yet)
  uint8_t me = brd::NONE;           // NONE: only watching
  uint8_t quit = brd::NONE;         // who gave up
  bool late = false;                  // I answered, someone else was first
  int with = -1;                      // the mark of o, once x has said it
};
inline bool over(const Game& g) { return g.quit || brd::finished(g.s); }
inline bool myTurn(const Game& g) { return g.id && !over(g) && g.me && brd::turnOf(g.s) == g.me; }
inline bool open(const Game& g) { return g.id && g.s.n == 1 && !g.quit && g.me != brd::X; }      // anyone may still answer
inline uint8_t won(const Game& g) { return g.quit ? (uint8_t)(3 - g.quit) : brd::finished(g.s) ? brd::winner(g.s) : (uint8_t)brd::NONE; }

// who: the sender, this node's own name too.
inline bool hear(Game& g, const Msg& m, const char* who, bool mine) {
  using namespace brd;
  const uint8_t by = m.s.n & 1 ? X : O;                             // whose move the board ends with
  auto named = [&](uint8_t side) { return side == X ? g.x : g.o; };
  auto set = [&](uint8_t side) { snprintf(side == X ? g.x : g.o, sizeof(g.x), "%s", who); if (mine) g.me = side; else if (g.me == side) g.me = NONE; };
  auto is = [&](uint8_t side) { return mine ? g.me == side : g.me != side && !strcmp(named(side), who); };
  if (!g.id) {
    g.id = m.id; g.s = m.s;
    if (m.quit) { if (m.s.n == 1) { set(X); g.quit = X; } else return true; }     // of a game not seen, who gave up isn't told
    else { set(by); g.with = m.with; }
    return true;
  }
  if (m.id != g.id || m.s.game != g.s.game) return false;
  if (m.quit) {
    const uint8_t side = is(X) ? X : is(O) ? O : NONE;
    if (!side || over(g) || m.s.n + 1 < g.s.n) return false;
    g.quit = side;
    return true;
  }
  // The one x plays with, whose answer came here second or not at all: it is theirs, not the first one's.
  if (by == O && g.with >= 0 && !*g.o && markOf(who) == g.with && !is(X) && m.s.n <= g.s.n) { set(O); return true; }
  if (m.s.n <= g.s.n || over(g)) return false;                     // a repeat, late, or a second answer to the invitation
  if (*named(by) || g.me == by) { if (!is(by)) return false; }      // that side is someone else's
  else if (is(3 - by)) return false;                               // nobody plays against themself
  else if (by == O && g.with >= 0 && markOf(who) != g.with) return false;
  const bool other = by == X && m.with >= 0 && *g.o && markOf(g.o) != m.with;      // x plays with someone else
  // Who plays knows every move, so only the next one can come: no board from nowhere ends my game or
  // takes my turn. Who watches may have missed some, but the first answer is move 2.
  if (!other && g.me && m.s.n != g.s.n + 1) return false;
  if (by == O && g.s.n == 1 && m.s.n != 2) return false;
  const bool next = m.s.n == g.s.n + 1 && follows(g.s, m.s);
  if (other) {
    if (g.me == O) { g.me = NONE; g.late = true; }
    g.o[0] = 0;
  } else if (!next && m.s.n == g.s.n + 1) return false;            // not a move that can be made
  g.s = m.s;
  if (by == X && m.with >= 0) g.with = m.with;
  set(by);
  return true;
}

}  // namespace table
