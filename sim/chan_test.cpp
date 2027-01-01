// Board games in a channel (src/tableview.cpp, src/tables.h): the device played by its keys and its
// glass, the others in the channel by the rules alone.   sim/run_on_laptop.sh [--tdeck] chan
#include <string>
#include <vector>
#include "sim.h"
#include "app.h"
#include "ui.h"
#include "node.h"
#include "history.h"
#include "tables.h"
#include "tableview.h"
#include "walk.h"

View* makeHomeView();

namespace {
using namespace table;
int bad = 0;
void ok(bool v, const char* what) { printf("%s  %s\n", v ? "pass" : "FAIL", what); if (!v) bad++; }
void idle(int ms) { for (int t = 0; t < ms; t += 20) { sim::advance(20); nav.tick(); } nav.cancelTransition(); }
// The menu of what is open. A chat on the pager has none: there it is the newest message's.
void openMenu() { if (!nav.top()->menuKey()) { nav.top()->rotate(-1); idle(100); nav.top()->press(); } }
void clear() { while (nav.depth() > 1) nav.pop(); nav.cancelTransition(); nav.tick(); }
std::string words() { std::string s; nav.cancelTransition(); probe::heard = &s; nav.compose(); probe::heard = nullptr; return s; }
bool says(const char* w) { return words().find(w) != std::string::npos; }
bool pick(const char* label) {
  words(); nav.top()->key(label[0]); words();
  for (int i = 0; i < 40; i++) { if (probe::menuRow() == label) { nav.top()->press(); idle(600); return true; } nav.top()->rotate(1); idle(60); words(); }
  printf("      no row \"%s\"\n", label);
  return false;
}
std::vector<std::string> air;
void onChan(uint8_t, const char* text, uint32_t id) { air.push_back(text); history.setStatus(id, ST_SENT); }
ConvKey K;
uint32_t seed = 9;
uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
std::string comes(const char* who, const std::string& text) {
  const uint32_t id = history.add(K, 0, ST_RECV, who, text.c_str(), app::now(), 1, 26);
  char say[96] = ""; uint32_t g = 0;
  const bool r = received(*history.find(id), say, sizeof(say), g);
  return r ? say : "not a game";
}
std::string turn(const brd::State& s, uint32_t id, const char* with = nullptr) {
  brd::Turn t; t.s = s; brd::Step o[brd::MOST];
  while (!t.done) { const int n = steps(t, o); if (!n) return ""; step(t, o[rnd(n)]); }
  char b[200]; write(t.s, id, false, true, b, sizeof(b), with); return b;
}
Msg read(const std::string& s) { Msg g; g.s.n = 99; if (!parse(s.c_str(), g)) { printf("FAIL  can't read back: %s\n", s.c_str()); bad++; } return g; }
// The device makes a whole turn with its keys: some steps on, then Enter.
bool mine() { const size_t n = air.size(); for (int i = 0; i < 30 && air.size() == n; i++) { for (int k = rnd(6); k > 0; k--) nav.top()->rotate(1); nav.top()->press(); idle(60); } return air.size() == n + 1; }
}

int chanTest(void (*shotTo)(const char*)) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  app::applyTheme();
  nav.push(makeHomeView());
  auto shot = [&](const char* n) { nav.cancelTransition(); nav.compose(); shotTo(n); };
  clear();
  K = ConvKey::channel(g_node->channels[1].channel.secret);
  g_node->onChan = onChan;
  const char* const tag = "RCMF4T";
  for (uint8_t g = 0; g < brd::GAMES; g++) {
    // Someone asks the channel, I press play on the message, and we play it out.
    const uint32_t id = 0x500 + g;
    const std::string inv = turn(brd::fresh(g), id);
    printf("-- %s: %s\n", nameOf(g), inv.c_str());
    ok(comes("Ridge Runner", inv).find("wants to play") == 0, "the invitation is told of");
    app::openThreadForChannel(1); idle(1500);
    ok(says("Play") && !says("[SQ"), "the message has a play button and no board text");
    if (g == 0) shot("chat");
    history.markRead(K); clear(); app::openThreadForChannel(1); idle(600); nav.top()->rotate(-1); idle(100); nav.top()->press(); idle(600);
    if (g == 0) shot("menu");
    ok(says("play"), "its menu has play");
    for (int i = 0; i < 2 && !watching(K, id); i++) { nav.top()->press(); idle(600); }      // on glass the first only shows the highlight
    ok(watching(K, id), "play opens the game");
    shot((std::string("join_") + tag[g]).c_str());
    size_t n = air.size();
    ok(mine() && read(air.back()).s.n == 2, "my move is the answer");
    if (air.size() == n) { shot("stuck"); return 1; }
    Msg m = read(air.back());
    int turns = 2; bool good = true;
    while (!brd::finished(m.s) && turns < 200) {
      const std::string t = turn(m.s, id, g_node->name());
      if (turns == 2) comes("Someone Else", turn(read(inv).s, id));       // too late: nothing changes
      comes("Ridge Runner", t); m = read(t); turns++; idle(60);
      if (turns == 9) shot((std::string("mid_") + tag[g]).c_str());
      if (brd::finished(m.s)) break;
      if (!mine()) { good = false; printf("      stuck at move %d\n", turns); shot("stuck"); break; }
      const Msg a = read(air.back());
      good &= brd::follows(m.s, a.s); m = a; turns++;
    }
    ok(good && brd::finished(m.s), "played to its end by the keys"); idle(100);
    ok(says("won") || says("draw"), "and it says how it ended");
    shot((std::string("end_") + tag[g]).c_str());
    n = air.size(); nav.top()->press(); idle(200); ok(air.size() == n, "nothing more is sent"); clear();
  }
  {   // I ask; two answer at once; the first is who I play; a third only watches
    app::openThreadForChannel(1); idle(600); openMenu(); idle(600);
    ok(pick("play a game"), "the channel's menu has it"); shot("with"); ok(pick("Reversi"), "and the games");
    const size_t n = air.size(); ok(mine() && air.size() == n + 1, "my first move asks the channel"); shot("asked");
    const Msg q = read(air.back()); const std::string same = turn(q.s, q.id);
    ok(comes("Kestrel", same).find("your turn") != std::string::npos, "the first answer is my turn");
    ok(comes("Slow Joe", same).empty(), "the second isn't told of");
    idle(60); ok(says("Kestrel") && !says("Slow Joe"), "I play the first"); ok(mine(), "I go on");
    const Msg r = read(air.back()); ok(r.with == markOf("Kestrel"), "and say who with"); clear();
  }
  {   // I answer at once as another does, with the same move, and the other was first
    const std::string inv = turn(brd::fresh(brd::FIVE), 0x900); comes("Ridge Runner", inv);
    open(K, 0x900); idle(200); ok(mine(), "I answer");
    comes("Kestrel", air.back());
    comes("Ridge Runner", turn(read(air.back()).s, 0x900, "Kestrel")); idle(100);
    ok(says("Watching") && says("someone else"), "someone else was first: I am told"); shot("late");
    const size_t n = air.size(); nav.top()->press(); idle(200); ok(air.size() == n, "and can't move"); clear();
  }
  {   // others' game: no notice, a look at it is there
    const std::string a = turn(brd::fresh(brd::CHECKERS), 0xa00), b = turn(read(a).s, 0xa00); comes("Ridge Runner", a);
    ok(comes("Kestrel", b).empty(), "others' moves are not told of"); history.markRead(K); app::openThreadForChannel(1); idle(800); ok(says("Watch"), "but can be watched"); shot("watch_chat"); clear();
    ok(comes("Kestrel", "just words [SQR zz]") == "not a game", "words stay words");
  }
  {   // what was found before the first beta
    std::string bomb = "["; for (int i = 0; i < 39; i++) bomb += "=000";
    Msg g; ok(!parse(bomb.c_str(), g) && !parse(("x [SQR 00000001 3=000=000 " + std::string(22, 'A') + "]").c_str(), g), "a text full of marks is no game");
    app::openThreadForChannel(1); idle(600); openMenu(); idle(600); pick("play a game");
    nav.top()->key('R'); words(); for (int i = 0; i < 9 && probe::menuRow() != "Reversi"; i++) { nav.top()->rotate(1); idle(60); words(); }
    const size_t n = air.size(); nav.top()->press(); idle(100); const bool there = onTop(); nav.top()->press(); idle(100);
    ok(there && onTop() && air.size() == n, "a second press right after picking a game sends nothing");
    idle(600); nav.top()->press(); idle(100); ok(air.size() == n + 1, "a later one does"); clear(); ok(!onTop(), "and none is on top after leaving");
  }
#if BOARD_HAS_TOUCH
  {
    const std::string inv = turn(brd::fresh(brd::REVERSI), 0xb00); comes("Ridge Runner", inv);
    history.markRead(K); app::openThreadForChannel(1); idle(1500);
    auto tap = [](int x, int y) { TouchEvent e{}; e.type = TouchEvent::Tap; e.x = x; e.y = y; nav.top()->touch(e); idle(600); };
    shot("before_tap"); tap(40, L::H - 60); shot("first_tap"); printf("      depth %d\n", nav.depth());
    for (int y = L::H - 60; y > L::BODY_Y && !watching(K, 0xb00); y -= 8) { tap(40, y); if (!watching(K, 0xb00) && nav.depth() > 2) { nav.pop(); idle(200); } }
    ok(watching(K, 0xb00), "a finger on the button opens it");
    const size_t n = air.size(); const int c = (L::H - L::BODY_Y - 8) / 8;
    for (int i = 0; i < 64 && air.size() == n; i++) { tap(6 + i % 8 * c + c / 2, L::BODY_Y + 4 + i / 8 * c + c / 2); if (air.size() == n) tap(6 + i % 8 * c + c / 2, L::BODY_Y + 4 + i / 8 * c + c / 2); }
    ok(air.size() == n + 1, "tap, tap again: played"); shot("tapped"); clear();
    comes("Ridge Runner", turn(brd::fresh(brd::CHECKERS), 0xb01)); open(K, 0xb01); idle(200);
    const size_t k = air.size(); for (int i = 0; i < 64 && air.size() == k; i++) { tap(6 + i % 8 * c + c / 2, L::BODY_Y + 4 + i / 8 * c + c / 2); for (int j = 0; j < 64 && air.size() == k; j++) if (j / 8 == i / 8 - 1) tap(6 + j % 8 * c + c / 2, L::BODY_Y + 4 + j / 8 * c + c / 2); }
    ok(air.size() == k + 1, "checkers by finger: a piece, then where"); clear();
  }
#endif
  g_node->onChan = nullptr;
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad != 0;
}
