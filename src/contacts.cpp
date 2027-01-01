#include "app.h"
#include "node.h"
#include "selfcli.h"
#include "history.h"
#include "notify.h"
#include "matches.h"
#include "clip.h"
#include <esp_heap_caps.h>
#include <algorithm>

struct CRow {
  uint8_t pub[32];
  char name[32];
  uint8_t type, flags, pathLen;
  uint32_t lastmod;
  int32_t lat, lon;
  float distKm;                    // -1: nobody knows where; -2: not worked out yet
};

static const char* kindName(uint8_t t) {
  switch (t) { case 1: return "chat"; case 2: return "repeater"; case 3: return "room"; case 4: return "sensor"; }
  return "?";
}

static String pathText(uint8_t pathLen) {
  if (pathLen == OUT_PATH_UNKNOWN) return "flood";
  const uint8_t n = pathLen & 63;
  return n == 0 ? String("direct") : String(n) + (n == 1 ? " hop" : " hops");
}

// ---- adding one by its key ----------------------------------------------------------------
void addContactFlow(const uint8_t* pubIn, const String& name, uint8_t type) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  char hint[40];
  snprintf(hint, sizeof(hint), "a name for %02x%02x%02x%02x...", pub[0], pub[1], pub[2], pub[3]);
  auto* p = new PromptView("Add contact", hint, name, 31, [pub, type](const String& in) {
    String nm = in;
    nm.trim();
    if (!g_node || !nm.length()) return;
    if (g_node->contact(pub)) { nav.toast("you have that contact already"); return; }
    ContactInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.id = mesh::Identity(pub);
    strlcpy(ci.name, nm.c_str(), sizeof(ci.name));
    ci.type = type;
    ci.out_path_len = OUT_PATH_UNKNOWN;
    ci.lastmod = app::now();
    if (!g_node->addContact(ci)) { nav.toast("contact list is full"); return; }
    g_node->saveContactsNow();
    app::openContactDetail(pub);
    nav.toast("added. they need your key or advert too", 4000);
  });
  // Enter with no name closed the box without a word, and the key was gone.
  p->live = [](const String& v, String& say) {
    String s = v;
    s.trim();
    if (s.length()) return true;
    say = "needs a name";
    return false;
  };
  nav.push(p);
}

// The key typed or pasted: the box counts it, and stays open until it is one.
void addContactByKeyFlow() {
  auto* p = new PromptView("Add by public key", "64 hex characters, or a contact link", "", 160, [](const String& s) {
    clip::FoundKey k;
    if (!clip::findKey(s.c_str(), k)) return;
    if (g_node && g_node->contact(k.pub)) { nav.toast("you have that contact already"); app::openContactDetail(k.pub); return; }
    addContactFlow(k.pub, k.name, k.type);
  });
  p->live = [](const String& v, String& say) {
    clip::FoundKey k;
    if (clip::findKey(v.c_str(), k)) {
      if (g_node && g_node->isSelf(k.pub)) { say = "that is this device's own key"; return false; }
      say = "a public key: good";
      return true;
    }
    int n = 0;
    while (n < (int)v.length() && clip::nib(v[n]) >= 0) n++;
    if (v.length()) say = n == (int)v.length() ? String(n) + " of 64" : String("no public key in that yet");
    return false;
  };
  nav.push(p);
}

// ---- list ------------------------------------------------------------------------------------
class ContactListView : public View {
public:
  enum Filter : uint8_t { ALL, CHATS, REPEATERS, ROOMS, FAVS, NEAR, F_COUNT };
  enum Sort : uint8_t { RECENT, NAME, DISTANCE, S_COUNT };

  ContactListView() {
    _rows = (CRow*)heap_caps_malloc(sizeof(CRow) * MAX_CONTACTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    _order = (Place*)heap_caps_malloc(sizeof(Place) * MAX_CONTACTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    rebuild();
  }
  ~ContactListView() override { free(_rows); free(_order); }
  bool wantsAllKeys() override { return true; }
  void resume() override { rebuild(); dirty = true; }

  void tick() override {
    if (app::dark()) return;                 // nobody looks: once, when it is lit again
    const uint32_t now = millis(), age = now - _built;
    // Not under a highlight on the move, as long as it keeps going: ten seconds.
    const bool moving = now - _movedAt < 800;
    if (g_node && g_node->contactsGen() != _gen && age > (moving ? 10000 : 2000)) { rebuild(); dirty = true; }
    else if (now - _agedAt > 30000) {        // the "ago" columns, worked out as they are drawn
      _agedAt = now;
      if (!byDistance()) for (int i = 0; i < _n; i++) _rows[i].distKm = -2;      // this device may have moved
      else if (!moving) rebuild();
      dirty = true;
    }
  }
  void rotate(int d) override {
    const int n = _n + 2;                  // two control rows first
    _focus = constrain(_focus + d, 0, n - 1);   // stop at the ends; a wheel flick used to wrap past them
    _movedAt = millis();
    follow();
    if (!_hl.go(_focus - 2, _scroll)) dirty = true;
  }
  int slideRows(int (&y)[4]) override { return _hl.rows(y, _focus - 2, _scroll); }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }
  void key(char c) override {
    if (c == '\n') { press(); return; }
    if ((uint8_t)c < 0x20 || _filter.length() >= 16) return;
    _filter += c; _focus = 2; rebuild(); dirty = true;
  }
  const char* typed(int& before) override { before = _filter.length(); return _filter.c_str(); }
  bool backspace() override {
    if (!_filter.length()) return false;
    _filter.remove(_filter.length() - 1); rebuild(); dirty = true;
    return true;
  }
  void press() override {
    if (_focus == 0) { _type = (_type + 1) % F_COUNT; rebuild(); dirty = true; return; }
    if (_focus == 1) { _sort = (_sort + 1) % S_COUNT; rebuild(); dirty = true; return; }
    const int i = _focus - 2;
    if (i < _n) app::openContactDetail(row(i).pub);
  }

  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    char right[48];
    if (_filter.length()) snprintf(right, sizeof(right), "/%s  %d", _filter.c_str(), _n);
    else snprintf(right, sizeof(right), "%d of %d  type to search", _n, g_node ? g_node->getNumContacts() : 0);
    g.setFont(&fonts::Font2);
    if (_lo < TOP) {
    drawHeader(g, "Contacts", right);
    static const char* FN[] = {"All", "Chats", "Repeaters", "Rooms", "Favourites", "Nearby"};
    static const char* SN[] = {"Recent", "Name", "Distance"};
    const int cy = L::BODY_Y + 3;
    char a[24], b[24];
    snprintf(a, sizeof(a), "show: %s", FN[_type]);
    snprintf(b, sizeof(b), "sort: %s", SN[_sort]);
    const int aw = g.textWidth(a) + 20, bw = g.textWidth(b) + 20;
    drawPill(g, 8, cy, aw, 20, _focus == 0 ? t.green : t.line, _focus == 0 ? t.bg : t.txt, a);
    drawPill(g, 16 + aw, cy, bw, 20, _focus == 1 ? t.green : t.line, _focus == 1 ? t.bg : t.txt, b);
    }

    const int top = TOP, rowH = ROW, visible = SHOWN;
    const int sel = _focus - 2;
    follow();
    if (_lo <= 0) _hl.whole(sel < _n ? sel : -1, _scroll);
    if (!_n) {
      g.setTextColor(t.dim, t.bg);
      g.drawString(g_node && g_node->getNumContacts() ? "no matches" : "no contacts yet - they appear as adverts arrive", 14, top + 8);
    }
    // The highlight lies under the rows: their words are written straight over it.
    if (sel >= 0 && sel < _n) { g.fillRect(0, _hl.y(), L::W, rowH, t.focus); g.fillRect(0, _hl.y(), 3, rowH, t.green); }
    for (int i = _scroll; i < _n && i < _scroll + visible; i++) {
      CRow& r = row(i);
      const int y = top + (i - _scroll) * rowH;
      const bool on = i == sel;
      if (y >= _hi || y + rowH <= _lo) continue;
      if (r.distKm == -2) {
        double la, lo;
        r.distKm = (r.lat || r.lon) && app::myPosition(la, lo) ? (float)app::distanceKm(la, lo, r.lat / 1e6, r.lon / 1e6) : -1.0f;
      }
      drawAvatar(g, 22, y + rowH / 2, 12, r.name, r.type);
      char nm[40];
      sanitize(r.name, nm, sizeof(nm) - 4);
      richFit(g, nm, 190);
      g.setTextColor(on ? t.green : t.white);
      drawRich(g, nm, 42, y + 7);
      int rx = L::W - 12;
      if (r.flags & 1) { g.setTextColor(t.amber); rx -= 10; g.drawString("*", rx, y + 7); rx -= 6; }
      const char* ago = timeAgo(r.lastmod);
      g.setTextColor(t.dim);
      rx -= max(44, (int)g.textWidth(ago) + 6);          // "long ago" is wider than a time
      g.drawString(ago, L::W - 12 - (r.flags & 1 ? 16 : 0) - g.textWidth(ago), y + 7);
      String p = pathText(r.pathLen);
      rx -= 60;
      g.drawString(p, rx + 54 - g.textWidth(p), y + 7);
      if (r.distKm >= 0) {
        const char* dt = app::fmtDistance(r.distKm);
        rx -= 70;
        g.drawString(dt, rx + 64 - g.textWidth(dt), y + 7);
      }
    }
    drawScrollbar(g, _n, _scroll, visible, top, L::H - top);
  }

private:
  static constexpr int TOP = L::BODY_Y + 28, ROW = 30, SHOWN = (L::H - TOP) / ROW;
  void follow() {
    const int sel = _focus - 2;
    if (sel < 0) _scroll = 0;
    else if (sel < _scroll) _scroll = sel;
    else if (sel >= _scroll + SHOWN) _scroll = sel - SHOWN + 1;
  }
  bool match(const ContactInfo& c) {
    switch (_type) {
      case CHATS: if (c.type != ADV_TYPE_CHAT) return false; break;
      case REPEATERS: if (c.type != ADV_TYPE_REPEATER) return false; break;
      case ROOMS: if (c.type != ADV_TYPE_ROOM) return false; break;
      case FAVS: if (!(c.flags & 1)) return false; break;
      default: break;
    }
    if (_filter.length() && !strcasestr(c.name, _filter.c_str())) return false;
    return true;
  }

  bool byDistance() const { return _type == NEAR || _sort == DISTANCE; }

  void rebuild() {
    // The highlight stays on the person, not on the row number: an advert re-sorts the
    // list, and a press then opened whoever had moved there.
    uint8_t held[32];
    const bool holding = _focus > 2 && _focus - 2 < _n && _rows;
    if (holding) memcpy(held, row(_focus - 2).pub, 32);
    _n = 0;
    _built = millis();
    if (!g_node || !_rows || !_order) return;
    _gen = g_node->contactsGen();
    double mlat = 0, mlon = 0;
    const bool where = byDistance(), haveMe = where && app::myPosition(mlat, mlon);
    const int32_t myLat = (int32_t)(mlat * 1e6), myLon = (int32_t)(mlon * 1e6);
    const uint8_t s = _type == NEAR ? (uint8_t)DISTANCE : _sort;
    ContactsIterator it = g_node->startContactsIterator();
    ContactInfo c;
    while (it.hasNext(g_node, c) && _n < MAX_CONTACTS) {
      if (!c.type || !match(c)) continue;
      CRow& r = _rows[_n];
      memcpy(r.pub, c.id.pub_key, 32);
      strlcpy(r.name, c.name, sizeof(r.name));
      r.type = c.type; r.flags = c.flags; r.pathLen = c.out_path_len;
      r.lastmod = c.lastmod; r.lat = c.gps_lat; r.lon = c.gps_lon;
      r.distKm = !where ? -2.0f : haveMe && (c.gps_lat || c.gps_lon) ? app::quickKm(myLat, myLon, c.gps_lat, c.gps_lon) : -1.0f;
      if (_type == NEAR && (r.distKm < 0 || r.distKm > 50)) continue;
      // What it is sorted by, smallest first: the latest, the nearest, or how the name begins.
      Place& p = _order[_n];
      p.i = _n; p.fav = c.flags & 1;
      if (s == NAME) { p.key = 0; for (int k = 0, on = 1; k < 4; k++) { on = on && r.name[k]; p.key = p.key << 8 | (on ? (uint8_t)tolower((uint8_t)r.name[k]) : 0); } }
      else if (s == DISTANCE) p.key = r.distKm < 0 ? UINT32_MAX : (uint32_t)(r.distKm * 1000);
      else p.key = ~r.lastmod;
      _n++;
    }
    // The places are sorted, not the rows: those are ten times the size, in the slow memory.
    const CRow* rows = _rows;
    std::sort(_order, _order + _n, [s, rows](const Place& a, const Place& b) {
      if (a.fav != b.fav) return a.fav > b.fav;                 // favourites first
      if (a.key != b.key) return a.key < b.key;
      if (s == NAME) if (const int d = strcasecmp(rows[a.i].name, rows[b.i].name)) return d < 0;
      return a.i < b.i;
    });
    if (holding) for (int i = 0; i < _n; i++) if (!memcmp(row(i).pub, held, 32)) { _focus = i + 2; break; }
    if (_focus > _n + 1) _focus = _n + 1;
  }

  struct Place { uint32_t key; uint16_t i; uint8_t fav; };
  CRow& row(int i) { return _rows[_order[i].i]; }
  CRow* _rows = nullptr;
  Place* _order = nullptr;                       // the rows' order
  int _n = 0, _focus = 2, _scroll = 0;
  uint8_t _type = ALL, _sort = RECENT;
  uint32_t _gen = 0, _built = 0, _movedAt = 0, _agedAt = millis();
  int _lo = 0, _hi = L::H;                       // the rows of the screen being drawn
  motion::RowMark _hl{TOP, ROW, TOP + ROW * SHOWN};
  String _filter;
};

// ---- admin / terminal ---------------------------------------------------------------------------
class TerminalView : public View {
public:
  explicit TerminalView(const uint8_t* pub) { memcpy(_pub, pub, 32); }
  bool wantsAllKeys() override { return true; }
  void tick() override {
    if (g_node && g_node->cliGen != _gen) { wrap(); dirty = true; }      // a reply came in
    if (millis() - _blink > 530) { _blink = millis(); _caret = !_caret; _box = true; }
  }
  // Typing and the cursor's blink: the line you type in, alone.
  int slideRows(int (&y)[4]) override { if (!_box) return 0; _box = false; y[0] = L::H - 26; y[1] = L::H; return 1; }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; draw(g); _lo = 0; }
  void key(char c) override {
    if (c == '\n') { run(); return; }
    if ((uint8_t)c >= 0x20 && _cmd.length() < 60) { _cmd += c; _box = true; }
  }
  // The wheel held: what was copied goes in.
  bool holds() override { return clip::has(); }
  void hold() override {
    const String s = clip::line();
    if (_cmd.length() + s.length() > 60) { nav.toast("what you copied is too long for a command"); return; }
    _cmd += s; dirty = true;
  }
  const char* typed(int& before) override { before = _cmd.length(); return _cmd.c_str(); }
  bool backspace() override {
    if (!_cmd.length()) return false;
    _cmd.remove(_cmd.length() - 1); _box = true; return true;
  }
  void rotate(int d) override {
    if (!g_node) return;
    _scroll = constrain(_scroll - d, 0, max(0, (int)_rows.size() - LINES));
    dirty = true;
  }
  void press() override {
    if (_cmd.length()) { run(); return; }
    auto* m = new MenuView("Commands");
    if (g_node && g_node->isSelf(_pub)) {
      m->action("help", [this] { nav.pop(); send("help"); });
      // A setting: its words go in the command line, to be finished there. One that can only
      // be read is read.
      for (int i = 0; selfcli::name(i); i++) {
        const String c = String(selfcli::canSet(i) ? "set " : "get ") + selfcli::name(i);
        m->value(c, [i] { return selfcli::now(i); }, [this, i, c] {
          nav.pop();
          if (selfcli::canSet(i)) { _cmd = c + " "; dirty = true; } else send(c);
        });
      }
      for (const char* c : {"ver", "clock", "advert", "advert.zerohop", "gps advert", "stats-core", "stats-radio", "stats-packets", "reboot"})
        m->action(c, [this, c] { nav.pop(); send(c); });
      m->action("clear this log", [] { nav.pop(); if (g_node) g_node->cliClear(); });
      nav.push(m);
      return;
    }
    static const char* CMDS[] = { "ver", "clock", "clock sync", "neighbors", "get radio", "get tx",
                                  "get repeat", "get af", "get name", "get lat", "get lon",
                                  "get advert.interval", "get flood.max", "stats-core", "stats-radio",
                                  "stats-packets", "advert" };
    uint8_t pub[32];
    memcpy(pub, _pub, 32);
    for (const char* c : CMDS) {
      String s = c;
      m->action(s, [pub, s] { nav.pop(); if (g_node) g_node->sendCli(pub, s.c_str()); });
    }
    m->action("reboot the node", [pub] {
      confirm("Reboot repeater?", "it will be off the air for a few seconds",
              [pub] { nav.pop(); if (g_node) g_node->sendCli(pub, "reboot"); });
    });
    m->action("clear this log", [] { nav.pop(); if (g_node) g_node->cliClear(); });
    nav.push(m);
  }
  void draw(Canvas& g) override {
    g.setFont(&fonts::Font2);
    if (_lo < L::H - 26) { _box = false; drawLog(g); }
    const Theme& t = nav.theme();
    const int y = L::H - 26;
    g.fillRoundRect(6, y, L::W - 12, 24, 6, t.panel);
    g.setTextColor(t.green, t.panel);
    g.drawString(">", 14, y + 4);
    g.setTextColor(t.white, t.panel);
    const char* tail = _cmd.c_str();                   // a long one: its end, where the typing is
    while (*tail && g.textWidth(tail) > L::W - 52) tail++;
    g.drawString(tail, 28, y + 4);
    if (_caret) g.fillRect(29 + g.textWidth(tail), y + 5, 2, 14, t.green);
  }
private:
  static constexpr int LINES = 8, LINE_H = 17;
  void drawLog(Canvas& g) {
    const Theme& t = nav.theme();
    ContactInfo* c = g_node ? g_node->contact(_pub) : nullptr;
    char title[48];
    snprintf(title, sizeof(title), "Console  %s", c ? c->name : "?");
    const uint8_t ls = g_node ? g_node->loginState(_pub) : 0;
    const bool self = g_node && g_node->isSelf(_pub);
    if (self) strlcpy(title, "Console", sizeof(title));
    drawHeader(g, title, self ? "this device" : ls == 2 ? (g_node->loginIsAdmin() ? "admin" : "guest") : ls == 1 ? "logging in" : "not logged in");
    const int top = L::BODY_Y + 2;
    if (g_node && g_node->cliGen != _gen) wrap();
    const int n = _rows.size();
    const int first = max(0, n - LINES - _scroll);
    for (int i = 0; i < LINES && first + i < n; i++) {
      const int y = top + i * LINE_H;
      const Row& r = _rows[first + i];
      const char* l = g_node->cliLog[r.line];
      char safe[InwNode::CLI_LEN];
      sanitize(l + 2, safe, sizeof(safe));
      g.setTextColor(l[0] == '>' ? t.green : t.txt, t.bg);
      if (l[0] == '>' && !r.from) g.drawString(">", 10, y);
      drawRich(g, safe + r.from, 20, y, r.len);
    }
    if (!n) { g.setTextColor(t.dim, t.bg); g.drawString("type a command, or press for a list", 10, top + 4); }
  }
  void run() {
    if (!g_node || !_cmd.length()) return;
    send(_cmd);
  }
  // What could take this device off the mesh is asked about first, and stays in the command
  // line when the answer is no.
  void send(const String& cmd) {
    String ask, detail;
    if (g_node && g_node->isSelf(_pub) && selfcli::question(cmd.c_str(), ask, detail)) confirm(ask, detail, [this, cmd] { go(cmd); });
    else go(cmd);
  }
  void go(const String& cmd) {
    if (!g_node) return;
    if (!g_node->sendCli(_pub, cmd.c_str())) nav.toast("send failed");
    _cmd = "";
    dirty = true;
  }
  // The log as rows of this screen: a repeater's reply (or a key, or help) is longer than one.
  // What was typed last stays in sight with the beginning of its answer.
  void wrap() {
    _gen = g_node->cliGen;
    _rows.clear();
    Canvas& g = nav.ruler();
    g.setFont(&fonts::Font2);
    int asked = 0;
    for (int i = 0; i < g_node->cliCount; i++) {
      const char* l = g_node->cliLog[i];
      if (l[0] == '>') asked = _rows.size();
      char safe[InwNode::CLI_LEN];
      sanitize(l + 2, safe, sizeof(safe));
      uint16_t st[12]; uint8_t ln[12];
      const int n = wrapText(g, safe, L::W - 32, st, ln, 12);
      if (!n) _rows.push_back({(uint8_t)i, 0, 0});
      for (int k = 0; k < n; k++) {
        while (k && ln[k] && safe[st[k]] == ' ') { st[k]++; ln[k]--; }      // broken at a wide gap: the rest of it isn't the next row's
        _rows.push_back({(uint8_t)i, (uint8_t)st[k], ln[k]});
      }
    }
    _scroll = max(0, (int)_rows.size() - LINES - asked);
  }
  struct Row { uint8_t line, from, len; };
  std::vector<Row> _rows;
  uint8_t _pub[32];
  String _cmd;
  uint32_t _gen = 0, _blink = 0;
  int _scroll = 0, _lo = 0;
  bool _caret = true, _box = false;
};

static void loginFlow(const uint8_t* pubIn, bool thenConsole) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  prompt("Log in", "password (blank for guest)", "", 15, [pub, thenConsole](const String& pw) {
    if (!g_node || !g_node->login(pub, pw.c_str())) { nav.toast("could not send login"); return; }
    nav.toast("logging in...");
    if (thenConsole) nav.push(new TerminalView(pub));
  }, true);
}

static void statusPage(const uint8_t* pubIn) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  if (!g_node || !g_node->requestStatus(pub)) { nav.toast("request failed"); return; }
  const uint32_t started = millis();
  nav.push(new TextPageView("Status", [pub, started](std::vector<String>& out) {
    const RemoteStatus& s = g_node->lastStatus();
    if (!s.valid || memcmp(s.pub, pub, 6)) {
      out.push_back(millis() - started > 20000 ? "no answer (out of range, or needs a login)" : "asking...");
      return;
    }
    char b[64];
    snprintf(b, sizeof(b), "battery      %.2f V", s.battMv / 1000.0); out.push_back(b);
    snprintf(b, sizeof(b), "uptime       %lud %luh %lum", (unsigned long)(s.upSecs / 86400),
             (unsigned long)(s.upSecs / 3600 % 24), (unsigned long)(s.upSecs / 60 % 60)); out.push_back(b);
    snprintf(b, sizeof(b), "noise floor  %d dBm", s.noiseFloor); out.push_back(b);
    snprintf(b, sizeof(b), "last rssi    %d dBm   snr %.1f dB", s.lastRssi, s.lastSnr4 / 4.0); out.push_back(b);
    snprintf(b, sizeof(b), "packets      rx %lu  tx %lu", (unsigned long)s.recv, (unsigned long)s.sent); out.push_back(b);
    snprintf(b, sizeof(b), "flood        rx %lu  tx %lu", (unsigned long)s.recvFlood, (unsigned long)s.sentFlood); out.push_back(b);
    snprintf(b, sizeof(b), "direct       rx %lu  tx %lu", (unsigned long)s.recvDirect, (unsigned long)s.sentDirect); out.push_back(b);
    snprintf(b, sizeof(b), "airtime      %lu min   queue %u", (unsigned long)(s.airSecs / 60), s.txQueue); out.push_back(b);
    snprintf(b, sizeof(b), "round trip   %lu ms", (unsigned long)s.rtt); out.push_back(b);
  }, 500));
}

static void telemetryPage(const uint8_t* pubIn) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  if (!g_node || !g_node->requestTelemetry(pub)) { nav.toast("request failed"); return; }
  const uint32_t started = millis();
  nav.push(new TextPageView("Telemetry", [started](std::vector<String>& out) {
    if (!g_node->telemetryText[0]) { out.push_back(millis() - started > 20000 ? "no answer" : "asking..."); return; }
    String s = g_node->telemetryText;
    int a = 0;
    while (a < (int)s.length()) {
      int e = s.indexOf('\n', a);
      if (e < 0) e = s.length();
      out.push_back(s.substring(a, e));
      a = e + 1;
    }
  }, 500));
}

static void tracePage(const uint8_t* pubIn) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  if (!g_node || !g_node->trace(pub)) { nav.toast("no route to trace (needs a known path or a repeater)"); return; }
  const uint32_t started = millis();
  nav.push(new TextPageView("Trace", [started](std::vector<String>& out) {
    const TraceResult& r = g_node->lastTrace();
    if (!r.valid) { out.push_back(millis() - started > 25000 ? "no answer - a hop is down or out of range" : "tracing..."); return; }
    char b[64];
    snprintf(b, sizeof(b), "%u hop%s, %lu ms round trip", r.hops, r.hops == 1 ? "" : "s", (unsigned long)r.rtt); out.push_back(b);
    for (uint8_t i = 0; i < r.hops; i++) {
      ContactInfo* c = g_node->contactByPrefix(&r.hashes[i], 1);
      snprintf(b, sizeof(b), "%2u  %02x %-18.18s  snr %5.1f dB", i + 1, r.hashes[i], c ? c->name : "", r.snr4[i] / 4.0);
      out.push_back(b);
    }
    snprintf(b, sizeof(b), "back to us  snr %.1f dB", r.finalSnr4 / 4.0); out.push_back(b);
  }, 500));
}

// ---- one contact -----------------------------------------------------------------------------------
static void buildContact(MenuView& m, const uint8_t* pubIn) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  ContactInfo* c = g_node ? g_node->contact(pub) : nullptr;
  if (!c) { m.info("contact", []() -> String { return String("no longer in the list"); }); return; }
  m.setTitle(c->name);
  const uint8_t type = c->type;
  const bool infra = type == ADV_TYPE_REPEATER || type == ADV_TYPE_ROOM;
  if (type != ADV_TYPE_REPEATER) m.action(type == ADV_TYPE_ROOM ? "open room" : "send message", [pub] { app::openThreadForContact(pub); });
  if (type == ADV_TYPE_CHAT) m.submenu("play a game", [pub] { match::openWith(pub); });
  if (infra) {
    m.action("log in + console", [pub] {
      if (g_node && g_node->loginState(pub) == 2) nav.push(new TerminalView(pub));
      else loginFlow(pub, true);
    });
    m.action("status", [pub] { statusPage(pub); });
  }
  m.action("telemetry", [pub] { telemetryPage(pub); });
  m.action("trace route", [pub] { tracePage(pub); });
  if (type != ADV_TYPE_REPEATER)
    m.value("notifications", [pub]() -> String { return notifyModeName(notifyMode(ConvKey::contact(pub))); }, [pub] {
      const ConvKey k = ConvKey::contact(pub);
      setNotifyMode(k, (notifyMode(k) + 1) % NM_COUNT);
    });
  m.toggle("favourite", [pub] { ContactInfo* x = g_node->contact(pub); return x && (x->flags & 1); },
           [pub] { g_node->toggleFavourite(pub); });
  m.header("details");
  m.info("type", [pub]() -> String { ContactInfo* x = g_node->contact(pub); return String(x ? kindName(x->type) : "?"); });
  m.info("route", [pub]() -> String { ContactInfo* x = g_node->contact(pub); return x ? pathText(x->out_path_len) : String("?"); });
  m.info("last heard", [pub]() -> String { ContactInfo* x = g_node->contact(pub);
    return x && x->lastmod ? String(timeAgo(x->lastmod)) + "  " + clockText(x->lastmod, true) : String("never"); });
  m.info("position", [pub]() -> String { ContactInfo* x = g_node->contact(pub);
    if (!x || (!x->gps_lat && !x->gps_lon)) return String("not shared");
    return String(x->gps_lat / 1e6, 4) + ", " + String(x->gps_lon / 1e6, 4); });
  m.info("distance", [pub]() -> String { ContactInfo* x = g_node->contact(pub); double la, lo;
    if (!x || (!x->gps_lat && !x->gps_lon) || !app::myPosition(la, lo)) return String("-");
    return String(app::fmtDistance(app::distanceKm(la, lo, x->gps_lat / 1e6, x->gps_lon / 1e6))); });
  m.value("public key", [pub]() -> String { char h[20]; mesh::Utils::toHex(h, pub, 6); return String(h) + "...  copy"; },
          [pub] { char h[65]; mesh::Utils::toHex(h, pub, 32); clip::copy(h, "public key"); });
  m.header("manage");
  if (c->gps_lat || c->gps_lon) {
    const double la = c->gps_lat / 1e6, lo = c->gps_lon / 1e6;
    const String nm = c->name;
    m.action("show on map", [la, lo, nm] { app::openMap(la, lo, nm.c_str()); });
  }
  m.action("reset route (flood next)", [pub] { g_node->resetPath(pub); nav.toast("route reset"); });
  m.action("share contact nearby", [pub] { nav.toast(g_node->shareContact(pub) ? "shared zero-hop" : "share failed"); });
  m.action("clear chat history", [pub] {
    confirm("Clear chat?", "messages with this contact are removed from this device",
            [pub] { history.clearConv(ConvKey::contact(pub)); nav.toast("cleared"); });
  });
  m.action("forget contact", [pub] {
    confirm("Forget contact?", "removes it until it adverts again",
            [pub] { if (g_node->forgetContact(pub)) { nav.pop(); nav.toast("forgotten"); } });
  });
}

void app::openContactDetail(const uint8_t* pubIn) {
  uint8_t pub[32];
  memcpy(pub, pubIn, 32);
  auto* m = new MenuView("Contact");
  m->rebuild = [pub](MenuView& v) { buildContact(v, pub); };
  buildContact(*m, pub);
  nav.push(m);
}

void app::openContacts() { nav.push(new ContactListView()); }

// Used by the tools (discover list) to open a node that may not be a contact yet.
void openTerminalFor(const uint8_t* pub) { nav.push(new TerminalView(pub)); }
