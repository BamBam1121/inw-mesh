// Two-player games over the mesh (Tools > games, a contact's menu, a held chat).
// Only a person's own press ever sends: a move, a no, "send again" or "ask again". What comes in
// changes the game and is shown; the rest is up to who holds the device. Direct messages only.
//   T-Deck  tap a place, tap again to play it, or the trackball      M9  arrows and Enter
#include "matches.h"
#include "app.h"
#include "ui.h"
#include "node.h"
#include "history.h"
#include "backlight.h"
#include "fx_motion.h"
#include "tableview.h"
#include <Preferences.h>
#include <esp_random.h>

namespace match {

// ---- kept in NVS, written before anything is sent -----------------------------------------------
static Match* s_m = nullptr;            // MAX of them, in PSRAM
static uint32_t s_gone[8] = {};         // taken off the list: an old invitation that comes late stays off
static constexpr uint8_t VER = 1;
struct File_ { uint8_t ver, n, spare[2]; uint32_t gone[8]; Kept k[MAX]; };

static bool save() {
  File_* f = (File_*)ps_malloc(sizeof(File_));
  if (!f) return false;
  memset(f, 0, sizeof(*f));
  f->ver = VER;
  memcpy(f->gone, s_gone, sizeof(s_gone));
  for (int i = 0; i < MAX; i++) if (s_m[i].id) f->k[f->n++] = pack(s_m[i]);
  const size_t n = offsetof(File_, k) + f->n * sizeof(Kept);
  Preferences p;
  const bool ok = p.begin("inw-match", false) && p.putBytes("g", f, n) == n;
  p.end();
  free(f);
  return ok;
}
void reload() {
  if (!s_m) s_m = (Match*)ps_malloc(sizeof(Match) * MAX);
  if (!s_m) return;
  for (int i = 0; i < MAX; i++) s_m[i] = Match();
  memset(s_gone, 0, sizeof(s_gone));
  Preferences p;
  if (!p.begin("inw-match", true)) return;
  File_* f = (File_*)ps_malloc(sizeof(File_));
  const size_t n = p.isKey("g") ? p.getBytesLength("g") : 0;
  if (f && n >= offsetof(File_, k) && n <= sizeof(File_) && p.getBytes("g", f, n) == n && f->ver == VER &&
      f->n <= MAX && n == offsetof(File_, k) + f->n * sizeof(Kept)) {
    memcpy(s_gone, f->gone, sizeof(s_gone));
    int to = 0;
    for (int i = 0; i < f->n; i++) if (unpack(f->k[i], s_m[to])) to++;
  }
  free(f);
  p.end();
}
static bool ready() { if (!s_m) reload(); return s_m != nullptr; }

Match* at(int i) { return ready() && i >= 0 && i < MAX && s_m[i].id ? &s_m[i] : nullptr; }
Match* find(const uint8_t* pub, uint32_t id) {
  if (!id || !ready()) return nullptr;
  for (int i = 0; i < MAX; i++) if (s_m[i].id == id && !memcmp(s_m[i].pub, pub, 32)) return &s_m[i];
  return nullptr;
}
int waiting() {
  int n = 0;
  for (int i = 0; i < MAX; i++) if (const Match* m = at(i)) n += myTurn(*m);
  return n;
}
static int openWithOne(const uint8_t* pub) {
  int n = 0;
  for (int i = 0; i < MAX; i++) if (const Match* m = at(i)) n += m->end == OPEN && !memcmp(m->pub, pub, 32);
  return n;
}
// A free place, or that of the finished game longest untouched. An unfinished one never goes.
static Match* room() {
  if (!ready()) return nullptr;
  Match* old = nullptr;
  for (int i = 0; i < MAX; i++) {
    if (!s_m[i].id) return &s_m[i];
    if (s_m[i].end != OPEN && !s_m[i].wanted && (!old || s_m[i].ts < old->ts)) old = &s_m[i];
  }
  return old;
}
static void noteGone(uint32_t id) { memmove(s_gone + 1, s_gone, sizeof(s_gone) - 4); s_gone[0] = id; }
static bool isGone(uint32_t id) { for (uint32_t g : s_gone) if (g == id) return true; return false; }

// ---- words --------------------------------------------------------------------------------------------
static String who(const uint8_t* pub) {
  ContactInfo* c = g_node ? g_node->contact(pub) : nullptr;
  if (c) return String(c->name);
  char h[10];
  snprintf(h, sizeof(h), "%02x%02x%02x%02x", pub[0], pub[1], pub[2], pub[3]);
  return String(h);
}
static const char* standing(const Match& m) {
  switch (m.end) {
    case WON: return "you won!";
    case LOST: return "you lost";
    case DRAWN: return "a draw";
    case I_QUIT: return m.b.n == 1 ? "called off" : "you gave up";
    case THEY_QUIT: return m.b.n == 1 ? "called off" : "they gave up";
    default: break;
  }
  if (myTurn(m)) return m.b.n == 1 ? "invites you" : "your turn";
  return m.b.n == 1 ? "invited" : "their turn";
}

// ---- sending ------------------------------------------------------------------------------------------
static bool sending(const Match& m) {
  const HistMsg* h = m.hist ? history.find(m.hist) : nullptr;
  return h && (h->flags & HF_OUT) && h->conv == ConvKey::contact(m.pub) && h->status == ST_SENDING;
}
// The game as it stands goes out, once: MeshCore's own tries are the node's.
static void send(Match& m, char flag) {
  char text[168];
  write(m, flag, text, sizeof(text));
  const uint32_t id = history.add(ConvKey::contact(m.pub), HF_OUT, ST_SENDING, g_node->name(), text, app::now());
  m.hist = id;
  save();
  g_node->sendDM(m.pub, text, id);
}
static bool reachable(const uint8_t* pub) {
  ContactInfo* c = g_node ? g_node->contact(pub) : nullptr;
  if (c && c->type == ADV_TYPE_CHAT) return true;
  nav.toast("not in your contacts any more");
  return false;
}
static void again(Match* m, char flag) {
  if (!m || !reachable(m->pub)) return;
  if (sending(*m)) { nav.toast("your last message is still on its way"); return; }
  if (!flag) m->wanted = false;
  send(*m, m->end == I_QUIT ? '-' : flag);
  nav.toast(flag == '?' ? "asked" : "sent again");
}

// ---- what comes in -----------------------------------------------------------------------------------
bool received(const ContactInfo& from, const char* text, char* say, size_t cap, uint32_t& id) {
  Msg g;
  if (from.type != ADV_TYPE_CHAT || !parse(text, g) || !ready()) return false;
  const uint8_t* pub = from.id.pub_key;
  const char* nm = nameOf(g.b.kind);
  Match* m = find(pub, g.id);
  Heard h = IGNORED;
  if (m) h = hear(*m, g);
  else {
    Match fresh;
    if (isGone(g.id) || !invited(fresh, g, pub) || openWithOne(pub) >= FROM_ONE || !(m = room())) return false;
    if (m->id) noteGone(m->id);
    *m = fresh;
    h = INVITED;
  }
  if (h == IGNORED) return false;
  if (h != NUDGED) { m->ts = app::now(); save(); }
  id = g.id;
  switch (h) {
    case INVITED: snprintf(say, cap, "wants to play %s", nm); break;
    case ASKED: snprintf(say, cap, "%s: your last move got lost. Send it again?", nm); break;
    case NUDGED: snprintf(say, cap, "%s: waiting for your move", nm); break;
    default: snprintf(say, cap, "%s: %s", nm, standing(*m)); break;
  }
  return true;
}

// ---- the board ------------------------------------------------------------------------------------------
static void openOptions(const uint8_t* pub, uint32_t id);

class MatchView;
static MatchView* s_view = nullptr;

class MatchView : public View {
public:
  MatchView(const uint8_t* pub, uint32_t id) : _id(id) { memcpy(_pub, pub, 32); s_view = this; if (now()) _at = now()->b.kind == FOUR ? 3 : 4; seen(); aim(); }
  // One that isn't there yet: it is made, and the invitation sent, by its first move.
  MatchView(const uint8_t* pub, Kind kind) {
    memcpy(_pub, pub, 32); memcpy(_new.pub, pub, 32);
    _new.b.kind = kind; _at = kind == FOUR ? 3 : 4; s_view = this;
  }
  ~MatchView() override { if (s_view == this) s_view = nullptr; }
  bool is(const uint8_t* pub, uint32_t id) const { return _id == id && !memcmp(_pub, pub, 32); }

  bool wantsAllKeys() override { return true; }
  bool flows() override { return false; }
#if BOARD_HAS_TOUCH
  bool coasts() override { return false; }
#endif
  void resume() override { s_view = this; if (_id && !find(_pub, _id)) _lost = true; dirty = true; }
  void tick() override {
    if (_lost) { _lost = false; nav.pop(); return; }      // taken off the list in its menu
    const Match* m = now();
    if (!m) return;
    const HistMsg* h = m->hist ? history.find(m->hist) : nullptr;
    const uint32_t sum = m->b.n | m->end << 8 | m->wanted << 12 | (h ? h->status : 7) << 16;
    if (sum != _sum) {
      if ((sum & 0xFF) != (_sum & 0xFF) && _sum) { _fellAt = motion::stamp(); aim(); }
      _sum = sum; dirty = true;
    }
    if (_fellAt) { dirty = true; if (motion::phase(_fellAt, FALL) >= 1) _fellAt = 0; }
  }

  void rotate(int d) override { if (d) step(d > 0 ? 1 : -1); }
  bool roll(int dx, int dy) override {
    const Match* m = now();
    if (!m || !myTurn(*m)) return true;
    if (m->b.kind == FOUR) { if (dx) step(dx > 0 ? 1 : -1); return true; }
    const int x = constrain(_at % 3 + dx, 0, 2), y = constrain(_at / 3 + dy, 0, 2);
    pick(y * 3 + x);
    return true;
  }
  void press() override {
    if (early()) return;
    const Match* m = now();
    if (m && myTurn(*m)) playAt(_at); else menuKey();
  }
  bool menuKey() override {
    if (_id) openOptions(_pub, _id); else nav.toast("your first move sends the invitation");
    return true;
  }
  void key(char c) override {
    if (c == '\n') { press(); return; }
    if ((c | 0x20) == 'm') { menuKey(); return; }
    const Match* m = now();
    if (!m || !myTurn(*m)) return;
    if (c >= '1' && c < '1' + spots(m->b.kind)) { pick(c - '1'); return; }
    switch (c | 0x20) {
      case 'a': roll(-1, 0); break;
      case 'd': roll(1, 0); break;
      case 'w': roll(0, -1); break;
      case 's': roll(0, 1); break;
    }
  }
#if BOARD_HAS_TOUCH
  // A tap picks a place, the next one there plays it: a move can't be taken back.
  bool touch(const TouchEvent& e) override {
    if (e.type != TouchEvent::Tap || e.y < TOP) return false;
    if (early()) return true;
    const Match* m = now();
    if (!m) return false;
    if (e.x >= PX - 4) { if (e.y >= BTN_Y - 6) menuKey(); return true; }
    if (!myTurn(*m)) return true;
    const int cell = m->b.kind == FOUR ? C4 : C3, x0 = m->b.kind == FOUR ? X4 : X3;
    const int x = constrain((e.x - x0) / cell, 0, cols(m->b.kind) - 1);
    const int spot = m->b.kind == FOUR ? x : constrain((e.y - Y3) / cell, 0, 2) * 3 + x;
    if (spot == _at && _armed) playAt(spot); else { pick(spot); _armed = landing(m->b, spot) >= 0; }
    return true;
  }
#endif

  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    const Match* m = now();
    if (!m) return;
    const String name = who(_pub);
    drawHeader(g, nameOf(m->b.kind), name.c_str());
    uint8_t line[4] = {255, 255, 255, 255};
    winner(m->b, line);
    const bool mine = myTurn(*m);
    if (m->b.kind == FOUR) four(g, t, *m, line, mine); else three(g, t, *m, line, mine);
    beside(g, t, *m, name, mine);
  }

private:
  static constexpr int TOP = L::BODY_Y, W = L::W, H = L::H;
  static constexpr int C4 = (H - TOP - 4) / 7, X4 = 6, Y4 = H - 3 - 6 * C4;           // a row above the board for the piece in hand
  static constexpr int C3 = (H - TOP - 14) / 3, X3 = 10, Y3 = TOP + 7;
  static constexpr int PX = X4 + 7 * C4 + 10, PW = W - PX - 6, BTN_Y = H - 34;
  static constexpr uint16_t FALL = 300;

  bool early() const { return millis() - _born < 500; }      // a press too many in the menu before is not a move
  const uint32_t _born = millis();
  const Match* now() const { return _id ? find(_pub, _id) : &_new; }
  void aim() {                                      // the hand starts at a place that is free, near the middle
    _armed = false;
    const Match* m = now();
    if (!m || landing(m->b, _at) >= 0) return;
    static const uint8_t O4[] = {3, 2, 4, 1, 5, 0, 6}, O3[] = {4, 0, 2, 6, 8, 1, 3, 5, 7};
    for (int i = 0; i < spots(m->b.kind); i++) { const int s = m->b.kind == FOUR ? O4[i] : O3[i]; if (landing(m->b, s) >= 0) { _at = s; return; } }
  }
  void pick(int spot) { _at = spot; _armed = false; dirty = true; }
  void step(int d) {                                // on to the next place that is free
    const Match* m = now();
    if (!m || !myTurn(*m)) return;
    const int n = spots(m->b.kind);
    for (int i = 0, s = _at; i < n; i++) { s = (s + d + n) % n; if (landing(m->b, s) >= 0) { pick(s); return; } }
  }
  // My move. Kept first: a restart right after it must not have forgotten what was sent.
  void playAt(int spot) {
    if (!reachable(_pub)) return;
    if (landing(now()->b, spot) < 0) { nav.toast(now()->b.kind == FOUR ? "that column is full" : "that square is taken"); return; }
    Match* m = _id ? find(_pub, _id) : nullptr;
    Match was;
    if (!m) {
      if (openWithOne(_pub) >= FROM_ONE) { nav.toast("finish a game with them first"); return; }
      if (!(m = room())) { nav.toast("too many games: finish one first"); return; }
      was = *m;
      if (was.id) noteGone(was.id);
      *m = _new;
      do m->id = esp_random(); while (!m->id || isGone(m->id));
    } else was = *m;
    if (!move(*m, spot)) { *m = was; return; }
    m->ts = app::now();
    if (!save()) { *m = was; nav.toast("no room to keep the game: not sent"); return; }
    _id = m->id;
    send(*m, 0);
    _armed = false; dirty = true;
  }
  // Someone looking at the game has read its messages. Not when there are words among them.
  void seen() {
    const ConvKey k = ConvKey::contact(_pub);
    const int n = history.unread(k);
    if (!n || n > 40) return;
    uint32_t* ids = (uint32_t*)ps_malloc(200 * sizeof(uint32_t));
    if (!ids) return;
    const int all = history.collect(k, ids, 200);
    const uint32_t mark = history.readMark(k);
    bool only = all > 0;
    for (int i = 0; i < all && only; i++) {
      const HistMsg* h = ids[i] > mark ? history.find(ids[i]) : nullptr;
      Msg g;
      if (h && !(h->flags & HF_OUT) && !parse(h->text, g)) only = false;
    }
    free(ids);
    if (only) history.markRead(k);
  }

  // Mine are full, theirs have a hole: told apart without the colours too.
  static void disc(Canvas& g, const Theme& t, int cx, int cy, int r, bool mine, uint16_t under) {
    const uint16_t c = mine ? t.green : t.amber;
    g.fillCircle(cx, cy, r, c);
    if (mine) g.drawCircle(cx, cy, r - 3, mixColor(c, t.bg, 0.35f));
    else g.fillCircle(cx, cy, r * 2 / 5, under);
  }
  static void sign(Canvas& g, uint16_t c, int cx, int cy, int r, bool cross, uint16_t under) {
    const int w = max(1, r / 6);
    if (cross) for (int i = -w; i <= w; i++) {
      g.drawLine(cx - r + i, cy - r, cx + r + i, cy + r, c);
      g.drawLine(cx - r + i, cy + r, cx + r + i, cy - r, c);
    } else { g.fillCircle(cx, cy, r, c); g.fillCircle(cx, cy, r - 2 * w, under); }
  }
  void four(Canvas& g, const Theme& t, const Match& m, const uint8_t* line, bool mine) {
    const int r = C4 / 2 - 3;
    const uint16_t wood = mixColor(t.panel, t.blue, 0.35f);
    g.fillRoundRect(X4 - 3, Y4 - 1, 7 * C4 + 6, 6 * C4 + 3, 6, wood);
    const float p = _fellAt ? motion::phase(_fellAt, FALL) : 1;
    const int goes = mine ? landing(m.b, _at) : -1;
    for (int i = 0; i < CELLS; i++) {
      const int cx = X4 + i % 7 * C4 + C4 / 2, cy = Y4 + i / 7 * C4 + C4 / 2;
      const uint8_t v = m.b.c[i];
      g.fillCircle(cx, cy, r, t.bg);
      if (v && !(i == m.last && p < 1)) disc(g, t, cx, cy, r, v == m.me, t.bg);
      if (i == goes) { g.drawCircle(cx, cy, r, t.green); g.drawCircle(cx, cy, r - 1, t.green); }
      if ((v && i == m.last && p >= 1 && m.end != WON && m.end != LOST) || memchr(line, i, 4)) { g.drawCircle(cx, cy, r + 1, t.white); g.drawCircle(cx, cy, r + 2, t.white); }
    }
    if (p < 1 && m.last >= 0) {
      const int cx = X4 + m.last % 7 * C4 + C4 / 2, to = Y4 + m.last / 7 * C4 + C4 / 2, from = Y4 - C4 / 2;
      disc(g, t, cx, from + (int)((to - from) * p * p), r, m.b.c[m.last] == m.me, t.bg);
    } else if (mine) disc(g, t, X4 + _at * C4 + C4 / 2, Y4 - C4 / 2 - 1, r, true, t.bg);
  }
  void three(Canvas& g, const Theme& t, const Match& m, const uint8_t* line, bool mine) {
    const bool cross = m.me == X;
    for (int i = 0; i < 9; i++) {
      const int x = X3 + i % 3 * C3, y = Y3 + i / 3 * C3;
      const uint8_t v = m.b.c[i];
      const bool in = memchr(line, i, 3) != nullptr;
      const uint16_t bg = in ? t.focus : t.panel;
      g.fillRoundRect(x + 2, y + 2, C3 - 4, C3 - 4, 6, bg);
      const bool hand = mine && i == _at;
      if (hand) { g.drawRoundRect(x + 2, y + 2, C3 - 4, C3 - 4, 6, t.green); g.drawRoundRect(x + 3, y + 3, C3 - 6, C3 - 6, 5, t.green); }
      else if (in || i == m.last) g.drawRoundRect(x + 2, y + 2, C3 - 4, C3 - 4, 6, in ? t.white : t.dim);
      const int r = C3 / 2 - 14;
      if (v) sign(g, v == m.me ? t.green : t.amber, x + C3 / 2, y + C3 / 2, r, v == X, bg);
      else if (hand) sign(g, mixColor(bg, t.green, 0.4f), x + C3 / 2, y + C3 / 2, r, cross, bg);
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
  void beside(Canvas& g, const Theme& t, const Match& m, const String& name, bool mine) {
    g.setFont(&fonts::Font2);
    const bool fresh = !m.b.n;
    char s[48];
    strlcpy(s, fresh ? "you start" : mine ? "your turn" : standing(m), sizeof(s));
    s[0] = toupper(s[0]);
    int y = lines(g, s, TOP + 8, mine || m.end == WON ? t.green : m.end == OPEN ? t.txt : t.amber, 2) + 8;
    auto side = [&](bool me, const char* label) {
      const uint8_t v = me ? m.me : 3 - m.me;
      if (m.b.kind == FOUR) disc(g, t, PX + 8, y + 8, 7, me, t.bg);
      else sign(g, me ? t.green : t.amber, PX + 8, y + 8, 6, v == X, t.bg);
      g.setTextColor(t.txt, t.bg);
      drawUtf8(g, label, PX + 22, y, PW - 22);
      y += 20;
    };
    side(true, "you");
    side(false, name.c_str());
    y += 6;
    // What there is to know or do now, the most urgent of it.
    const HistMsg* h = m.hist ? history.find(m.hist) : nullptr;
    const uint8_t st = h && (h->flags & HF_OUT) ? h->status : 255;
    if (m.wanted) lines(g, m.end == I_QUIT ? "they play on: tell them again" : "it never got there: send it again", y, t.amber, 3);
    else if (fresh) lines(g, BOARD_HAS_TOUCH && !_armed ? "your first move invites them" : BOARD_HAS_TOUCH ? "tap again to invite them" : BOARD_KEYS_ONLY ? "enter plays it and invites them" : "a press plays it and invites them", y, t.dim, 3);
    else if (mine) lines(g, BOARD_HAS_TOUCH ? (_armed ? "tap again to play it" : "tap a place") : BOARD_KEYS_ONLY ? "arrows, then enter" : "turn the wheel, then press", y, t.dim, 2);
    else if (lastMine(m) || m.end == I_QUIT) {
      if (st == ST_FAILED) lines(g, "not delivered: send it again", y, t.red, 3);
      else if (st != 255) lines(g, st == ST_DELIVERED ? "delivered" : "on its way", y, t.dim, 2);
    }
    if (fresh) return;
    if (BOARD_HAS_TOUCH) drawPill(g, PX, BTN_Y, PW, 26, t.panel, t.txt, "options");
    else { g.setTextColor(t.dim, t.bg); g.drawString(BOARD_KEYS_ONLY ? "ctrl: options" : "m: options", PX, H - 22); }
  }

  uint8_t _pub[32];
  uint32_t _id = 0, _sum = 0, _fellAt = 0;
  Match _new;
  int _at = 3;
  bool _armed = false, _lost = false;
};

bool onTop() { return s_view && nav.top() == s_view; }
bool watching(const uint8_t* pub, uint32_t id) { return s_view && nav.top() == s_view && s_view->is(pub, id) && !dimmer.asleep(); }
void open(const uint8_t* pub, uint32_t id) { if (find(pub, id) && !(s_view && nav.top() == s_view && s_view->is(pub, id))) nav.push(new MatchView(pub, id)); }
bool has(const uint8_t* pub, const char* text) { Msg g; return parse(text, g) && find(pub, g.id); }
bool openFrom(const uint8_t* pub, const char* text) {
  Msg g;
  if (!parse(text, g) || !find(pub, g.id)) return false;
  open(pub, g.id);
  return true;
}
static void begin(const uint8_t* pub, Kind k) {
  if (!reachable(pub)) return;
  nav.push(new MatchView(pub, k));
}

// ---- menus -------------------------------------------------------------------------------------------------
static void openOptions(const uint8_t* pubIn, uint32_t id) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  const Match* m = find(pub, id);
  if (!m) return;
  const Kind kind = (Kind)m->b.kind;
  auto* v = new MenuView(nameOf(kind));
  v->popup = true;
  const bool there = g_node && g_node->contact(pub);
  if (there && (lastMine(*m) || m->end == I_QUIT) && m->end != THEY_QUIT)
    v->action(m->end == I_QUIT ? "tell them again" : "send my last move again", [pub, id] { nav.pop(); again(find(pub, id), 0); });
  if (there && m->end == OPEN && !myTurn(*m))
    v->action("ask for the board again", [pub, id] { nav.pop(); again(find(pub, id), '?'); });
  v->submenu("open the chat", [pub] { nav.pop(); app::openThreadForContact(pub); });
  if (m->end == OPEN && there) {
    const bool first = m->b.n == 1, theirs = first && m->me == O;
    v->action(theirs ? "no thanks" : first ? "call it off" : "give up", [pub, id, first] {
      nav.pop();
      confirm(first ? "Call it off?" : "Give up?", "they get a message that says so", [pub, id] {
        Match* x = find(pub, id);
        if (!x || x->end != OPEN || !reachable(pub)) return;
        x->end = I_QUIT; x->wanted = false; x->ts = app::now();
        if (!save()) { x->end = OPEN; nav.toast("no room to keep the game: not sent"); return; }
        send(*x, '-');
        nav.invalidate();
      });
    });
  }
  if (m->end != OPEN && there) v->submenu("play again", [pub, kind] { nav.pop(); if (reachable(pub)) nav.replaceTop(new MatchView(pub, kind)); });
  if (m->end != OPEN || !there) v->action("take it off the list", [pub, id] {
    if (Match* x = find(pub, id)) { *x = Match(); noteGone(id); save(); }
    nav.pop();
  });
  nav.push(v);
}

static void gameRow(MenuView& v, const Match& m, bool named) {
  uint8_t pub[32];
  memcpy(pub, m.pub, 32);
  const uint32_t id = m.id;
  v.submenu(named ? who(pub) + (m.b.kind == FOUR ? ": four" : ": tic-tac-toe") : String(nameOf(m.b.kind)),
            [pub, id] { open(pub, id); },
            [pub, id]() -> String { const Match* x = find(pub, id); return String(x ? x->wanted ? "send again" : standing(*x) : ""); });
}
// Those that wait for me first, then the ones they have to move in, then what is over; in each the latest first.
static void gameRows(MenuView& v, const uint8_t* pub) {
  uint8_t o[MAX];
  int n = 0;
  auto rank = [](const Match& m) { return m.wanted || myTurn(m) ? 0 : m.end == OPEN ? 1 : 2; };
  for (int i = 0; i < MAX; i++) {
    const Match* m = at(i);
    if (!m || (pub && memcmp(m->pub, pub, 32))) continue;
    int k = n++;
    for (; k > 0; k--) {
      const Match& a = s_m[o[k - 1]];
      if (rank(a) < rank(*m) || (rank(a) == rank(*m) && a.ts >= m->ts)) break;
      o[k] = o[k - 1];
    }
    o[k] = (uint8_t)i;
  }
  for (int i = 0; i < n; i++) gameRow(v, s_m[o[i]], !pub);
}

void openWith(const uint8_t* pubIn) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  auto* v = new MenuView("Play with " + who(pub));
  auto fill = [pub](MenuView& m) {
    bool any = false;
    for (int i = 0; i < MAX && !any; i++) if (const Match* x = at(i)) any = !memcmp(x->pub, pub, 32);
    if (any) { gameRows(m, pub); m.header("start a new one"); }      // never a header first: the highlight starts there
    m.submenu(nameOf(FOUR), [pub] { begin(pub, FOUR); });
    m.submenu(nameOf(THREE), [pub] { begin(pub, THREE); });
    m.submenu("Reversi, checkers, mancala, 5 in a row", [pub] { table::openWith(ConvKey::contact(pub)); });
  };
  v->rebuild = fill;
  fill(*v);
  nav.push(v);
}

void openList() {
  auto* v = new MenuView("Games over the mesh");
  auto fill = [](MenuView& m) {
    gameRows(m, nullptr);
    m.submenu("invite someone", [] { nav.toast("pick someone, then \"play a game\" in their menu", 4000); app::openContacts(); });
  };
  v->rebuild = fill;
  fill(*v);
  nav.push(v);
}

}  // namespace match
