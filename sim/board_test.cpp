// The board games' rules against published counts of the ways a game can go, and random games. sim/board_test.sh
#include "../src/boardrules.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
using namespace brd;
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
static unsigned long long perft(const Turn& t, int d) {
  if (!d) return 1;
  Step o[MOST]; unsigned long long n = 0;
  const int k = steps(t, o);
  for (int i = 0; i < k; i++) { Turn u = t; step(u, o[i]); const bool over = u.done; if (over) { Turn v; v.s = u.s; n += perft(v, d - 1); } else n += perft(u, d); }
  return n;
}
int main() {
  static const unsigned long long R[] = {1, 4, 12, 56, 244, 1396, 8200, 55092, 390216}, C[] = {1, 7, 49, 302, 1469, 7361, 36768, 179740, 845931, 3963680};
  Turn r, c; r.s = fresh(REVERSI); c.s = fresh(CHECKERS);
  for (int d = 1; d <= 8; d++) { const auto n = perft(r, d); CHECK(n == R[d], "reversi %d: %llu, not %llu", d, n, R[d]); }
  for (int d = 1; d <= 9; d++) { const auto n = perft(c, d); CHECK(n == C[d], "checkers %d: %llu, not %llu", d, n, C[d]); }
  puts("counted");
  srand(5); const clock_t t0 = clock(); int games[GAMES] = {}, ends[GAMES][3] = {}, longest = 0, passes = 0; double slow = 0;
  while (clock() - t0 < 30 * CLOCKS_PER_SEC) {
    const int g = rand() % GAMES; State s = fresh(g); games[g]++;
    while (!finished(s)) {
      Turn t; t.s = s; int k = 0; Step o[MOST];
      while (!t.done) { const int n = steps(t, o); if (!n) { CHECK(0, "game %d stuck", g); return 1; } const Step w = o[rand() % n]; passes += w.to == PASS; CHECK(step(t, w), "own step refused"); k++; }
      if (k > longest) longest = k;
      if (rand() % 8 == 0) { const clock_t a = clock(); CHECK(follows(s, t.s), "game %d: its own turn of %d steps not recognised", g, k); const double q = double(clock() - a) / CLOCKS_PER_SEC; if (q > slow) slow = q;
        State w = t.s; w.c[rand() % cells(g)] ^= 1; CHECK(!same(w, t.s) , "?"); if (g >= FIVE) CHECK(!follows(s, w), "a wrong board taken"); }
      char p[PACKED + 1]; State u; pack(t.s, p); CHECK(unpack(g, t.s.n, p, u) && same(u, t.s), "game %d turn %d: %s", g, t.s.n, p);
      p[rand() % letters(g)] = (char)(rand() % 127 + 1); unpack(g, t.s.n, p, u);
      s = t.s; CHECK(s.n <= TURNS_MAX, "too long");
    }
    ends[g][winner(s)]++;
  }
  for (int g = 0; g < GAMES; g++) printf("game %d: %d played, draws %d x %d o %d\n", g, games[g], ends[g][0], ends[g][1], ends[g][2]);
  printf("longest turn %d steps, %d passes, slowest look %.3f s\n%s\n", longest, passes, slow, bad ? "FAILED" : "all good");
  return bad != 0;
}
