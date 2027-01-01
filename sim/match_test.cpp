// Connect Four and tic-tac-toe over the mesh (src/matches.cpp, src/matchrules.h): the device
// played by its keys, someone else by the rules alone, and the air between them as bad as air is.
//   sim/run_on_laptop.sh [--tdeck] match
#include <string>
#include <vector>
#include <Preferences.h>
#include "sim.h"
#include "app.h"
#include "ui.h"
#include "node.h"
#include "history.h"
#include "matches.h"
#include "walk.h"

View* makeHomeView();
void openGames();

namespace {
using namespace match;
int bad = 0;
void ok(bool v, const char* what) { printf("%s  %s\n", v ? "pass" : "FAIL", what); if (!v) bad++; }
void idle(int ms) { for (int t = 0; t < ms; t += 20) { sim::advance(20); nav.tick(); } nav.cancelTransition(); }
// The menu of what is open. A chat on the pager has none: there it is the newest message's.
void openMenu() { if (!nav.top()->menuKey()) { nav.top()->rotate(-1); idle(100); nav.top()->press(); } }
void clear() { while (nav.depth() > 1) nav.pop(); nav.cancelTransition(); nav.tick(); }
std::string words() { std::string s; nav.cancelTransition(); probe::heard = &s; nav.compose(); probe::heard = nullptr; return s; }
bool says(const char* w) { return words().find(w) != std::string::npos; }
bool pick(const char* label) {
  words();
  nav.top()->key(label[0]); words();       // on glass the first press or roll only shows the highlight
  for (int i = 0; i < 40; i++) {
    if (probe::menuRow() == label) { nav.top()->press(); idle(600); return true; }
    nav.top()->rotate(1); idle(60); words();
  }
  printf("      no row \"%s\"\n", label);
  return false;
}

// ---- what the device sends ----
struct Sent { uint8_t pub[32]; std::string text; uint32_t hist; };
std::vector<Sent> air;
void onDM(const uint8_t* pub, const char* text, uint32_t id) { Sent s; memcpy(s.pub, pub, 32); s.text = text; s.hist = id; air.push_back(s); }
void arrived() { if (!air.empty()) history.setStatus(air.back().hist, ST_DELIVERED); }

// As node.cpp and main.cpp take a direct message in, without the notice.
bool comes(const ContactInfo& c, const std::string& text, char* say = nullptr, uint32_t* id = nullptr) {
  char s[96]; uint32_t i = 0;
  history.add(ConvKey::contact(c.id.pub_key), 0, ST_RECV, c.name, text.c_str(), app::now(), 1, 26);
  const bool r = received(c, text.c_str(), s, sizeof(s), i);
  if (say) strcpy(say, r ? s : "");
  if (id) *id = r ? i : 0;
  return r;
}
std::string line(const Match& m, char flag = 0) { char b[200]; write(m, flag, b, sizeof(b)); return b; }
Msg read(const std::string& s) { Msg g; if (!parse(s.c_str(), g)) { printf("FAIL  can't read back: %s\n", s.c_str()); bad++; } return g; }
int games() { int n = 0; for (int i = 0; i < MAX; i++) n += at(i) != nullptr; return n; }
Match invite(uint32_t id, Kind k, int spot) { Match m; m.id = id; m.b.kind = k; m.me = X; move(m, spot); return m; }
void col(int c) { idle(520); nav.top()->key((char)('1' + c)); nav.top()->press(); idle(400); }      // a number key, then Enter
uint32_t seed = 7;
uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
void fresh() { Preferences p; p.begin("inw-match", false); p.clear(); p.end(); reload(); air.clear(); }
}

int matchTest(void (*shotTo)(const char*)) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  app::applyTheme();
  nav.push(makeHomeView());
  g_node->onDM = onDM;
  const ContactInfo trail = g_node->contacts[3], ridge = g_node->contacts[4], rpt = g_node->contacts[0], room = g_node->contacts[6];
  const uint8_t* tp = trail.id.pub_key;
  auto shot = [&](const char* n) { nav.cancelTransition(); shotTo(n); };
  char say[96];
  uint32_t id = 0;
  fresh();

  // ---- the device invites, from the contact's page; every move by its keys ----
  app::openContactDetail(tp); idle(600);
  ok(pick("play a game"), "a contact's page has \"play a game\"");
  shot("invite");
  ok(pick("Connect Four"), "Connect Four can be picked");
  shot("four_new");
  ok(air.empty() && !games(), "nothing is sent, nor kept, before the first move");
  nav.pop(); idle(200);
  ok(air.empty() && !games(), "backing out of it sends nothing");
  pick("Connect Four");
  col(3);
  ok(air.size() == 1 && games() == 1, "the first move is the invitation: one message");
  if (air.empty()) { printf("FAILED\n"); return 1; }
  printf("      %s\n", air[0].text.c_str());
  Match him;
  ok(invited(him, read(air[0].text), tp), "the other side takes it as an invitation");
  memcpy(him.pub, g_node->self_id.pub_key, 32);
  const uint32_t gid = him.id;
  shot("four_sent");
  arrived(); idle(100);
  nav.top()->press(); idle(600);
  ok(air.size() == 1, "pressing on while it is their turn sends nothing");
  shot("four_options");
  nav.pop(); idle(600);

  // He answers 3, 2, 2 while we stack column 4: we win with the fourth.
  static const int HIS[] = {2, 2, 4};
  size_t longest = 0;
  for (int i = 0; i < 3; i++) {
    move(him, HIS[i]);
    comes(trail, line(him), say); idle(500);
    if (i == 1) { shot("four_turn"); }
    ok(!strcmp(say, "Connect Four: your turn"), "his move is taken, and said");
    col(3);
    ok(air.size() == (size_t)(i + 2) && hear(him, read(air.back().text)) == MOVED, "ours is one message, and he takes it");
    arrived(); idle(100);
  }
  ok(find(tp, gid)->end == WON && him.end == LOST && same(find(tp, gid)->b, him.b), "a full game: we won, he lost, the same board on both");
  printf("      %s\n", air.back().text.c_str());
  ok(says("You won!"), "the screen says so");
  shot("four_won");
  clear();
  const size_t quiet = air.size();

  // ---- the other way round: he invites, he wins; tic-tac-toe ----
  Match he = invite(0xabc123, THREE, 4);
  ok(comes(trail, line(he), say, &id) && !strcmp(say, "wants to play Tic-tac-toe") && id == 0xabc123, "his invitation is taken");
  open(tp, id); idle(400);
  shot("three_invited");
  col(0); hear(he, read(air.back().text)); arrived();
  move(he, 2); comes(trail, line(he)); idle(400);
  shot("three_turn");
  col(1); hear(he, read(air.back().text)); arrived();
  move(he, 6); comes(trail, line(he), say); idle(500);
  ok(he.end == WON && find(tp, id)->end == LOST && !strcmp(say, "Tic-tac-toe: you lost"), "a full game the other way: he won, we lost");
  ok(air.size() == quiet + 2, "two moves of ours, two messages: nothing goes by itself");
  shot("three_lost");
  clear();

  // ---- lost, doubled, late ----
  fresh();
  he = invite(0x51, FOUR, 0);
  const std::string first = line(he);
  comes(trail, first);
  open(tp, 0x51); idle(600);
  ok(!comes(trail, first) && games() == 1, "the same invitation twice is one game");
  col(1);                                           // lost: he never hears it
  ok(comes(trail, line(he, '?'), say) && find(tp, 0x51)->wanted, "he asks again: our move is wanted");
  printf("      %s\n      %s\n", line(he, '?').c_str(), say);
  idle(200);
  const size_t before = air.size();
  shot("four_wanted");
  ok(air.size() == before, "being asked sends nothing by itself");
  openMenu(); idle(600); pick("send my last move again");
  ok(air.size() == before, "not while the last one is still on its way");
  history.setStatus(air.back().hist, ST_FAILED); idle(200);
  shot("four_failed");
  openMenu(); idle(600); pick("send my last move again");
  ok(air.size() == before + 1 && air.back().text == air[before - 1].text && !find(tp, 0x51)->wanted, "\"send again\" sends the very same");
  ok(hear(he, read(air.back().text)) == MOVED && hear(he, read(air.back().text)) == IGNORED, "he takes it once, the double changes nothing");
  arrived();
  move(he, 0); const std::string third = line(he);
  comes(trail, third); col(1); hear(he, read(air.back().text)); arrived();
  move(he, 0); const std::string fifth = line(he);
  const Board held = find(tp, 0x51)->b;
  ok(!comes(trail, third) && !comes(trail, first) && same(held, find(tp, 0x51)->b), "late ones from earlier in the game change nothing");
  ok(comes(trail, fifth) && !comes(trail, third) && !comes(trail, fifth) && find(tp, 0x51)->b.n == 5, "nor do they after the next move");
  Match skip = he; Match ours = *find(tp, 0x51); move(ours, 6); hear(skip, read(line(ours))); move(skip, 5);
  ok(!comes(trail, line(skip)) && find(tp, 0x51)->b.n == 5, "a move two ahead of our board is not taken");
  // Our turn done, his lost: we ask, he sends again.
  col(1); hear(he, read(air.back().text)); arrived(); move(he, 5);
  openMenu(); idle(600); pick("ask for the board again");
  ok(hear(he, read(air.back().text)) == ASKED, "\"ask for the board again\": he sees that his is wanted");
  printf("      %s\n", air.back().text.c_str());
  ok(comes(trail, line(he)) && same(he.b, find(tp, 0x51)->b), "and his answer puts us level");
  ok(comes(trail, line(he, '?'), say) && !strcmp(say, "Connect Four: waiting for your move") && !find(tp, 0x51)->wanted, "asked while it is our turn: only a nudge");

  // ---- a restart in the middle ----
  const Match was = *find(tp, 0x51);
  comes(ridge, line(invite(0x77, THREE, 8)));
  clear(); reload();
  const Match* back = find(tp, 0x51);
  ok(games() == 2 && back && same(back->b, was.b) && back->me == was.me && back->last == was.last && back->end == OPEN, "both games are there after a restart, as they were");
  open(tp, 0x51); idle(600); col(6);
  ok(hear(he, read(air.back().text)) == MOVED && same(he.b, find(tp, 0x51)->b), "and the game goes on");
  arrived();
  clear();
  { Preferences p; uint8_t b[1024]; p.begin("inw-match", true); const size_t n = p.getBytes("g", b, sizeof(b)); p.end();
    bool safe = true;
    for (int i = 0; i < 4000; i++) {
      uint8_t w[1024]; memcpy(w, b, n);
      for (uint32_t k = 1 + rnd(4); k--; ) w[rnd(n)] ^= 1 << rnd(8);
      p.begin("inw-match", false); p.putBytes("g", w, rnd(5) ? n : rnd(n)); p.end();
      reload();
      for (int k = 0; k < MAX; k++) if (const Match* m = at(k)) { Match t; safe &= unpack(pack(*m), t) && m->b.n >= 1 && m->b.n <= cellCount(m->b) && m->b.kind < KINDS; }
    }
    p.begin("inw-match", false); p.putBytes("g", b, n); p.end(); reload();
    ok(safe && games() == 2, "4000 damaged saves: none makes an impossible game"); }

  // ---- what isn't right is not taken ----
  fresh();
  he = invite(0x1234abcd, FOUR, 3);
  const std::string good = line(he);
  static const char* WRONG[] = {
    "", "]", "[SQ4", "hello", "Play? [SQ4 1234abcd 1 ///x///", "Play? [SQ4 1234abcd 1 ///x//]", "Play? [SQ4 1234abcd 1 ///x////]",
    "Play? [SQ4 1234abcd 2 ///x///]", "Play? [SQ4 1234abcd 01 ///x///]", "Play? [SQ4 1234abcd 1 ///o///]", "Play? [SQ4 1234abcd 1 //////]",
    "Play? [SQ4 1234ABCD 1 ///x///]", "Play? [SQ4 1234abc 1 ///x///]", "Play? [SQ4 00000000 1 ///x///]", "Play? [SQ5 1234abcd 1 ///x///]",
    "Play? [SQT 1234abcd 1 ///x///]", "Play? [SQ4 1234abcd 1 ....x....]", "Play? [SQ4 1234abcd 1! ///x///]", "Play? [SQ4 1234abcd 1 ///x///] ",
    "Play? [SQ4 1234abcd 7 xoxoxox//////]", "Play? [SQ4 1234abcd 1- ///x///]", "Play? [SQ4 1234abcd 3 x/x/o////]", "Play? [SQT 1234abcd 1 ....x...]",
    "Play? [SQT 1234abcd 1 ....x.....]", "Play? [SQ4 1234abcd 99 ///x///]", "Play? [SQ4  1234abcd 1 ///x///]"};
  bool none = true;
  for (const char* w : WRONG) if (comes(trail, w) || games()) { none = false; printf("      taken: %s\n", w); }
  ok(none, "26 malformed invitations: none is taken");
  ok(!comes(rpt, good) && !comes(room, good) && !games(), "nor one from a repeater or a room");
  comes(trail, good);
  open(tp, 0x1234abcd); idle(200); col(3);
  hear(he, read(air.back().text));
  const Board base = find(tp, 0x1234abcd)->b;
  Match cheat = he; move(cheat, 4);
  auto stays = [&](const ContactInfo& c, const std::string& s) { return !comes(c, s) && same(find(tp, 0x1234abcd)->b, base) && find(tp, 0x1234abcd)->end == OPEN; };
  ok(stays(ridge, line(cheat)) && games() == 1, "a right move, sent by someone else, is not taken");
  Match alien = cheat; alien.id++;
  ok(stays(trail, line(alien)), "nor one for a game that isn't there");
  ok(stays(trail, "x [SQ4 1234abcd 3 /x//xx///]") && stays(trail, "x [SQ4 1234abcd 3 //x/ox///]") && stays(trail, "x [SQ4 1234abcd 3 //o/xx///]") && stays(trail, "x [SQT 1234abcd 3 x..ox....]"),
     "nor one that moves what lay there, or has two at once, or another game's board");
  bool sound = true; int taken = 0;
  const std::string right = line(cheat);
  for (int i = 0; i < 60000; i++) {
    std::string w = right;
    for (uint32_t k = 1 + rnd(3); k--; ) {
      const uint32_t p = rnd(2) ? right.find('[') + rnd(right.size() - right.find('[')) : rnd(w.size());
      if (p >= w.size()) continue;
      static const char S[] = "xo./[]0123456789abcdef?- TSQ4\x01\xff";
      switch (rnd(4)) { case 0: w.erase(p, 1); break; case 1: w.insert(p, 1, S[rnd(sizeof(S) - 1)]); break; case 2: w[p] = S[rnd(sizeof(S) - 1)]; break; case 3: w = w.substr(0, p) + (rnd(2) ? "]" : ""); break; }
      if (w.empty()) break;
    }
    Match t = *find(tp, 0x1234abcd); Msg g;
    if (!parse(w.c_str(), g)) continue;
    const Board b4 = t.b;
    const Heard h = hear(t, g);
    if (h == IGNORED) sound &= same(t.b, b4) && t.end == OPEN;
    else { taken++; sound &= h == QUIT || h == ASKED || (h == MOVED && stepBetween(b4, t.b) >= 0); }
  }
  ok(sound, "60000 spoilt messages: the board only ever takes a legal next move");
  printf("      (%d of them still said one)\n", taken);
  std::string big(158, 'A');
  comes(trail, big + "[SQ"); comes(trail, std::string(400, '['));
  ok(same(find(tp, 0x1234abcd)->b, base), "nor do overlong ones do anything");
  clear();

  // ---- both start at once ----
  fresh();
  openWith(tp); idle(200); pick("Connect Four"); col(3);
  Match mine; invited(mine, read(air.back().text), tp);
  he = invite(0x99, FOUR, 2);
  ok(comes(trail, line(he)) && games() == 2, "both started: two games, each its own");
  Match hisCopy = mine; move(hisCopy, 0);
  comes(trail, line(hisCopy));
  ok(find(tp, mine.id)->b.n == 2 && find(tp, 0x99)->b.n == 1, "his answer goes to the one it is for");
  open(tp, 0x99); idle(600); col(2);
  ok(hear(he, read(air.back().text)) == MOVED && find(tp, mine.id)->b.n == 2, "ours too");
  clear();

  // ---- giving up, saying no, taking off the list ----
  const size_t s0 = air.size(); arrived();
  comes(ridge, line(invite(0x500, THREE, 0)));
  open(ridge.id.pub_key, 0x500); idle(200);
  nav.top()->menuKey(); idle(200); pick("no thanks");
  ok(air.size() == s0, "saying no asks first");
  nav.top()->key('y'); idle(600);
  Match r2 = invite(0x500, THREE, 0);
  ok(air.size() == s0 + 1 && hear(r2, read(air.back().text)) == QUIT && r2.end == THEY_QUIT, "then he is told");
  printf("      %s\n", air.back().text.c_str());
  nav.top()->menuKey(); idle(200); pick("take it off the list"); idle(100);
  ok(!find(ridge.id.pub_key, 0x500) && !comes(ridge, line(invite(0x500, THREE, 0))), "off the list, and a late copy doesn't bring it back");
  clear();
  he.end = I_QUIT;
  ok(comes(trail, line(he, '-'), say) && !strcmp(say, "Connect Four: they gave up"), "his giving up ends it");

  // ---- one person can't fill the list ----
  fresh();
  for (int i = 0; i < 30; i++) comes(trail, line(invite(0x1000 + i, FOUR, i % 7)));
  ok(games() == FROM_ONE, "thirty invitations from one person: four are kept");
  ok(comes(ridge, line(invite(0x2000, THREE, 4))), "someone else's still comes in");

  // ---- two people on bad air, by the rules alone: every game ends the same on both sides ----
  int wins[3] = {}, msgs = 0, moves = 0; bool agree = true, brief = true;
  for (int round = 0; round < 3000; round++) {
    Match p[2];
    p[0] = invite(1 + round, (Kind)(round & 1), rnd(round & 1 ? 9 : 7));
    std::vector<std::string> to[2];
    auto tx = [&](int from, char flag) {
      const std::string s = line(p[from], flag); msgs++; longest = max(longest, s.size()); brief &= s.size() <= TEXT_MAX;
      const uint32_t luck = rnd(10);
      if (luck < 3) return;                          // lost
      to[1 - from].push_back(s); if (luck < 6) to[1 - from].insert(to[1 - from].begin() + rnd(to[1 - from].size()), s);    // doubled, one of them anywhere
    };
    tx(0, 0);
    for (int t = 0; t < 4000 && !(p[0].end != OPEN && p[1].end != OPEN); t++) {
      const int w = rnd(2);
      if (!to[w].empty() && rnd(3)) {                // whichever of those on their way
        const uint32_t k = rnd(to[w].size()); Msg g;
        if (!parse(to[w][k].c_str(), g)) { agree = false; break; }
        if (rnd(4)) to[w].erase(to[w].begin() + k);  // and sometimes once more later
        if (p[w].id) hear(p[w], g); else { uint8_t z[32] = {}; invited(p[w], g, z); }
      } else if (p[w].id && myTurn(p[w])) { int s; do s = rnd(spots(p[w].b.kind)); while (!move(p[w], s)); moves++; tx(w, 0); }
      else if (p[w].id && !rnd(4)) tx(w, p[w].wanted || rnd(2) ? 0 : '?');
    }
    agree &= same(p[0].b, p[1].b) && p[0].end != OPEN && (p[0].end == DRAWN ? p[1].end == DRAWN : p[0].end + p[1].end == WON + LOST);
    wins[p[0].end == WON ? 0 : p[0].end == LOST ? 1 : 2]++;
  }
  ok(agree, "3000 games with a third of the messages lost, others doubled and out of order: both ends agree");
  ok(brief, "no message is longer than 150 characters");
  printf("      %d moves, %d messages, %d / %d / %d won, lost, drawn; the longest message %d characters\n", moves, msgs, wins[0], wins[1], wins[2], (int)longest);

  // ---- where it shows ----
  fresh();
  clear();
  history.clearConv(ConvKey::contact(tp));
  Match a = invite(0x31, FOUR, 3); comes(trail, line(a)); open(tp, 0x31); idle(200); col(3); arrived(); clear();
  hear(a, read(air.back().text)); move(a, 2); comes(trail, line(a));
  comes(ridge, line(invite(0x32, THREE, 4)));
  app::openThreadForContact(tp); idle(1500);
  ok(!says("[SQ4"), "the chat shows the words without the board");
  shot("chat");
  openMenu(); idle(600); shot("chat_menu");
  ok(pick("play a game"), "a chat's menu has it");
  shot("with");
  clear();
  app::openChats(); idle(600); shot("messages"); clear();
  openGames(); idle(600); pick("With a friend, over the mesh"); shot("list");
  clear();
#if BOARD_HAS_TOUCH
  {
    open(tp, 0x31); idle(600);
    const size_t n = air.size();
    auto tap = [](int x, int y) { TouchEvent e{}; e.type = TouchEvent::Tap; e.x = x; e.y = y; nav.top()->touch(e); idle(400); };
    tap(30, 150);
    ok(air.size() == n, "a tap on a column only picks it");
    shot("four_tapped");
    tap(120, 150);
    ok(air.size() == n, "a tap elsewhere picks that");
    tap(120, 150);
    ok(air.size() == n + 1 && find(tp, 0x31)->b.n == 4, "the second tap there plays it");
    clear();
  }
#endif
  g_node->onDM = nullptr;
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad ? 1 : 0;
}
