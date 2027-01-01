// Board games in a chat: Reversi, checkers, mancala, five in a row; in a channel Connect Four and
// tic-tac-toe too (by direct message those two are matches.cpp's). Only a person's own press sends.
// Nothing is kept: the chat's messages are the game (tables.h).
#include "tableview.h"
#include "tables.h"
#include "matches.h"
#include "app.h"
#include "ui.h"
#include "node.h"
#include "backlight.h"
#include <esp_random.h>

namespace table {
using namespace brd;

// ---- a game, read from its chat ---------------------------------------------------------------
struct Seen { ConvKey k; uint32_t id = 0, upTo = 0, used = 0, last = 0, mine = 0; Game g; };     // last, mine: messages
static Seen* s_seen = nullptr;
static constexpr int KEEP = 24;

static const Seen* look(const ConvKey& k, uint32_t id) {
  static uint32_t clock = 0;
  if (!s_seen) { s_seen = (Seen*)ps_malloc(KEEP * sizeof(Seen)); if (!s_seen) return nullptr; for (int i = 0; i < KEEP; i++) new (&s_seen[i]) Seen(); }
  const HistMsg* end = history.last(k);
  const uint32_t upTo = end ? end->id : 0;
  Seen* s = nullptr;
  for (int i = 0; i < KEEP; i++) if (s_seen[i].id == id && s_seen[i].k == k) { s = &s_seen[i]; break; }
  if (s && s->upTo == upTo) { s->used = ++clock; return s; }
  if (!s) { s = s_seen; for (int i = 1; i < KEEP; i++) if (s_seen[i].used < s->used) s = &s_seen[i]; }
  *s = Seen();
  s->k = k; s->id = id; s->upTo = upTo; s->used = ++clock;
  for (int i = 0; i < history.size(); i++) {
    const HistMsg* h = history.at(i);
    Msg m;
    if (!(h->conv == k) || !parse(h->text, m) || m.id != id) continue;
    const bool out = h->flags & HF_OUT;
    char who[24];
    strlcpy(who, h->sender, sizeof(who));
    if (k.type == CONV_CONTACT) strlcpy(who, out ? "me" : "them", sizeof(who));
    else if (!who[0]) {                              // a name too long for its field stays before the words
      const char* e = strstr(h->text, ": ");
      if (!e) continue;
      snprintf(who, sizeof(who), "%.*s", (int)min<size_t>(e - h->text, sizeof(who) - 1), h->text);
    }
    if (char* c = strstr(who, ": ")) *c = 0;         // as the others split it
    if (!who[0]) continue;                           // a seat without a name would be anyone's
    if (hear(s->g, m, who, out)) s->last = h->id;
    if (out) s->mine = h->id;
  }
  return s->g.id ? s : nullptr;
}
static bool ofMatches(const HistMsg& m, const Msg& g) { return m.conv.type == CONV_CONTACT && g.s.game >= FOUR; }

// ---- sending --------------------------------------------------------------------------------------
static bool put(const ConvKey& k, const char* text) {
  if (!g_node) return false;
  if (k.type == CONV_CHANNEL) {
    const int idx = g_node->findChannelBySecret(k.id);
    if (idx < 0) { nav.toast("channel no longer exists"); return false; }
    g_node->sendChannel(idx, text, history.add(k, HF_OUT, ST_SENDING, g_node->name(), text, app::now()));
    return true;
  }
  ContactInfo* c = g_node->contactByPrefix(k.id, 6);
  if (!c || c->type != ADV_TYPE_CHAT) { nav.toast("not in your contacts any more"); return false; }
  uint8_t pub[32];
  memcpy(pub, c->id.pub_key, 32);
  g_node->sendDM(pub, text, history.add(k, HF_OUT, ST_SENDING, g_node->name(), text, app::now()));
  return true;
}
static String nameAt(const ConvKey& k, const Game& g, uint8_t side) {
  if (g.me == side) return "you";
  if (k.type == CONV_CONTACT) { ContactInfo* c = g_node ? g_node->contactByPrefix(k.id, 6) : nullptr; return c ? String(c->name) : String("they"); }
  const char* n = side == X ? g.x : g.o;
  return String(*n ? n : "?");
}
static void openOptions(const ConvKey& k, uint32_t id);

class TableView;
static TableView* s_view = nullptr;

class TableView : public View {
public:
  TableView(const ConvKey& k, uint32_t id) : _k(k), _id(id) { s_view = this; refresh(); }      // _born: a press too many in the menu before is not a move
  TableView(const ConvKey& k, Game g, uint8_t kind) : _k(k), _g(g) { _g.s = brd::fresh(kind); _g.me = X; s_view = this; restart(); }
  ~TableView() override { if (s_view == this) s_view = nullptr; }
  bool is(const ConvKey& k, uint32_t id) const { return _id == id && _k == k; }

  bool wantsAllKeys() override { return true; }
  bool flows() override { return false; }
#if BOARD_HAS_TOUCH
  bool coasts() override { return false; }
#endif
  void resume() override { s_view = this; refresh(); dirty = true; }
  void tick() override { refresh(); }
  void rotate(int d) override { if (d) turnTo(d > 0 ? 1 : -1); }
  bool roll(int dx, int dy) override {
    if (!_n) return true;
    if (_g.s.game != FIVE) { turnTo(dx + dy > 0 ? 1 : -1); return true; }
    const int x = constrain(_at % 9 + dx, 0, 8), y = constrain(_at / 9 + dy, 0, 8);
    _at = y * 9 + x; _armed = false; dirty = true;
    return true;
  }
  void press() override {
    if (early()) return;
    if (!_n) { menuKey(); return; }
    for (int i = 0; i < _n; i++) if (_o[i].to == _at && _o[i].from == _from) { play(_o[i]); return; }
    nav.toast(_g.s.game == FIVE ? "that one is taken" : "pick a move first");
  }
  bool menuKey() override {
    if (_id) openOptions(_k, _id); else nav.toast("your first move sends the invitation");
    return true;
  }
  void key(char c) override {
    if (c == '\n') { press(); return; }
    switch (c | 0x20) {
      case 'm': menuKey(); break;
      case 'a': roll(-1, 0); break;
      case 'd': roll(1, 0); break;
      case 'w': roll(0, -1); break;
      case 's': roll(0, 1); break;
    }
  }
#if BOARD_HAS_TOUCH
  // Checkers: the piece, then where to. The others: a place, then it again. A move can't be taken back.
  bool touch(const TouchEvent& e) override {
    if (e.type != TouchEvent::Tap || e.y < TOP) return false;
    if (early()) return true;
    if (e.x >= PX - 4) { if (e.y >= BTN_Y - 6) menuKey(); return true; }
    if (!_n) return true;
    if (_o[0].to == PASS) { press(); return true; }
    int at = -1;
    for (int i = 0; i < cells(_g.s.game) && at < 0; i++) { const Box b = box(i); if (e.x >= b.x && e.x < b.x + b.w && e.y >= b.y && e.y < b.y + b.h) at = i; }
    if (at < 0) return true;
    if (_g.s.game == FOUR) for (int i = 0; i < _n; i++) if (_o[i].to % 7 == at % 7) at = _o[i].to;
    dirty = true;
    if (_g.s.game == CHECKERS) {
      for (int i = 0; i < _n; i++) if (_o[i].to == at && _o[i].from == _from && _armed) { play(_o[i]); return true; }
      for (int i = 0; i < _n; i++) if (_o[i].from == at) { _from = at; _at = _o[i].to; _armed = true; return true; }
      if (_d.s.c[at] && sideOf(_d.s.c[at]) == _g.me) nav.toast(jumpsNow() ? "you have to jump" : "that one can't move");
      return true;
    }
    for (int i = 0; i < _n; i++) if (_o[i].to == at) { if (_armed && _at == at) play(_o[i]); else { _at = at; _armed = true; } return true; }
    return true;
  }
#endif

  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    char sub[40] = "";
    ChannelDetails ch;
    const int idx = _k.type == CONV_CHANNEL && g_node ? g_node->findChannelBySecret(_k.id) : -1;
    if (idx >= 0 && g_node->getChannel(idx, ch)) strlcpy(sub, ch.name, sizeof(sub));
    else if (_k.type == CONV_CONTACT) strlcpy(sub, nameAt(_k, _g, NONE).c_str(), sizeof(sub));
    drawHeader(g, nameOf(_g.s.game), sub);
    drawBoard(g, t);
    beside(g, t);
  }

private:
  static constexpr int TOP = L::BODY_Y, W = L::W, H = L::H;
  static constexpr int SIDE = H - TOP - 8, PX = SIDE + 16, PW = W - PX - 6, BTN_Y = H - 34;
  struct Box { int x, y, w, h; };

  bool early() const { return millis() - _born < 500; }
  const uint32_t _born = millis();

  // The game again, when the chat has more of it. My half-made turn stays unless the board is another.
  void refresh() {
    if (!_id) return;
    const Seen* s = look(_k, _id);
    if (!s) return;
    const HistMsg* h = s->mine ? history.find(s->mine) : nullptr;
    const uint8_t st = h ? h->status : 255;
    if (st != _st) { _st = st; dirty = true; }
    if (s->upTo == _upTo && _upTo) return;
    _upTo = s->upTo;
    const bool other = !_g.id || !same(_g.s, s->g.s) || _g.me != s->g.me || _g.quit != s->g.quit;
    const State was = _g.s;
    _g = s->g;
    dirty = true;
    if (!other) return;
    _last = -1;
    if (was.n && _g.s.n == was.n + 1) { int8_t at; if (follows(was, _g.s, &at)) _last = at; }
    restart();
  }
  bool canPlay() const { return !_id || myTurn(_g) || table::open(_g); }
  void restart() { _d = Turn(); _d.s = _g.s; offer(); }
  void offer() {
    _n = canPlay() ? steps(_d, _o) : 0;
    _armed = false; dirty = true; _i = 0;
    _at = -1; _from = -1;
    if (!_n) return;
    int best = 0;                                    // near the middle
    if (_g.s.game == FIVE || _g.s.game == FOUR || _g.s.game == THREE) { const int w = _g.s.game == FIVE ? 9 : _g.s.game == FOUR ? 7 : 3; int far = 999;
      for (int i = 0; i < _n; i++) { const int d = abs(_o[i].to % w - w / 2) + abs(_o[i].to / w - w / 2); if (d < far) { far = d; best = i; } } }
    _i = best; _at = _o[best].to; _from = _o[best].from;
  }
  void turnTo(int d) {
    if (!_n) return;
    if (_g.s.game == FIVE && _o[_i].to != _at) {       // the letters had moved it to a taken place: on from there
      _i = 0;
      while (_i < _n && _o[_i].to < _at) _i++;
      if (d > 0) _i--;
    }
    _i = (_i + d + _n) % _n; _at = _o[_i].to; _from = _o[_i].from; _armed = false; dirty = true; }
  bool jumpsNow() const { return _n && _o[0].from >= 0 && abs(_o[0].from / 4 - _o[0].to / 4) == 2; }

  void play(Step w) {
    Turn t = _d;
    if (!step(t, w)) return;
    if (!t.done) { _d = t; _last = t.at; offer(); return; }      // it goes on: another jump, another go
    if (_id) {                                       // someone may have been quicker since this was drawn
      const Seen* s = look(_k, _id);
      if (!s || !same(s->g.s, _g.s) || !(myTurn(s->g) || table::open(s->g))) { nav.toast("someone was quicker"); _upTo = 0; refresh(); return; }
    }
    uint32_t id = _id;
    while (!id) id = esp_random();
    char text[168];
    write(t.s, id, false, _k.type == CONV_CHANNEL, text, sizeof(text), _g.o);
    if (!put(_k, text)) return;
    _id = id; _upTo = 0;
    refresh();
    _last = t.at;
  }

  // ---- the board: my side below ----
  Box box(int i) const {
    const uint8_t g = _g.s.game;
    if (g == MANCALA) {
      const int r = (i - (_g.me == O ? 7 : 0) + 14) % 14, c = SIDE / 8, h = SIDE / 2 - 12;
      if (r == 6 || r == 13) return {6 + (r == 6 ? 7 * c : 0), TOP + 16, c, SIDE - 28};
      return r < 6 ? Box{6 + (r + 1) * c, TOP + 4 + SIDE / 2, c, h} : Box{6 + (13 - r) * c, TOP + 16, c, h};
    }
    if (g == CHECKERS) { const int j = _g.me == O ? 31 - i : i, c = SIDE / 8; return {6 + colOf(j) * c, TOP + 4 + j / 4 * c, c, c}; }
    const int w = g == REVERSI ? 8 : g == FOUR ? 7 : g == THREE ? 3 : 9, c = SIDE / w;
    return {6 + i % w * c, TOP + 4 + i / w * c, c, c};
  }
  // Mine (or x's, to one who watches) are full, the others have a hole: told apart without colours too.
  bool full(uint8_t v) const { return sideOf(v) == (_g.me ? _g.me : X); }
  void piece(Canvas& g, const Theme& t, const Box& b, uint8_t v, uint16_t under) const {
    const int cx = b.x + b.w / 2, cy = b.y + b.h / 2, r = b.w / 2 - 3;
    const uint16_t c = full(v) ? t.green : t.amber;
    g.fillCircle(cx, cy, r, c);
    if (!full(v)) g.fillCircle(cx, cy, r * 2 / 5, under);
    if (v == XKING || v == OKING) { g.drawCircle(cx, cy, r - 1, t.white); g.drawCircle(cx, cy, r - 2, t.white); g.fillCircle(cx, cy, 2, t.white); }
  }
  void drawBoard(Canvas& g, const Theme& t) const {
    const State& s = _d.s;
    const uint16_t a = mixColor(t.panel, t.dim, 0.3f), b2 = mixColor(t.panel, t.blue, 0.35f);
    uint8_t line[5] = {255, 255, 255, 255, 255};
    if (s.game >= FIVE) row(s, line);
    if (s.game == CHECKERS) g.fillRect(6, TOP + 4, SIDE / 8 * 8, SIDE / 8 * 8, a);
    for (int i = 0; i < cells(s.game); i++) {
      const Box b = box(i);
      const bool dark = s.game == CHECKERS || s.game == MANCALA;
      const uint16_t bg = dark ? b2 : a;
      if (s.game == MANCALA) g.fillRoundRect(b.x + 1, b.y + 1, b.w - 2, b.h - 2, 8, bg);
      else g.fillRect(b.x, b.y, b.w - 1, b.h - 1, bg);
      if (s.game == MANCALA) {
        char n[6];
        snprintf(n, sizeof(n), "%d", s.c[i]);
        g.setFont(&fonts::Font2);
        g.setTextColor(s.c[i] ? t.white : t.dim, bg);
        g.drawString(n, b.x + (b.w - g.textWidth(n)) / 2, b.y + b.h / 2 - 8);
      } else if (s.c[i]) piece(g, t, b, s.c[i], bg);
      bool may = false;
      for (int k = 0; k < _n; k++) may |= s.game == CHECKERS ? _o[k].from == i || (_o[k].from == _from && _o[k].to == i) : _o[k].to == i;
      if (may && s.game == REVERSI && i != _at) g.fillCircle(b.x + b.w / 2, b.y + b.h / 2, 2, t.dim);
      if (may && s.game == CHECKERS && i != _at && i != _from) g.drawRect(b.x, b.y, b.w - 1, b.h - 1, t.dim);
      if (i == _last || memchr(line, i, 5)) { g.drawRect(b.x, b.y, b.w - 1, b.h - 1, t.white); if (i != _last) g.drawRect(b.x + 1, b.y + 1, b.w - 3, b.h - 3, t.white); }
      if (_n && (i == _at || i == _from)) { g.drawRect(b.x, b.y, b.w - 1, b.h - 1, t.green); g.drawRect(b.x + 1, b.y + 1, b.w - 3, b.h - 3, t.green); }
    }
  }
  static int lines(Canvas& g, const char* s, int y, uint16_t ink, int most) {
    char b[120];
    sanitize(s, b, sizeof(b));
    uint16_t st[5]; uint8_t ln[5];
    const int n = wrapText(g, b, PW, st, ln, min(most, 5));
    g.setTextColor(ink, nav.theme().bg);
    for (int i = 0; i < n; i++, y += 17) drawRich(g, b + st[i], PX, y, ln[i]);
    return y;
  }
  void beside(Canvas& g, const Theme& t) const {
    g.setFont(&fonts::Font2);
    char s[64];
    const bool done = over(_g), chan = _k.type == CONV_CHANNEL;
    const uint8_t w = won(_g);
    if (!_id) strlcpy(s, "You start", sizeof(s));
    else if (done) {
      if (_g.quit && _g.s.n == 1) strlcpy(s, "Called off", sizeof(s));
      else if (!w) strlcpy(s, "A draw", sizeof(s));
      else if (w == _g.me) strlcpy(s, "You won!", sizeof(s));
      else snprintf(s, sizeof(s), "%s won", nameAt(_k, _g, w).c_str());
    } else if (table::open(_g)) strlcpy(s, "Play?", sizeof(s));
    else if (myTurn(_g)) strlcpy(s, "Your turn", sizeof(s));
    else if (_g.s.n == 1) strlcpy(s, chan ? "Anyone can join" : "Invited", sizeof(s));
    else if (_g.me) strlcpy(s, "Their turn", sizeof(s));
    else strlcpy(s, "Watching", sizeof(s));
    int y = lines(g, s, TOP + 6, _n || (w && w == _g.me) ? t.green : done ? t.amber : t.txt, 2) + 6;
    for (int side = X; side <= O; side++) {
      const bool first = side == (_g.me == O ? O : X);
      const uint8_t v = first ? (_g.me == O ? O : X) : (_g.me == O ? X : O);
      const uint16_t c = full(v) ? t.green : t.amber;
      g.fillCircle(PX + 7, y + 8, 6, c);
      if (!full(v)) g.fillCircle(PX + 7, y + 8, 2, t.bg);
      const bool free = v == O && !*_g.o && _g.me != O;
      char who[48];
      const String nm = free ? String(chan ? "anyone" : nameAt(_k, _g, O).c_str()) : nameAt(_k, _g, v);
      if (_g.s.game <= MANCALA) snprintf(who, sizeof(who), "%d %s", score(_d.s, v), nm.c_str()); else strlcpy(who, nm.c_str(), sizeof(who));
      g.setTextColor(!done && _id && turnOf(_g.s) == v ? t.white : t.txt, t.bg);
      drawUtf8(g, who, PX + 18, y, PW - 18);
      y += 19;
    }
    y += 4;
    const bool touchy = BOARD_HAS_TOUCH;
    if (_g.late) lines(g, "someone else was first: you watch", y, t.amber, 3);
    else if (_n && _o[0].to == PASS) lines(g, touchy ? "no move: tap to pass" : "no move: press to pass", y, t.amber, 3);
    else if (_d.chain) lines(g, _g.s.game == MANCALA ? "go again!" : "jump again!", y, t.green, 2);
    else if (_n && jumpsNow()) lines(g, "you have to jump", y, t.amber, 2);
    else if (!_id) lines(g, chan ? "your first move asks the channel" : "your first move invites them", y, t.dim, 3);
    else if (table::open(_g)) lines(g, "make a move to join", y, t.dim, 3);
    else if (_n) lines(g, !touchy ? (BOARD_KEYS_ONLY ? "arrows, then enter" : _g.s.game == FIVE ? "wheel or w a s d, then press" : "turn the wheel, then press") : _g.s.game == CHECKERS ? "tap a piece, then where" : _armed ? "tap again to play" : "tap a place", y, t.dim, 3);
    else if (_g.me && !done && _st == ST_FAILED) lines(g, "not sent: send it again", y, t.red, 3);
    if (!_id) return;
    if (touchy) drawPill(g, PX, BTN_Y, PW, 26, t.panel, t.txt, "options");
    else { g.setTextColor(t.dim, t.bg); g.drawString(BOARD_KEYS_ONLY ? "ctrl: options" : "m: options", PX, H - 22); }
  }

  ConvKey _k;
  uint32_t _id = 0, _upTo = 0;
  Game _g;
  Turn _d;                                           // my turn as far as it is made
  Step _o[MOST];
  int _n = 0, _i = 0, _at = -1, _from = -1, _last = -1;
  uint8_t _st = 255;
  bool _armed = false;
};

bool onTop() { return s_view && nav.top() == s_view; }
bool watching(const ConvKey& k, uint32_t id) { return s_view && nav.top() == s_view && s_view->is(k, id) && !dimmer.asleep(); }
void open(const ConvKey& k, uint32_t id) { if (look(k, id) && !(s_view && nav.top() == s_view && s_view->is(k, id))) nav.push(new TableView(k, id)); }

bool openFrom(const HistMsg& m) {
  Msg g;
  if (!parse(m.text, g)) return false;
  if (!ofMatches(m, g)) { if (!look(m.conv, g.id)) return false; open(m.conv, g.id); return true; }
  ContactInfo* c = g_node ? g_node->contactByPrefix(m.conv.id, 6) : nullptr;
  if (!c) return false;
  uint8_t pub[32];
  memcpy(pub, c->id.pub_key, 32);
  const String text = m.text;
  return match::openFrom(pub, text.c_str());
}
bool button(const HistMsg& m, char* label, size_t cap) {
  Msg g;
  if ((m.flags & HF_ROOM) || !parse(m.text, g)) return false;      // not in a room: nothing can be sent there as a move
  if (ofMatches(m, g)) {
    ContactInfo* c = g_node ? g_node->contactByPrefix(m.conv.id, 6) : nullptr;
    const match::Match* x = c ? match::find(c->id.pub_key, g.id) : nullptr;
    if (!x || x->b.n != g.s.n) return false;         // only the newest
    strlcpy(label, match::myTurn(*x) ? "Play" : "Look", cap);
    return true;
  }
  const Seen* s = look(m.conv, g.id);
  if (!s || s->last != m.id) return false;
  strlcpy(label, table::open(s->g) || myTurn(s->g) ? "Play" : s->g.me || over(s->g) ? "Look" : "Watch", cap);
  return true;
}
bool received(const HistMsg& m, char* say, size_t cap, uint32_t& id) {
  Msg g;
  if (!cap || !parse(m.text, g) || ofMatches(m, g)) return false;
  *say = 0;
  id = g.id;
  const Seen* s = look(m.conv, g.id);
  if (!s || s->last != m.id) return true;            // a repeat, or nothing that can be: nobody is told
  const Game& q = s->g;
  const char* nm = nameOf(q.s.game);
  if (table::open(q)) snprintf(say, cap, BOARD_HAS_TOUCH ? "wants to play %s. Tap to play!" : "wants to play %s: open the chat", nm);
  else if (q.late && q.s.n == 3) snprintf(say, cap, "%s: someone else was first", nm);
  else if (q.me && over(q)) snprintf(say, cap, "%s: %s", nm, q.quit ? "they gave up" : !won(q) ? "a draw" : won(q) == q.me ? "you won!" : "you lost");
  else if (myTurn(q)) snprintf(say, cap, "%s: your turn", nm);
  return true;
}

// ---- menus ------------------------------------------------------------------------------------------
static void begin(const ConvKey& k, uint8_t kind) { nav.push(new TableView(k, Game(), kind)); }

static void openOptions(const ConvKey& k, uint32_t id) {
  const Seen* s = look(k, id);
  if (!s) return;
  const Game g = s->g;
  auto* v = new MenuView(nameOf(g.s.game));
  v->popup = true;
  if (g.me && s->mine) v->action("send my last move again", [k, id] {
    nav.pop();
    const Seen* x = look(k, id);
    const HistMsg* h = x && x->mine ? history.find(x->mine) : nullptr;
    if (!h) return;
    if (h->status == ST_SENDING) { nav.toast("still on its way"); return; }
    const String text = h->text;
    if (put(k, text.c_str())) nav.toast("sent again");
  });
  v->submenu("open the chat", [k] {
    nav.pop();
    if (k.type == CONV_CHANNEL) { const int i = g_node ? g_node->findChannelBySecret(k.id) : -1; if (i >= 0) app::openThreadForChannel(i); }
    else if (ContactInfo* c = g_node ? g_node->contactByPrefix(k.id, 6) : nullptr) app::openThreadForContact(c->id.pub_key);
  });
  if (g.me && !over(g)) v->action(g.s.n == 1 ? "call it off" : "give up", [k, id] {
    nav.pop();
    confirm("Give up this game?", "a message says so", [k, id] {
      const Seen* x = look(k, id);
      if (!x || !x->g.me || over(x->g)) return;
      char text[168];
      write(x->g.s, id, true, k.type == CONV_CHANNEL, text, sizeof(text));
      put(k, text);
      nav.invalidate();
    });
  });
  const uint8_t kind = g.s.game;
  if (over(g)) v->submenu("play again", [k, kind] { nav.pop(); nav.replaceTop(new TableView(k, Game(), kind)); });
  nav.push(v);
}

void openWith(const ConvKey& k) {
  const bool chan = k.type == CONV_CHANNEL;
  auto* v = new MenuView(chan ? "Play in this channel" : "Play a game");
  for (uint8_t g = 0; g < GAMES; g++) if (chan || g < FOUR) v->submenu(nameOf(g), [k, g] { begin(k, g); });
  nav.push(v);
}

}  // namespace table
