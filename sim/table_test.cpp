// Games in a chat between several people who each hear only some of it. sim/table_test.sh
#include "../src/tables.h"
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>
using namespace table;
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { if (bad++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } } while (0)
struct Line { int by; std::string t; };
struct Dev { std::vector<Line> chat; };
static Game stands(const Dev& d, int me, uint32_t id) { Game g; for (auto& l : d.chat) { Msg m; if (parse(l.t.c_str(), m) && m.id == id) { char w[24]; snprintf(w, 24, "node %d", l.by); hear(g, m, w, l.by == me); } } return g; }
static std::string turn(const brd::State& s, uint32_t id, const char* with = nullptr) { brd::Turn t; t.s = s; brd::Step o[brd::MOST]; while (!t.done) { const int n = steps(t, o); step(t, o[rand() % n]); } char b[200]; write(t.s, id, false, true, b, sizeof b, with); return b; }
int main() {
  srand(11); size_t longest = 0; int played[6] = {}, races = 0, lost = 0, lateSeen = 0; const clock_t t0 = clock();
  for (int k = 0; clock() - t0 < 15 * CLOCKS_PER_SEC; k++) {
    const int g = k % 6; const uint32_t id = 0x1000 + k; Dev d[4]; const int drop = k % 3 ? 0 : 25;
    auto post = [&](int by, const std::string t) { longest = t.size() > longest ? t.size() : longest; for (int i = 0; i < 4; i++) { if (i != by && rand() % 100 < drop) { lost++; continue; } d[i].chat.push_back({by, t}); } };
    post(0, turn(brd::fresh(g), id));
    for (int i = 1; i < 4; i++) if (!d[i].chat.empty()) CHECK(open(stands(d[i], i, id)), "no play button");
    CHECK(!open(stands(d[0], 0, id)), "I could answer myself");
    const bool race = k % 5 == 0 && !drop;
    if (race) {                                                   // 1 and 2 press play at once; x hears 2 first
      races++; const std::string a = turn(stands(d[1], 1, id).s, id), b = k % 2 ? a : turn(stands(d[2], 2, id).s, id);     // half of them the same move
      d[0].chat.push_back({2, b}); d[0].chat.push_back({1, a}); d[1].chat.push_back({1, a}); d[1].chat.push_back({2, b}); d[2].chat.push_back({2, b}); d[2].chat.push_back({1, a}); d[3].chat.push_back({1, a}); d[3].chat.push_back({2, b});
    }
    int idle = 0;
    while (idle < 1200) {
      const int p = race ? (rand() % 2 ? 0 : 2) : rand() % 2; Game s = stands(d[p], p, id);
      if (over(s)) break;
      if (!s.id) { d[p].chat.push_back(d[0].chat[0]); continue; }  // "send again"
      if (p == 1 && open(s)) { post(1, turn(s.s, id)); idle = 0; continue; }
      if (myTurn(s)) { post(p, turn(s.s, id, s.o)); idle = 0; }
      else if (++idle % 6 == 0) for (int i = (int)d[p].chat.size() - 1; i >= 0; i--) if (d[p].chat[i].by == p) { post(p, d[p].chat[i].t); break; }       // the last one again
      if (rand() % 500 == 0) { char b[200]; const Game q = stands(d[p], p, id); if (q.me && !over(q) && q.s.n > 1) { write(q.s, id, true, true, b, sizeof b); post(p, b); } }
    }
    const int q = race ? 2 : 1; const Game a = stands(d[0], 0, id), b = stands(d[q], q, id);
    CHECK(over(a) || over(b), "game %d never ended (n %d, %d)", g, a.s.n, b.s.n);
    if (!drop) for (int i = 0; i < 4; i++) { const Game c = stands(d[i], i, id); CHECK(over(c) && same(c.s, a.s) && won(c) == won(a) && !strcmp(c.x, "node 0") , "node %d sees another game", i); }
    if (!drop && a.s.n > 2) { const Game c = stands(d[3], 3, id); CHECK(!c.me && !strcmp(c.o, race ? "node 2" : "node 1"), "who plays: %s", c.o); }
    if (race && a.s.n > 2) { const Game c = stands(d[1], 1, id); CHECK(c.late && !c.me, "the slower one still plays"); lateSeen += c.late; }
    played[g]++;
  }
  // an outsider can't move for them, nor what isn't a move
  { Game g; Msg m; char b[200]; const std::string i = turn(brd::fresh(0), 7); parse(i.c_str(), m); hear(g, m, "A", false); const std::string j = turn(g.s, 7); parse(j.c_str(), m); hear(g, m, "B", false);
    const std::string k = turn(g.s, 7); parse(k.c_str(), m); CHECK(!hear(g, m, "C", false) && !hear(g, m, "B", false) && hear(g, m, "A", false), "sides"); write(g.s, 7, true, true, b, sizeof b); parse(b, m); CHECK(!hear(g, m, "C", false) && hear(g, m, "B", false) && won(g) == brd::X, "giving up"); }
  // boards from nowhere (the attacks of 31 Dec): an invitation or a game can't be ended or a turn taken with one
  for (int me = 0; me < 3; me++) {
    Game g; Msg m; char b[200]; const std::string i = turn(brd::fresh(brd::REVERSI), 9); parse(i.c_str(), m); hear(g, m, "A", me == 0);
    brd::State w; w.n = 60; for (auto& c : w.c) c = 0; for (int k = 0; k < 64; k++) w.c[k] = brd::O; write(w, 9, false, true, b, sizeof b);
    CHECK(parse(b, m) && !hear(g, m, "Z", false) && g.s.n == 1, "an invitation ended by a made-up board (%d)", me);
    const std::string j = turn(g.s, 9); parse(j.c_str(), m); CHECK(hear(g, m, "B", me == 1), "the real answer");
    if (me < 2) { w.n = me ? 61 : 62; write(w, 9, false, true, b, sizeof b); CHECK(parse(b, m) && !hear(g, m, me ? "A" : "B", false) && g.s.n == 2, "my turn taken (%d)", me);
      w.n = me ? 5 : 4; if (parse((write(w, 9, false, true, b, sizeof b), b), m)) CHECK(!hear(g, m, me ? "A" : "B", false), "two moves at once (%d)", me); }
  }
  { std::string bomb = "["; for (int i = 0; i < 39; i++) bomb += "=000"; Msg m; CHECK(!parse((bomb + "xx").c_str(), m), "marks"); }
  std::vector<std::string> base; for (int g = 0; g < 6; g++) base.push_back(turn(brd::fresh(g), 0xabcdef01));
  int ok = 0; for (int i = 0; i < 3000000; i++) { std::string s = base[i % 6]; for (int k = rand() % 4; k >= 0; k--) s[rand() % s.size()] = (char)(rand() % 255 + 1); Msg m; if (parse(s.c_str(), m)) { ok++; brd::Turn t; t.s = m.s; brd::Step o[brd::MOST]; const int n = steps(t, o); if (n < 0 || n > brd::MOST) CHECK(0, "steps"); if (n) step(t, o[rand() % n]); } }
  printf("played"); for (int g : played) printf(" %d", g); printf(", %d races (%d told they were late), %d messages lost, longest %d, %d spoilt ones still boards\n%s\n", races, lateSeen, lost, (int)longest, ok, bad ? "FAILED" : "all good");
  CHECK(longest <= 126, "too long"); return bad != 0;
}
