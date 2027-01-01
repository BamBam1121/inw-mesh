// Chat list and conversation thread.

#include "app.h"
#include "node.h"
#include "history.h"
#include "regions.h"
#include "regional.h"
#include "archive.h"
void openChannelRegionScope(const uint8_t* secret16);   // settings_ui.cpp
#include "notify.h"
#include "matches.h"
#include "tables.h"
#include "tableview.h"
#include "fx.h"
#include "flow.h"
#include "clip.h"
#include <Preferences.h>

ConvKey g_openConv;                 // the thread on screen, for notification muting
class ThreadView;
static const ThreadView* s_openBy = nullptr;   // whose it is: the same chat can be open twice, one over the other

// Chat text size (Settings > Display > chat text size, GitHub #14). Only the
// messages themselves grow; names, times and the rest of the screen stay as they
// are. Normal is the 16 px font every build has used, at the same 17 px lines.
// Older saved settings read this byte from what was spare space: anything out of
// range is normal.
static uint8_t chatSize() { return ui_settings.chatText <= 2 ? ui_settings.chatText : 0; }
static const lgfx::IFont* chatFont() {
  switch (chatSize()) {
    case 1:  return &fonts::DejaVu18;
    case 2:  return &fonts::DejaVu24;
    default: return &fonts::Font2;
  }
}
// Line spacing for the font set now, and how far down an emoji (16 px) sits to
// line up with it. Normal: 17 and 0, as before.
static int chatLineH(lgfx::LovyanGFX& g) { return chatSize() ? g.fontHeight() + 2 : 17; }
static int chatEmojiDrop(lgfx::LovyanGFX& g) { return chatSize() ? max(0, ((int)g.fontHeight() - 16) / 2) : 0; }
// A bigger font fits fewer words: on a wide screen (the pager's) the bubbles may
// then use the full width.
static int chatBubbleMax() { return chatSize() ? max(320, L::W - 16) : 320; }
// The box you type in grows with it, and what you type is in the same font. Normal
// is the 24 px bar as before; the messages end 4 px above it.
static int composeH() { return chatSize() == 2 ? 36 : chatSize() == 1 ? 30 : 24; }
static int composeTop() { return L::H - composeH() - 4; }

// ---- helpers ------------------------------------------------------------------------
static bool channelName(const ConvKey& k, char* out, size_t cap, int* idxOut = nullptr) {
  if (!g_node) return false;
  const int idx = g_node->findChannelBySecret(k.id);
  if (idx < 0) return false;
  ChannelDetails ch;
  g_node->getChannel(idx, ch);
  strlcpy(out, ch.name, cap);
  if (idxOut) *idxOut = idx;
  return true;
}

static void convName(const ConvKey& k, char* out, size_t cap, uint8_t* kind = nullptr) {
  if (k.type == CONV_CHANNEL) {
    if (kind) *kind = 10;
    if (!channelName(k, out, cap)) strlcpy(out, "(removed channel)", cap);
    return;
  }
  ContactInfo* c = g_node ? g_node->contactByPrefix(k.id, 6) : nullptr;
  if (kind) *kind = c ? c->type : 1;
  if (c) { strlcpy(out, c->name, cap); return; }
  HistMsg* m = history.last(k);
  if (m && !(m->flags & HF_OUT) && m->sender[0]) strlcpy(out, m->sender, cap);
  else snprintf(out, cap, "%02x%02x%02x%02x", k.id[0], k.id[1], k.id[2], k.id[3]);
}

// ---- quick replies / message actions -----------------------------------------------------
class ThreadView;
static void openQuickReplies(ThreadView* t);
static void openEmojiPicker(ThreadView* t);
static void openMessageActions(ThreadView* t, uint32_t id);
void addContactFlow(const uint8_t* pub, const String& name, uint8_t type);      // contacts.cpp
void addContactByKeyFlow();
void addPrivateChannelFlow();

// Chats kept at the top of the list, whatever comes in. A key of their own in NVS.
static constexpr int MAX_PINS = 12;
static ConvKey s_pins[MAX_PINS];
static int s_pinN = -1;                    // -1: not read yet
static void loadPins() {
  if (s_pinN >= 0) return;
  s_pinN = 0;
  Preferences p;
  if (!p.begin("inw-pins", true)) return;
  s_pinN = p.getBytes("top", s_pins, sizeof(s_pins)) / sizeof(ConvKey);
  p.end();
}
static bool pinned(const ConvKey& k) {
  loadPins();
  for (int i = 0; i < s_pinN; i++) if (s_pins[i] == k) return true;
  return false;
}
static void setPinned(const ConvKey& k, bool on) {
  if (pinned(k) == on) return;
  if (on) {
    if (s_pinN >= MAX_PINS) { nav.toast("12 at the top is the most"); return; }
    s_pins[s_pinN++] = k;
  } else {
    int n = 0;
    for (int i = 0; i < s_pinN; i++) if (!(s_pins[i] == k)) s_pins[n++] = s_pins[i];
    s_pinN = n;
  }
  Preferences p;
  if (!p.begin("inw-pins", false)) return;
  if (s_pinN) p.putBytes("top", s_pins, s_pinN * sizeof(ConvKey)); else p.remove("top");
  p.end();
}

// What was half written in a chat when it was left: there again when it is opened, and
// marked in the list. In memory only.
struct Draft { ConvKey k; String text; };
static std::vector<Draft> s_drafts;
static const char* draftOf(const ConvKey& k) {
  for (const Draft& d : s_drafts) if (d.k == k) return d.text.c_str();
  return "";
}
static void keepDraft(const ConvKey& k, const String& text) {
  for (size_t i = 0; i < s_drafts.size(); i++) {
    if (!(s_drafts[i].k == k)) continue;
    if (text.length()) s_drafts[i].text = text; else s_drafts.erase(s_drafts.begin() + i);
    return;
  }
  if (!text.length()) return;
  if (s_drafts.size() >= 24) s_drafts.erase(s_drafts.begin());
  s_drafts.push_back({k, text});
}

// A game's message is shown without the board it ends with (matchrules.h, tables.h).
static const char* shownText(const HistMsg& m, char* b, size_t cap) {
  return table::wordsOf(m.text, b, cap) || (m.conv.type == CONV_CONTACT && match::wordsOf(m.text, b, cap)) ? b : m.text;
}

// The day a message falls on here, counted in days; -1: its time isn't known.
static int32_t dayOf(uint32_t ts) { return ts && app::timeValid() ? (int32_t)(((int64_t)ts + regional::offsetMin(ts) * 60) / 86400) : -1; }

// ---- thread ---------------------------------------------------------------------------------
class ThreadView : public View {
  static constexpr uint16_t MAX_IDS = 200;
public:
  explicit ThreadView(const ConvKey& k) : _key(k) {
    g_openConv = k; s_openBy = this;
    // Where "new" starts. Captured before marking read, and kept while the
    // thread stays open, so the line doesn't vanish the moment you look.
    if (history.unread(k)) _newAfter = history.readMark(k);
    _compose = draftOf(k);
    refresh();                             // marks it read
    if (ui_settings.chatOpens != 1) openAtNew();
    // A room server only talks to logged-in clients; try the guest login once.
    ContactInfo* c = contact();
    if (c && c->type == ADV_TYPE_ROOM && g_node->loginState(c->id.pub_key) == 0)
      g_node->login(c->id.pub_key, "");
  }
  ~ThreadView() override { if (s_openBy == this) { g_openConv = ConvKey(); s_openBy = nullptr; } }
  bool wantsAllKeys() override { return true; }

  ContactInfo* contact() {
    return (_key.type == CONV_CONTACT && g_node) ? g_node->contactByPrefix(_key.id, 6) : nullptr;
  }

  void resume() override { g_openConv = _key; s_openBy = this; if (_compose != draftOf(_key)) { _compose = draftOf(_key); _cur = -1; } refresh(); dirty = true; }

  void refresh() {
    // The picked message, and the one the page opened at, by what they are and not by
    // where: with 200 of them each new one pushes the oldest out and all the others up.
    const uint32_t sel = _sel >= 0 && _sel < _n ? _ids[_sel] : 0, foot = held() ? _ids[_held] : 0;
    _n = history.collect(_key, _ids, MAX_IDS);
    _gen = history.gen;
    auto find = [&](uint32_t id) { int i = _n - 1; while (i > 0 && _ids[i] > id) i--; return i; };
    if (_sel >= 0) _sel = find(sel);
    if (_held >= 0) _held = find(foot);
    _today = dayOf(app::now());
    history.markRead(_key);
    _gen = history.gen;
    memset(_h, 0, sizeof(_h));
    noticeChanges();
  }

  void tick() override {
    if (history.gen != _gen) { refresh(); dirty = true; }
    if (millis() - _blinkAt > 530) { _blinkAt = millis(); _caret = !_caret; if (_sel < 0) _box = true; }
    if (millis() - _headAt > 1000) {                    // "logging in", "3m": said once it has changed
      char title[40], sub[40];
      headText(title, sub);
      if (strcmp(title, _title) || strcmp(sub, _sub)) dirty = true;
      if (dayOf(app::now()) != _today) { refresh(); dirty = true; }        // midnight, or the clock was just set
    }
  }

  void setCompose(const String& s) { _compose = s; keep(); _cur = -1; _spaceAt = -1; toNewest(); }
  // A name or a quote put before what is typed already.
  void putBefore(const String& s) {
    if ((int)(_compose.length() + s.length()) > maxLen()) { nav.toast("no room for it with what you typed"); return; }
    setCompose(s + _compose);
  }
  // Text put in where the cursor is (an emoji from the picker).
  void insertAtCursor(const String& s) {
    if ((int)(_compose.length() + s.length()) > maxLen() + 4) return;
    const int at = cursorAt();
    _compose = _compose.substring(0, at) + s + _compose.substring(at);
    keep();
    if (_cur >= 0) _cur = at + s.length();
    _spaceAt = -1; _sel = -1; dirty = true;
  }
  const String& compose() const { return _compose; }
  const ConvKey& key() const { return _key; }

  void key(char c) override {
    if (c == '\n') { send(); return; }
    if ((uint8_t)c < 0x20 || (uint8_t)c > 0x7E) return;
    if ((int)_compose.length() >= maxLen()) return;
    const int at = cursorAt();
    if (_cur < 0) _compose += c;                      // at the end, as it always was
    else { _compose = _compose.substring(0, at) + c + _compose.substring(at); _cur = at + 1; }
    keep();
    _spaceAt = c == ' ' ? at : -1;                    // a space a hold-and-turn may take back
    caretOn();
    _sel = -1;
    _box = true;
  }

  const char* typed(int& before) override { before = cursorAt(); return _sel >= 0 ? nullptr : _compose.c_str(); }
  bool backspace() override {
    if (_sel >= 0) { _sel = -1; return true; }
    if (!_compose.length()) return false;
    // Drop the whole UTF-8 character before the cursor (an emoji is 4 bytes).
    const int at = cursorAt();
    if (at == 0) return true;                        // nothing before it: the draft stays
    const int n = prevChar(at);
    _compose.remove(n, at - n);
    keep();
    if (_cur >= 0) _cur = n;
    _spaceAt = -1;
    caretOn();
    _box = true;
    return true;
  }

  void rotate(int d) override {
    if (!_n) return;
    // Up (negative) walks back through history, down returns to composing. From where the
    // page is: the message at its bottom edge, whole if it was cut off there.
    int s = _sel >= 0 ? _sel : held() ? _held - (_px > 0 && d > 0) : _n;
    _held = -1; _px = 0;                   // from here on it goes message by message
    s += d;
    if (s >= _n) _sel = -1;
    else _sel = max(0, s);
  }

  // The text cursor: hold space and turn the wheel (pager), or roll the trackball left
  // and right (T-Deck). Typing, backspace and emoji then go in where it is.
  bool moveCursor(int steps, bool firstOfHold) override {
    if (!_compose.length() || !steps) return false;
    if (firstOfHold && _spaceAt >= 0 && _spaceAt < (int)_compose.length() && _compose[_spaceAt] == ' ') {
      _compose.remove(_spaceAt, 1);                    // the space that started the hold
      keep();
      if (_cur > _spaceAt) _cur--;
    }
    _spaceAt = -1;
    int at = cursorAt();
    for (; steps < 0 && at > 0; steps++) at = prevChar(at);
    for (; steps > 0 && at < (int)_compose.length(); steps--) at = nextChar(at);
    _cur = at >= (int)_compose.length() ? -1 : at;
    _sel = -1;
    caretOn();
    _box = true;
    return true;
  }
#if BOARD_HAS_TRACKBALL
  bool roll(int dx, int dy) override {
    if (dy || !dx || _sel >= 0 || !_compose.length()) return false;
    return moveCursor(dx, false);
  }
#endif

  void toNewest() { _sel = -1; _held = -1; _px = 0; dirty = true; }
  void press() override {
    if (_sel >= 0 && _sel < _n) { openMessageActions(this, _ids[_sel]); return; }
    openEmojiPicker(this);
  }

  // The wheel held while writing: what was copied goes in where the cursor is.
  bool holds() override { return _sel < 0 && clip::has(); }
  void hold() override {
    const String s = clip::line();
    if (!s.length()) return;
    if ((int)(_compose.length() + s.length()) > maxLen()) { nav.toast("what you copied is too long to add here"); return; }
    insertAtCursor(s);
  }
  int maxLen() const {
    // MeshCore text payload is 160 bytes; channel posts also carry "<name>: ".
    if (_key.type == CONV_CHANNEL && g_node) return max(40, 150 - (int)strlen(g_node->name()));
    return 150;
  }

  void send() {
    if (!_compose.length() || !sendText(_compose)) return;
    _compose = ""; _cur = -1;
    keep();
  }
  // Something ready made goes out as it is: what is half typed stays.
  bool sendText(const String& say) {
    if (!g_node) return false;
    char text[168];
    strlcpy(text, say.c_str(), sizeof(text));
    if (_key.type == CONV_CHANNEL) {
      const int idx = g_node->findChannelBySecret(_key.id);
      if (idx < 0) { nav.toast("channel no longer exists"); return false; }
      const uint32_t id = history.add(_key, HF_OUT, ST_SENDING, g_node->name(), text, app::now());
      g_node->sendChannel(idx, text, id);
    } else {
      ContactInfo* c = contact();
      if (!c) { nav.toast("contact no longer exists"); return false; }
      uint8_t pub[32];
      memcpy(pub, c->id.pub_key, 32);
      const uint32_t id = history.add(_key, HF_OUT | (c->type == ADV_TYPE_ROOM ? HF_ROOM : 0), ST_SENDING,
                                      g_node->name(), text, app::now());
      g_node->sendDM(pub, text, id);
    }
    toNewest();
    flow::wave();
    fx::burst(L::W - 40, L::H - 14);                  // off it goes, in the theme's style
    refresh();
    return true;
  }

  void resend(uint32_t id) {
    HistMsg* m = history.find(id);
    if (!m || !g_node) return;
    if (_key.type == CONV_CHANNEL ? g_node->findChannelBySecret(_key.id) < 0 : !contact()) {   // or it says "sending" for ever
      nav.toast(_key.type == CONV_CHANNEL ? "channel no longer exists" : "contact no longer exists");
      return;
    }
    char text[168];
    strlcpy(text, m->text, sizeof(text));
    // Sent again as the SAME message, not a new one: the copies heard of every send
    // count together on it ("heard x3") and the chat doesn't show it twice. Its details
    // count the tries.
    const uint8_t tries = m->attempts ? m->attempts : 1;
    history.setStatus(id, ST_SENDING, tries < 250 ? tries + 1 : 250);
    if (_key.type == CONV_CHANNEL) {
      const int idx = g_node->findChannelBySecret(_key.id);
      if (idx >= 0) g_node->sendChannel(idx, text, id);
    } else if (ContactInfo* c = contact()) {
      uint8_t pub[32];
      memcpy(pub, c->id.pub_key, 32);
      g_node->sendDM(pub, text, id);
    }
    toNewest();
    refresh();
  }

  // Typing, the cursor's blink and the wheel ask for nothing here: what they changed is seen
  // by slideRows, and a whole picture (80 ms of the loop) for each of them made writing and
  // going back through a long chat heavy.
  int slideRows(int (&y)[4]) override {
    _shift = Shift();
    if (_revealId && _revealTo <= 0 && revealStep() < 0) _revealId = 0;      // clear by now, and out of sight
    const bool clears = _revealId && _revealTo > 0;
    int foot;
    if (_sel != _drawnSel || pageAt(foot) != _drawnAt || foot != _drawnFoot) {
      if (clears) { dirty = true; return 0; }
      return moved(y);
    }
    int n = 0;
    // A message decrypting: its bubble alone, each time it has come a little further.
    if (clears && revealStep() != _revealWas) { y[0] = _revealY; y[1] = _revealTo; n = 1; }
    if (!_box) return n;
    _box = false;
    y[n * 2] = composeTop(); y[n * 2 + 1] = L::H;
    return n + 1;
  }
  Shift shifted() override { return _shift; }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }

  void draw(Canvas& g) override {
    const int bottom = composeTop();
    if (_lo <= 0) { _drawnSel = _sel; _box = false; _revealTo = 0; }
    if (_lo < L::BODY_Y) {
      headText(_title, _sub);
      drawHeader(g, _title, _sub);
    }
    if (_lo < bottom && _hi > L::BODY_Y) drawMessages(g, bottom);
    if (_hi > bottom) drawCompose(g, bottom);
  }

private:
  static constexpr int TOP = L::BODY_Y + 2;            // the messages, down to composeTop()

  // The chat's name, and what is said beside it.
  void headText(char (&title)[40], char (&sub)[40]) {
    _headAt = millis();
    uint8_t kind = 1;
    convName(_key, title, sizeof(title), &kind);
    sub[0] = 0;
    if (_key.type == CONV_CHANNEL) {
      // As the app's chat title does: the region its messages go out in, if any
      // (regions.h). Only repeaters that carry it pass them on.
      const char* region = regions::effective(_key.id);
      if (*region) snprintf(sub, sizeof(sub), L::W < 400 ? "Region: %s" : "Region: %s  %u msgs", region, _n);
      else snprintf(sub, sizeof(sub), "%u messages", _n);
    } else if (ContactInfo* c = contact()) {
      if (c->type == ADV_TYPE_ROOM) {
        const uint8_t ls = g_node->loginState(c->id.pub_key);
        snprintf(sub, sizeof(sub), "room  %s", ls == 2 ? "logged in" : ls == 1 ? "logging in" : ls == 3 ? "login failed" : "");
      } else if (c->out_path_len == OUT_PATH_UNKNOWN) snprintf(sub, sizeof(sub), "flood  %s", timeAgo(c->lastmod));
      else if ((c->out_path_len & 63) == 0) snprintf(sub, sizeof(sub), "direct  %s", timeAgo(c->lastmod));
      else snprintf(sub, sizeof(sub), "%u hop%s  %s", c->out_path_len & 63, (c->out_path_len & 63) == 1 ? "" : "s", timeAgo(c->lastmod));
    }
  }

  // The lowest message shown, and where it ends: at the box, unless it is taller than the view.
  int pageAt(int& foot) {
    const int bottom = composeTop(), anchor = _sel >= 0 ? _sel : held() ? _held : _n - 1;
    foot = bottom - 2;
    if (_sel < 0 && held()) { foot += _px; return anchor; }
    // With bigger chat text one message can be taller than the view: show it from its
    // first line rather than cut off at the top.
    if (anchor >= 0 && anchor < _n && chatSize()) {
      const int all = heightOf(anchor), ah = all - 4 - over(anchor);
      if (ah > bottom - TOP - 4) foot = TOP + 2 + ah;
    }
    return anchor;
  }
  // The first message that was unread when the thread opened: there is a line above it.
  bool newFrom(int i) const { return _newAfter != NO_DIVIDER && _ids[i] > _newAfter && (i == 0 || _ids[i - 1] <= _newAfter); }

  // The wheel went to another message: that one is now the lowest, so the messages are where
  // they were but for some rows up or down. Those are moved, and drawn are only the ones that
  // came into view, the two whose outline changed, and the box with its "3 newer".
  int moved(int (&y)[4]) {
    const int bottom = composeTop();
    int nowY;
    const int was = _drawnAt, now = pageAt(nowY), wasY = _drawnFoot;
    const bool box = _box || was != now || (_drawnSel < 0) != (_sel < 0);
    _drawnSel = _sel; _drawnAt = now; _drawnFoot = nowY; _box = false;
    int apart = 0, wasH = 0, nowH = 0;                  // from the foot of the one to the foot of the other
    for (int i = max(was, now); i >= min(was, now); i--) {
      const int all = heightOf(i), h = all ? all - 4 - over(i) : 0;
      if (i == was) wasH = h;
      if (i == now) nowH = h;
      if (i == min(was, now)) break;
      apart += all;
      if (apart > bottom - TOP) { apart = 10000; break; }
    }
    const int wasGoes = now <= was ? nowY + apart : nowY - apart;      // the foot of the one that was lowest
    const int dy = wasGoes - wasY, foot = box ? L::H : bottom;
    if (abs(dy) >= bottom - TOP) { y[0] = TOP; y[1] = foot; return 1; }
    int low = min(bottom + min(dy, 0), nowY - nowH - 1);
    if (now > was) low = min(low, wasGoes - wasH - 1);
    low = max(low, TOP);
    _shift.y0 = TOP; _shift.y1 = bottom; _shift.dy = dy;
    if (dy <= 0 || TOP + dy >= low) { y[0] = dy > 0 ? TOP : low; y[1] = foot; return 1; }
    y[0] = TOP; y[1] = TOP + dy;
    y[2] = low; y[3] = foot;
    return 2;
  }

  void drawMessages(Canvas& g, int bottom) {
    const Theme& t = nav.theme();
    const int top = TOP;
    {
    ClipIn clip(g, 0, top, L::W, bottom - top);
    if (!_n) {
      g.setTextColor(t.dim, t.bg);
      g.drawString(_key.type == CONV_CHANNEL ? "no messages yet - say something" : "no messages yet", 14, top + 10);
    }
    // Bottom-up: the anchor is the selected message, the foot of the page it opened at, or the newest.
    int y;
    const int anchor = pageAt(y);
    if (_lo <= 0) { _drawnAt = anchor; _drawnFoot = y; }
    _posN = 0;
    if (_revealId) _revealWas = revealStep();
    // If a selection is scrolled up, keep a little of the next message visible.
    for (int i = anchor; i >= 0 && y > top; i--) {
      HistMsg* m = history.find(_ids[i]);
      if (!m) continue;
      heightOf(i);                                     // and with it what stands over it
      y -= ui_settings.compactChat ? drawCompact(g, *m, y, i == _sel) : drawBubble(g, *m, y, i == _sel);
      y -= 4;
      if (_mark[i] & NEW) y -= drawNewDivider(g, y);
      if (_mark[i] & DAY) { y -= DAY_H; if (y < _hi && y + DAY_H > _lo) drawDay(g, m->ts, y); }
    }
    }
  }

  static constexpr uint32_t NO_DIVIDER = 0xFFFFFFFF;
  uint32_t _newAfter = NO_DIVIDER;
  // What the last picture has (slideRows), and the rows of the screen being drawn.
  int _drawnSel = -1, _drawnAt = -1, _drawnFoot = 0, _lo = 0, _hi = L::H;
  bool _box = false;                                   // the box you type in has changed
  Shift _shift;
  char _title[40] = "", _sub[40] = "";
  uint32_t _headAt = 0;

  void keep() { keepDraft(_key, _compose); }
  // Opened with more unread than the page holds: it starts at the first of them, under the
  // "NEW" line, and "3 newer" leads on. With room for all it is on the newest, as ever.
  // `_held`: the message at the foot of that page, `_px` how much of it is still under the edge.
  int _held = -1, _px = 0;
  bool held() const { return _held >= 0 && _held < _n; }
  void openAtNew() {
    int f = _newAfter == NO_DIVIDER ? _n : 0;
    while (f < _n && _ids[f] <= _newAfter) f++;
    const int viewH = composeTop() - 2 - TOP;
    int at = f, h = 0;
    while (at < _n && h < viewH) h += heightOf(at++);
    if (h < viewH) return;
    _held = at - 1; _px = h - viewH;
    if (_held == _n - 1 && !_px) _held = -1;
  }

  // What stands over a message: the "NEW" line, and over that the day, where one begins.
  enum : uint8_t { NEW = 1, DAY = 2 };
  static constexpr int NEW_H = 16, DAY_H = 19;
  uint8_t _mark[MAX_IDS] = {0};            // set with heightOf
  int over(int i) const { return (_mark[i] & NEW ? NEW_H : 0) + (_mark[i] & DAY ? DAY_H : 0); }
  int32_t _today = -1;

  void drawDay(Canvas& g, uint32_t ts, int y) {
    const Theme& t = nav.theme();
    const int32_t ago = _today - dayOf(ts);
    const char* say = ago == 0 ? "today" : ago == 1 ? "yesterday" : dateText(ts);
    g.setFont(&fonts::Font2);
    const int w = g.textWidth(say), x = (L::W - w) / 2;
    g.setTextColor(t.dim, t.bg);
    g.drawString(say, x, y + 1);
    g.drawFastHLine(x - 34, y + 9, 26, t.line);
    g.drawFastHLine(x + w + 8, y + 9, 26, t.line);
  }

  int drawNewDivider(Canvas& g, int bottomY) {
    const Theme& t = nav.theme();
    const int h = NEW_H, y = bottomY - h / 2 - 2;
    g.setFont(&fonts::Font0);
    const char* label = "NEW";
    const int lw = g.textWidth(label) + 10, cx = L::W / 2;
    g.drawFastHLine(8, y, cx - lw / 2 - 12, t.red);
    g.drawFastHLine(8, y + 1, cx - lw / 2 - 12, t.red);
    g.drawFastHLine(cx + lw / 2 + 4, y, L::W - 8 - (cx + lw / 2 + 4), t.red);
    g.drawFastHLine(cx + lw / 2 + 4, y + 1, L::W - 8 - (cx + lw / 2 + 4), t.red);
    g.fillRoundRect(cx - lw / 2 - 4, y - 5, lw + 4, 12, 5, t.red);
    g.setTextColor(t.white, t.red);
    g.drawString(label, cx - lw / 2 + 3, y - 3);
    g.setFont(&fonts::Font2);
    return h;
  }

  // A message's height with the gap under it (and the day and the "NEW" line over it, if it
  // has them), without drawing it: what the page and the wheel go by. Worked out once: the words
  // of each are wrapped for it.
  int heightOf(int i) {
    if (i < 0 || i >= _n) return 0;
    if (_h[i]) return _h[i];
    HistMsg* m = history.find(_ids[i]);
    if (!m) return 0;
    Canvas& g = nav.ruler();
    g.setFont(&fonts::Font2);
    int h = (ui_settings.compactChat ? drawCompact(g, *m, 0, false, true) : drawBubble(g, *m, 0, false, true)) + 4;
    HistMsg* before = i ? history.find(_ids[i - 1]) : nullptr;
    const int32_t day = dayOf(m->ts);
    _mark[i] = (newFrom(i) ? NEW : 0) | (day >= 0 && (!before || dayOf(before->ts) != day) ? DAY : 0);
    return _h[i] = h + over(i);
  }

  // Returns the height used; draws with its bottom edge at `bottomY`. measureOnly:
  // the height alone.
  int drawBubble(Canvas& g, const HistMsg& m, int bottomY, bool selected, bool measureOnly = false) {
    const Theme& t = nav.theme();
    const bool out = m.flags & HF_OUT;
    const bool showName = !out && (_key.type == CONV_CHANNEL || (m.flags & HF_ROOM));
    char text[200], words[160];
    sanitize(shownText(m, words, sizeof(words)), text, sizeof(text));
    uint16_t st[12]; uint8_t ln[12];
    const int maxW = chatBubbleMax();
    g.setFont(chatFont());
    const int lh = chatLineH(g);
    const int nl = wrapText(g, text, maxW - 16, st, ln, 12);
    int textW = 0;
    for (int i = 0; i < nl; i++) textW = max(textW, richWidth(g, text + st[i], ln[i]));
    g.setFont(&fonts::Font2);                          // names and times stay this size
    char meta[48];
    metaText(m, meta, sizeof(meta));
    char name[28] = "";
    if (showName) sanitize(m.sender, name, sizeof(name));
    const int metaW = g.textWidth(meta);
    const int nameW = showName ? richWidth(g, name) : 0;
    char play[12];
    const bool game = table::button(m, play, sizeof(play));
    const int w = min(maxW, max(max(max(textW, metaW), nameW), game ? 84 : 0) + 16);
    const int h = 8 + (showName ? 17 : 0) + nl * lh + 16 + (game ? 28 : 0);
    if (measureOnly) return h;
    const int x = out ? L::W - 8 - w : 8;
    const int y = bottomY - h;
    if (y + h + 1 <= _lo || y - 1 >= _hi) { notePos(m.id, x + w - 12, y + h - 9); return h; }     // not in these rows
    const bool mention = m.flags & HF_MENTION;
    const uint16_t bg = out ? t.bubbleOut : (mention ? t.mentionBg : t.bubbleIn);
    g.fillRoundRect(x, y, w, h, 8, bg);
    if (selected) g.drawRoundRect(x - 1, y - 1, w + 2, h + 2, 9, t.green);
    else if (mention) g.drawRoundRect(x, y, w, h, 8, t.amber);
    int ty = y + 4;
    if (showName) {
      g.setTextColor(nameInk(m.sender, t.white), bg);
      drawRich(g, name, x + 8, ty);
      ty += 17;
    }
    g.setTextColor(t.white, bg);
    if (m.id == _revealId) { _revealY = max(y - 1, TOP); _revealTo = min(y + h + 1, composeTop()); }
    const int shown = shownSoFar(m.id, text);         // a new arrival decrypts in front of you
    g.setFont(chatFont());
    richEmojiDrop(chatEmojiDrop(g));
    int k = 0;
    for (int i = 0; i < nl; i++) {
      if (shown < 0) drawRich(g, text + st[i], x + 8, ty, ln[i]);
      else drawDecrypting(g, text + st[i], ln[i], x + 8, ty, shown, k);
      ty += lh;
    }
    richEmojiDrop(0);
    g.setFont(&fonts::Font2);
    if (game) { drawPill(g, x + 8, ty + 1, 84, 24, play[0] == 'P' ? t.green : t.panel, play[0] == 'P' ? t.bg : t.txt, play); ty += 28; }
    g.setTextColor(m.status == ST_FAILED ? t.red : t.dim, bg);
    g.drawString(meta, x + w - 8 - metaW, ty);
    notePos(m.id, x + w - 12, ty + 7);                // where its effects go: the status line
    return h;
  }

  int drawCompact(Canvas& g, const HistMsg& m, int bottomY, bool selected, bool measureOnly = false) {
    const Theme& t = nav.theme();
    const bool out = m.flags & HF_OUT;
    char text[220];
    char body[200], words[160];
    sanitize(shownText(m, words, sizeof(words)), body, sizeof(body));
    char who[28];
    sanitize(out ? "me" : (m.sender[0] ? m.sender : "?"), who, sizeof(who));
    snprintf(text, sizeof(text), "%s> %s", who, body);
    uint16_t st[12]; uint8_t ln[12];
    g.setFont(chatFont());
    const int lh = chatLineH(g);
    char meta[48];                                     // beside the first line: as wide as it is, not a guess
    metaText(m, meta, sizeof(meta));
    g.setFont(&fonts::Font2);
    const int metaW = g.textWidth(meta);
    g.setFont(chatFont());
    const int nl = wrapText(g, text, L::W - max(90, metaW + 22), st, ln, 12);
    char play[12];
    const bool game = table::button(m, play, sizeof(play));
    const int h = nl * lh + 2 + (game ? 27 : 0);
    if (measureOnly) { g.setFont(&fonts::Font2); return h; }
    const int y = bottomY - h;
    if (y + h <= _lo || y >= _hi) { g.setFont(&fonts::Font2); notePos(m.id, L::W - 16, y + 8); return h; }
    if (selected) g.fillRect(0, y, L::W, h, t.focus);
    richEmojiDrop(chatEmojiDrop(g));
    for (int i = 0; i < nl; i++) {
      g.setTextColor(i == 0 ? (out ? t.green : nameInk(m.sender, t.txt)) : t.txt, selected ? t.focus : t.bg);
      drawRich(g, text + st[i], 8, y + 1 + i * lh, ln[i]);
    }
    richEmojiDrop(0);
    g.setFont(&fonts::Font2);
    if (game) drawPill(g, 8, y + 1 + nl * lh, 84, 24, play[0] == 'P' ? t.green : t.panel, play[0] == 'P' ? t.bg : t.txt, play);
    g.setTextColor(m.status == ST_FAILED ? t.red : t.dim, selected ? t.focus : t.bg);
    g.drawString(meta, L::W - 8 - metaW, y + 1);
    notePos(m.id, L::W - 16, y + 8);
    return h;
  }

  // ---- animation: what changed since the last look, and where it's on screen ----
  static constexpr uint32_t REVEAL_MS = 650, REVEAL_STEP = 33;
  int _revealWas = 0, _revealY = 0, _revealTo = 0;     // as in the last picture: how far, and its bubble's rows (0: not in it)
  struct Seen { uint32_t id; uint8_t status, repeats; };
  struct Pos  { uint32_t id; int16_t x, y; };
  Seen _seen[16] = {};
  uint8_t _seenN = 0;
  Pos _pos[24] = {};
  uint8_t _posN = 0;
  uint32_t _maxId = 0, _revealId = 0, _revealAt = 0;
  bool _seeded = false;

  void notePos(uint32_t id, int x, int y) {
    if (_posN < 24) _pos[_posN++] = {id, (int16_t)x, (int16_t)y};
  }
  const Pos* posOf(uint32_t id) const {
    for (uint8_t i = 0; i < _posN; i++) if (_pos[i].id == id) return &_pos[i];
    return nullptr;
  }

  // A repeat heard: a ping off the bubble. Delivered: a tick. Failed: a shake.
  // A message that just arrived: it decrypts on screen. The first look at a
  // thread only records what's there, so opening it doesn't set everything off.
  void noticeChanges() {
    const uint32_t now = millis();
    uint32_t newest = _maxId;
    for (int i = max(0, _n - 16); i < _n; i++) {
      HistMsg* m = history.find(_ids[i]);
      if (!m) continue;
      newest = max(newest, _ids[i]);
      if (!(m->flags & HF_OUT)) {
        if (_seeded && _ids[i] > _maxId) { _revealId = _ids[i]; _revealAt = now; flow::ripple(L::W / 4, L::H - 70); }
        continue;
      }
      Seen* s = nullptr;
      for (uint8_t k = 0; k < _seenN; k++) if (_seen[k].id == _ids[i]) s = &_seen[k];
      if (!s) {
        if (_seenN < 16) s = &_seen[_seenN++];
        else { memmove(_seen, _seen + 1, sizeof(Seen) * 15); s = &_seen[15]; }
        *s = {_ids[i], m->status, m->repeats};
        continue;
      }
      if (_seeded) {
        const Pos* p = posOf(_ids[i]);
        if (p && m->repeats > s->repeats)
          for (int r = 0; r < min(3, m->repeats - s->repeats); r++) fx::ping(p->x - r * 14, p->y);
        if (m->status != s->status) {
          if (m->status == ST_DELIVERED && p) fx::check(p->x - 4, p->y - 2);
          if (m->status == ST_FAILED) fx::fail();
        }
      }
      s->status = m->status;
      s->repeats = m->repeats;
    }
    _maxId = newest;
    _seeded = true;
  }

  // While a new message is decrypting, each character not yet revealed shows as
  // a random glyph from the theme's set; the reveal sweeps left to right. How many of
  // its characters can be read by now; -1: all of it, it isn't new.
  int shownSoFar(uint32_t id, const char* text) {
    if (id != _revealId) return -1;
    const int at = _revealWas;                        // all of a picture is of one moment
    if (at < 0) { _revealId = 0; return -1; }
    int len = 0;
    for (const char* p = text; *p; p++) {
      if ((*p == 0x01 || *p == 0x02) && p[1]) p++;    // an emoji: two bytes, shown whole all along
      else if ((uint8_t)*p >= 0x20) len++;
    }
    return len * at * (int)REVEAL_STEP / (int)REVEAL_MS;
  }
  // How far it has come, in steps of a picture's time; -1: all of it.
  int revealStep() const {
    const uint32_t age = millis() - _revealAt;
    return age >= REVEAL_MS ? -1 : (int)(age / REVEAL_STEP);
  }

  // One line of it. Every glyph stands in the place of the letter it hides and is no wider,
  // so the line never sticks out of its bubble and the words don't shift as they come clear.
  void drawDecrypting(Canvas& g, const char* s, int n, int x, int y, int shown, int& k) {
    static const char* SETS[] = {"0123456789abcdef", "#%&@$=", "*+x~^o", ".:*+~'"};
    static const char* NARROW = ":'.";                // for an i or an l
    const char* set = SETS[nav.theme().style & 3];
    const int setN = strlen(set);
    uint32_t seed = (uint32_t)(_revealWas * (int)REVEAL_STEP / 50) * 2654435761u + _revealId + k * 7919u;
    int from = 0;
    for (int i = 0, step; i < n; i += step, from = richWidth(g, s, i)) {
      step = (s[i] == 0x01 || s[i] == 0x02) && i + 1 < n ? 2 : 1;
      if (step == 2) { drawRich(g, s + i, x + from, y, 2); continue; }
      if ((uint8_t)s[i] < 0x20) continue;
      char c[2] = {s[i], 0};
      if (k++ >= shown && s[i] != ' ') {
        const int cell = richWidth(g, s, i + 1) - from;
        seed = seed * 1103515245u + 12345u;
        const int r = (seed >> 16) & 0x7FFF;
        c[0] = 0;
        for (int t = 0; t < setN && !c[0]; t++) { const char o[2] = {set[(r + t) % setN], 0}; if ((int)g.textWidth(o) <= cell) c[0] = o[0]; }
        for (int t = 0; t < 3 && !c[0]; t++) { const char o[2] = {NARROW[(r + t) % 3], 0}; if ((int)g.textWidth(o) <= cell) c[0] = o[0]; }
        if (c[0]) g.drawString(c, x + from + (cell - (int)g.textWidth(c)) / 2, y);
        continue;
      }
      g.drawString(c, x + from, y);
    }
  }

  void metaText(const HistMsg& m, char* out, size_t cap) {
    size_t w = snprintf(out, cap, "%s", m.ts && app::timeValid() ? clockText(m.ts) : "");
    if (m.flags & HF_OUT) {
      const char* st = m.status == ST_SENDING ? "  sending" : m.status == ST_SENT ? "  sent"
                     : m.status == ST_DELIVERED ? "  delivered" : m.status == ST_FAILED ? "  FAILED" : "";
      if (_key.type == CONV_CHANNEL && m.status == ST_SENT) st = m.repeats ? "  heard" : "  sent";
      w += snprintf(out + w, cap - w, "%s", st);
      if (m.repeats) w += snprintf(out + w, cap - w, " x%u", m.repeats);
      if (m.attempts > 1 && w < cap) w += snprintf(out + w, cap - w, " try%u", m.attempts);
    } else {
      if (ui_settings.showHops && w < cap) {
        if (m.hops == 0xFF || m.hops == 0) w += snprintf(out + w, cap - w, "  direct");
        else {
          // With how many bytes of each repeater's hash it travelled (1-3), where known.
          const Route* rt = ui_settings.hideHashBytes ? nullptr : history.route(m);
          if (rt) w += snprintf(out + w, cap - w, "  %uh %uB", m.hops, rt->sz);
          else w += snprintf(out + w, cap - w, "  %uh", m.hops);
        }
      }
      if (ui_settings.showSnr && w < cap) w += snprintf(out + w, cap - w, "  %.1fdB", m.snr4 / 4.0);
      // Copies of it that arrived (the sender's retries): shown once, counted here.
      if (m.repeats && w < cap) snprintf(out + w, cap - w, "  x%u", m.repeats + 1);
    }
  }

  void drawCompose(Canvas& g, int y) {
    const Theme& t = nav.theme();
    const int x = 6, h = composeH();
    int w = L::W - 12;
    y += 2;
    // Scrolled back: how many are under what is shown, beside the typing bar, which makes
    // room. It lay over the last message's words when it was in the page.
    const int under = _n - 1 - (_sel >= 0 ? _sel : held() ? _held : _n - 1);
    const bool behind = under > 0;
    if (behind) {
      char more[24];
      snprintf(more, sizeof(more), "%d newer", under);
      g.setFont(&fonts::Font2);
      const int bw = g.textWidth(more) + 34, bx = L::W - 6 - bw, cy = y + h / 2;
      w = bx - 6 - x;
      g.fillRoundRect(bx, y, bw, h, 12, t.greenDim);
      g.setTextColor(t.white, t.greenDim);
      g.drawString(more, bx + 11, y + (h - 16) / 2);
      g.fillTriangle(bx + bw - 17, cy - 2, bx + bw - 9, cy - 2, bx + bw - 13, cy + 3, t.white);   // down there
    }
    g.fillRoundRect(x, y, w, h, 12, t.panel);
    g.drawRoundRect(x, y, w, h, 12, _sel < 0 ? t.greenDim : t.line);
    // What you type is in the chat text size; the hint and the count stay small.
    const int smallY = y + (h - 16) / 2;
    g.setFont(chatFont());
    const int fh = g.fontHeight(), ty = y + (h - fh) / 2, caretH = max(14, fh - 2);
    if (!_compose.length()) {
      g.setTextColor(t.dim, t.panel);
      char ph[48];
      char nm[28];
      convName(_key, nm, sizeof(nm));
      snprintf(ph, sizeof(ph), "message %s", nm);
      if (behind && _sel >= 0) {                        // the way back to the newest, in one press
        g.setFont(&fonts::Font2);
        g.drawString("press: actions", x + 12, smallY);
      } else drawUtf8(g, ph, x + 12, ty, w - 180);
      g.setFont(&fonts::Font2);
      const char* hint = _sel < 0 && held() ? "turn: read on" : behind ? "backspace: newest" : _sel >= 0 ? "press: actions" : "press: emoji + replies";
      g.drawString(hint, x + w - 12 - g.textWidth(hint), smallY);
      if (_sel < 0 && _caret) g.fillRect(x + 10, ty + 1, 2, caretH, t.green);
      return;
    }
    char safe[200];
    sanitize(_compose.c_str(), safe, sizeof(safe));
    // The cursor's place in the shown text, and a window on a long draft that keeps it
    // in view (the end, as before, while it is at the end). Never starts inside an
    // emoji marker.
    const int avail = w - 70;
    const int sp = sanitizedLen(cursorAt());
    int start = 0;
    if (_cur < 0) {
      while (safe[start] && richWidth(g, safe + start) > avail) start += stepMarked(safe, start);
    } else {
      start = min(_winStart, sp);
      while (start > 0 && richWidth(g, safe + start, sp - start) < avail / 3) start = prevMarked(safe, start);
      while (start < sp && richWidth(g, safe + start, sp - start) > avail - 4) start += stepMarked(safe, start);
    }
    _winStart = start;
    _textX = x + 12;
    g.setTextColor(t.white, t.panel);
    {
      ClipIn clip(g, x + 10, y, avail + 4, h);
      richEmojiDrop(chatEmojiDrop(g));
      drawRich(g, safe + start, x + 12, ty);
      richEmojiDrop(0);
    }
    const int cx = x + 12 + richWidth(g, safe + start, sp - start);
    if (_sel < 0 && _caret) g.fillRect(_cur < 0 ? cx + 1 : cx - 1, ty + 1, 2, caretH, t.green);
    g.setFont(&fonts::Font2);
    char cnt[12];
    snprintf(cnt, sizeof(cnt), "%d", maxLen() - (int)_compose.length());
    g.setTextColor((int)_compose.length() > maxLen() - 15 ? t.amber : t.dim, t.panel);
    g.drawString(cnt, x + w - 12 - g.textWidth(cnt), smallY);
  }

  // The cursor as a byte offset in _compose (-1: at the end, where typing follows it).
  int cursorAt() const { return _cur < 0 || _cur > (int)_compose.length() ? (int)_compose.length() : _cur; }
  int prevChar(int at) const { int n = at - 1; while (n > 0 && ((uint8_t)_compose[n] & 0xC0) == 0x80) n--; return max(0, n); }
  int nextChar(int at) const { int n = at + 1; while (n < (int)_compose.length() && ((uint8_t)_compose[n] & 0xC0) == 0x80) n++; return n; }
  // How long the shown (sanitized) text of the first `bytes` of the draft is.
  int sanitizedLen(int bytes) const {
    char pre[200], out[200];
    const int n = max(0, min(bytes, (int)sizeof(pre) - 1));
    memcpy(pre, _compose.c_str(), n); pre[n] = 0;
    sanitize(pre, out, sizeof(out));
    return strlen(out);
  }
  static int stepMarked(const char* s, int at) { return (s[at] == 0x01 || s[at] == 0x02) && s[at + 1] ? 2 : 1; }
  static int prevMarked(const char* s, int at) {
    if (at >= 2 && (s[at - 2] == 0x01 || s[at - 2] == 0x02)) return at - 2;
    return at - 1;
  }
  void caretOn() { _caret = true; _blinkAt = millis(); }
  // A tap in the draft (T-Deck): the cursor goes to the nearest gap between characters.
  void placeCursorAt(int px) {
    Canvas& g = nav.canvas();
    g.setFont(chatFont());
    char safe[200];
    sanitize(_compose.c_str(), safe, sizeof(safe));
    const int len = _compose.length();
    int best = len, bestD = 1 << 30;
    for (int b = 0; ; b = nextChar(b)) {
      const int sp = sanitizedLen(b);
      if (sp >= _winStart) {
        const int d = abs(_textX + richWidth(g, safe + _winStart, sp - _winStart) - px);
        if (d < bestD) { bestD = d; best = b; }
      }
      if (b >= len) break;
    }
    g.setFont(&fonts::Font2);
    _cur = best >= len ? -1 : best;
    _spaceAt = -1; _sel = -1;
    caretOn();
    dirty = true;
  }
  int _cur = -1, _spaceAt = -1, _winStart = 0, _textX = 18;

  ConvKey _key;
  uint32_t _ids[MAX_IDS];
  uint16_t _h[MAX_IDS] = {0};              // as heightOf worked them out; 0: not yet
  int _n = 0, _sel = -1;
  uint32_t _gen = 0, _blinkAt = 0;
  bool _caret = true;
  String _compose;
};


// ---- emoji picker ----------------------------------------------------------------------------
// The keyboard has no emoji, so the wheel press in a thread opens this grid.
// Most-used first, then every other glyph we can draw; recent picks float up.
static const uint32_t POPULAR[] = {
  0x1F44D, 0x2764, 0x1F602, 0x1F60A, 0x1F64F, 0x1F525, 0x1F440, 0x2705, 0x1F62D, 0x1F605,
  0x1F389, 0x1F44B, 0x1F4AF, 0x1F923, 0x1F601, 0x1F642, 0x1F60E, 0x1F914, 0x1F622, 0x1F621,
  0x1F44C, 0x1F64C, 0x1F4AA, 0x270C, 0x1F4CD, 0x1F697, 0x26A1, 0x1F4E1, 0x1F60D, 0x1F618,
  0x1F643, 0x1F644, 0x1F631, 0x1F634, 0x1F92F, 0x1F44E, 0x274C, 0x2753, 0x26A0, 0x1F680,
};
static uint32_t s_recent[11] = {0};

static void utf8Append(String& s, uint32_t cp) {
  char b[5] = {0};
  if (cp < 0x80) b[0] = cp;
  else if (cp < 0x800) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 0x3F); }
  else if (cp < 0x10000) { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 0x3F); b[2] = 0x80 | (cp & 0x3F); }
  else { b[0] = 0xF0 | (cp >> 18); b[1] = 0x80 | ((cp >> 12) & 0x3F); b[2] = 0x80 | ((cp >> 6) & 0x3F); b[3] = 0x80 | (cp & 0x3F); }
  s += b;
}

static void chatSigns(ThreadView* tv) { openSigns([tv](char c) { tv->insertAtCursor(String(c)); }); }

class EmojiPickerView : public View {
public:
  EmojiPickerView(ThreadView* tv) : _tv(tv) {
    auto add = [&](uint32_t cp) {
      const int i = emojiFind(cp);
      if (i < 0) return;
      for (int k : _order) if (k == i) return;
      _order.push_back(i);
    };
    for (uint32_t cp : s_recent) if (cp) add(cp);
    for (uint32_t cp : POPULAR) add(cp);
    for (uint16_t i = 0; i < emojiCount(); i++) add(emojiCodepoint(i));
  }
  bool wantsAllKeys() override { return true; }
  void rotate(int d) override { const int n = _order.size(); _f = ((_f + d) % n + n) % n; go(); }
  // The square slides to its place; only the rows of the grid it touches are drawn. (Another
  // page is there at once: all of it changes, and that is a whole picture.)
  int slideRows(int (&y)[4]) override {
    if (!_slide) return 0;
    const int wx = _dx, wy = _dy;
    place();
    if (wx == _dx && wy == _dy) return 0;
    y[0] = min(wy, _dy); y[1] = min(max(wy, _dy) + CELL, (int)L::H);
    return 1;
  }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }
  void key(char c) override {
    if (c == '\n') { press(); return; }
    if (c == 'q') { nav.pop(); openQuickReplies(_tv); return; }
    if (c == 'e') { ThreadView* tv = _tv; nav.pop(); chatSigns(tv); return; }
    // w/s jump a row, a/d a column: faster than spinning through 272
    const int n = _order.size();
    if (c == 'w') _f = max(0, _f - COLS);
    else if (c == 's') _f = min(n - 1, _f + COLS);
    else if (c == 'a') _f = max(0, _f - 1);
    else if (c == 'd') _f = min(n - 1, _f + 1);
    go();
  }
  void press() override {
    const uint32_t cp = emojiCodepoint(_order[_f]);
    // Remember it: recent picks lead the grid next time.
    int at = 10;
    for (int i = 0; i < 11; i++) if (s_recent[i] == cp) { at = i; break; }
    for (int i = at; i > 0; i--) s_recent[i] = s_recent[i - 1];
    s_recent[0] = cp;
    String c;
    utf8Append(c, cp);
    ThreadView* tv = _tv;
    nav.pop();
    tv->insertAtCursor(c);
  }
  void draw(Canvas& g) override;
private:
  static constexpr int COLS = 11, CELL = 42, ROWS = 4;
  ThreadView* _tv;
  std::vector<int> _order;
  int _f = 0, _top = 0;
  // Where the highlight is, and was in the last picture; the rows of the screen being drawn.
  motion::Glide _hx, _hy;
  int _dx = 0, _dy = 0, _drawnTop = -1, _lo = 0, _hi = L::H;
  bool _slide = false;
  int cellX() const { return (L::W - COLS * CELL) / 2 + _f % COLS * CELL; }
  int cellY() const { return L::BODY_Y + 4 + (_f / COLS - _top) * CELL; }
  void follow() {
    const int row = _f / COLS;
    if (row < _top) _top = row;
    if (row >= _top + ROWS) _top = row - ROWS + 1;
  }
  void go() { follow(); if (_top != _drawnTop) dirty = true; else _slide = true; }
  void place() {
    if (_top != _drawnTop) { _hx.set(cellX()); _hy.set(cellY()); }
    _dx = (int)lroundf(_hx.to(cellX())); _dy = (int)lroundf(_hy.to(cellY()));
    _slide = _hx.moving() || _hy.moving();
    _drawnTop = _top;
  }
};

static void openQuickReplies(ThreadView* tv) {
  auto* m = new MenuView("Quick reply");
  for (uint8_t i = 0; i < UiSettings::QUICK_MAX; i++) {
    if (!ui_settings.quick[i][0]) continue;
    String q = ui_settings.quick[i];
    m->action(q, [tv, q] { nav.pop(); tv->sendText(q); });
  }
  m->action("signs, like # < > ^", [tv] { nav.pop(); chatSigns(tv); });
  m->action("share my position", [tv] {
    double la, lo;
    if (!app::myPosition(la, lo)) { nav.toast("no position yet"); return; }
    char b[48];
    snprintf(b, sizeof(b), "I'm at %.5f,%.5f", la, lo);
    nav.pop(); tv->sendText(b);
  });
  nav.push(m);
}

// A repeater in a path, from its path hash: the first sz bytes of its key, as many
// as the mesh uses. Only repeaters and rooms are looked at (nothing else repeats).
// Two bytes pick out one repeater; one byte can fit several in a big contact list,
// so say so rather than guess.
static String repeaterName(const uint8_t* h, uint8_t sz) {
  char hex[8] = "", b[56];
  for (uint8_t i = 0; i < sz && i < 3; i++) snprintf(hex + i * 2, 3, "%02x", h[i]);
  if (!g_node) return String(hex);
  char first[32] = "";
  int n = 0;
  ContactsIterator it = g_node->startContactsIterator();
  ContactInfo c;
  while (it.hasNext(g_node, c)) {
    if ((c.type != ADV_TYPE_REPEATER && c.type != ADV_TYPE_ROOM) || memcmp(c.id.pub_key, h, sz)) continue;
    if (!n++) strlcpy(first, c.name, sizeof(first));
  }
  if (!n) snprintf(b, sizeof(b), "%s  (unknown)", hex);
  else if (n == 1) snprintf(b, sizeof(b), "%s  %s", hex, first);
  else snprintf(b, sizeof(b), "%s  %s or %d others", hex, first, n - 1);
  return String(b);
}

// The app's Set Region Scope, from the channel's chat as there.
static void regionRow(MenuView* m, const ConvKey& ck) {
  ChannelDetails chd;
  const int chIdx = ck.type == CONV_CHANNEL && g_node ? g_node->findChannelBySecret(ck.id) : -1;
  if (chIdx < 0 || !g_node->getChannel(chIdx, chd)) return;
  uint8_t secret[16];
  memcpy(secret, chd.channel.secret, 16);
  m->value("region scope", [secret]() -> String {
    const char* own = regions::forChannel(secret);
    if (*own) return String(own);
    return *regions::defaultName() ? String("default ") + regions::defaultName() : String("none");
  }, [secret] { openChannelRegionScope(secret); });
}

static void openMessageActions(ThreadView* tv, uint32_t id) {
  HistMsg* msg = history.find(id);
  if (!msg) return;
  const bool out = msg->flags & HF_OUT;
  const String sender = msg->sender;
  auto* m = new MenuView("Message");
  char play[12];
  if (table::button(*msg, play, sizeof(play))) m->submenu(play[0] == 'P' ? "play" : "open the game", [id] { nav.pop(); if (const HistMsg* x = history.find(id)) table::openFrom(*x); });
  else if (ContactInfo* p = tv->key().type == CONV_CONTACT && g_node ? g_node->contactByPrefix(tv->key().id, 6) : nullptr)
    if (match::has(p->id.pub_key, msg->text)) {
      uint8_t pub[32];
      memcpy(pub, p->id.pub_key, 32);
      const String t = msg->text;
      m->submenu("open the game", [pub, t] { nav.pop(); match::openFrom(pub, t.c_str()); });
    }
  if (!out && sender.length()) {
    m->action("reply with @mention", [tv, sender] {
      nav.pop();
      tv->putBefore("@[" + sender + "] ");
    });
    if (tv->key().type == CONV_CHANNEL && g_node) {
      m->action("message " + sender + " privately", [sender] {
        // Find the sender among contacts by name.
        ContactsIterator it = g_node->startContactsIterator();
        ContactInfo c;
        while (it.hasNext(g_node, c)) {
          if (c.type && !strcmp(c.name, sender.c_str())) { nav.pop(); app::openThreadForContact(c.id.pub_key); return; }
        }
        nav.toast("not in your contacts yet");
      });
    }
  }
  const String text = msg->text;
  m->action("quote into reply", [tv, text] {
    int n = min(60, (int)text.length());
    while (n > 0 && n < (int)text.length() && ((uint8_t)text[n] & 0xC0) == 0x80) n--;      // not half an emoji
    nav.pop(); tv->putBefore("\"" + text.substring(0, n) + "\" ");
  });
  // Starting one from here too: inside a chat the wheel held down pastes, its own menu is in the list.
  {
    const ConvKey k = tv->key();
    ContactInfo* p = k.type == CONV_CONTACT && g_node ? g_node->contactByPrefix(k.id, 6) : nullptr;
    if (k.type == CONV_CHANNEL) m->submenu("play a game", [k] { nav.pop(); table::openWith(k); });
    else if (p && p->type == ADV_TYPE_CHAT) {
      uint8_t pub[32];
      memcpy(pub, p->id.pub_key, 32);
      m->submenu("play a game", [pub] { nav.pop(); match::openWith(pub); });
    }
  }
  m->action("copy text", [text] { nav.pop(); clip::copy(text, "message"); });
  // Someone's public key in it (or a contact link from the app): add them from here.
  clip::FoundKey fk;
  if (g_node && clip::findKey(text.c_str(), fk) && !g_node->isSelf(fk.pub)) {
    if (ContactInfo* c = g_node->contact(fk.pub)) {
      m->submenu(String("contact: ") + c->name, [fk] { app::openContactDetail(fk.pub); });
    } else {
      // Without a name in it: most likely the sender's own, unless they are a contact already.
      String name = fk.name;
      if (!name.length() && !out) {
        name = sender;
        ContactsIterator it = g_node->startContactsIterator();
        ContactInfo ci;
        while (name.length() && it.hasNext(g_node, ci)) if (ci.type && !strcmp(ci.name, sender.c_str())) name = "";
      }
      m->submenu("add this key as a contact", [fk, name] { nav.pop(); addContactFlow(fk.pub, name, fk.type); });
    }
    m->action("copy the public key", [fk] { char h[65]; mesh::Utils::toHex(h, fk.pub, 32); nav.pop(); clip::copy(h, "public key"); });
  }
  if (out && (msg->status == ST_FAILED || tv->key().type == CONV_CHANNEL))
    m->action("send again", [tv, id] { nav.pop(); tv->resend(id); });
  const ConvKey ck = tv->key();
  m->value("notifications for this chat", [ck]() -> String { return notifyModeName(notifyMode(ck)); },
           [ck] { setNotifyMode(ck, (notifyMode(ck) + 1) % NM_COUNT); });
  // Messages that have left this device's history but were kept on the SD card (issue #7).
  if (archive::has(ck))
    m->action("older messages on the sd card", [ck] {
      nav.push(new TextPageView("Older messages", [ck](std::vector<String>& out) {
        archive::read(ck, out, 300, (L::W - 24) / 7);
      }, 3600000UL));                              // read once: the card is not re-read every pass
    });
  regionRow(m, ck);
  m->header("details");
  m->info("time", [id]() -> String { HistMsg* x = history.find(id); return String(x && x->ts ? clockText(x->ts, true) : "unknown"); });
  if (!out) {
    m->info("route", [id]() -> String { HistMsg* x = history.find(id); if (!x) return String("");
      return x->hops == 0xFF || !x->hops ? String("direct") : String(x->hops) + (x->hops == 1 ? " hop" : " hops"); });
    // One row per repeater that carried it, named from contacts where we know them:
    // by full hash where it was kept, else by the one byte older messages have.
    const Route* rt = history.route(id);
    HistMsg* msg2 = history.find(id);
    const uint8_t hops = rt ? rt->n : msg2 ? msg2->path_len : 0;
    for (uint8_t h = 0; h < hops; h++) {
      char label[12];
      snprintf(label, sizeof(label), "  hop %u", (unsigned)(h + 1));
      const String name = rt ? repeaterName(rt->h + h * rt->sz, rt->sz) : repeaterName(msg2->path + h, 1);
      m->info(label, [name]() -> String { return name; });
    }
    // The region it came in on, not this channel's own sending scope (issue #6).
    if (*history.region(id))
      m->info("came in on", [id]() -> String {
        const char* g = history.region(id);
        if (!strcmp(g, History::REGION_PLAIN)) return String("no region (plain flood)");
        if (!strcmp(g, History::REGION_UNKNOWN)) return String("a region not on this device");
        return String("region ") + g;
      });
    m->info("signal", [id]() -> String { HistMsg* x = history.find(id); return String(x ? x->snr4 / 4.0 : 0, 1) + " dB SNR"; });
  } else {
    m->info("status", [id]() -> String { HistMsg* x = history.find(id); if (!x) return String("");
      static const char* S[] = {"received", "sending", "sent", "delivered", "failed"};
      return String(S[x->status % 5]); });
    m->info("repeats heard", [id]() -> String { HistMsg* x = history.find(id); return String(x ? x->repeats : 0); });
    // Every repeater seen carrying it, in the copies that came back.
    if (const Route* rt = history.route(id))
      for (uint8_t h = 0; h < rt->n; h++) {
        const String name = repeaterName(rt->h + h * rt->sz, rt->sz);
        m->info(h ? "" : "  repeated by", [name]() -> String { return name; });
      }
    m->info("attempts", [id]() -> String { HistMsg* x = history.find(id); return String(x ? max<int>(1, x->attempts) : 0); });
    m->info("round trip", [id]() -> String { HistMsg* x = history.find(id);
      return x && x->rtt10 ? String(x->rtt10 * 10) + " ms" : String("-"); });
  }
  nav.push(m);
}

static void openEmojiPicker(ThreadView* t) { nav.push(new EmojiPickerView(t)); }

void EmojiPickerView::draw(Canvas& g) {
  const Theme& t = nav.theme();
  if (_lo < L::BODY_Y) drawHeader(g, "Emoji", "press insert  q quick replies  e signs  wasd move");
  if (_lo <= 0) { follow(); place(); }
  g.fillRoundRect(_dx + 1, _dy + 1, CELL - 2, CELL - 2, 6, t.focus);
  g.drawRoundRect(_dx + 1, _dy + 1, CELL - 2, CELL - 2, 6, t.green);
  const int x0 = (L::W - COLS * CELL) / 2;
  for (int r = _top; r < _top + ROWS; r++) {
    const int ry = L::BODY_Y + 4 + (r - _top) * CELL;
    if (ry >= _hi || ry + CELL <= _lo) continue;
    for (int c = 0; c < COLS; c++) {
      const int i = r * COLS + c;
      if (i >= (int)_order.size()) break;
      drawEmojiGlyph(g, _order[i], x0 + c * CELL + 5, ry + 5, 2);
    }
  }
  drawScrollbar(g, ((int)_order.size() + COLS - 1) / COLS, _top, ROWS, L::BODY_Y, L::H - L::BODY_Y);
}

// ---- chat list ----------------------------------------------------------------------------------
// What can be done with a chat from the list.
static void openChatMenu(const ConvKey& k) {
  char nm[40];
  convName(k, nm, sizeof(nm));
  auto* m = new MenuView(nm);
  m->toggle("muted", [k] { return notifyMode(k) == NM_MUTED; },
            [k] { setNotifyMode(k, notifyMode(k) == NM_MUTED ? NM_DEFAULT : NM_MUTED); });
  m->value("notifications", [k]() -> String { return notifyModeName(notifyMode(k)); },
           [k] { setNotifyMode(k, (notifyMode(k) + 1) % NM_COUNT); });
  m->toggle("keep at the top", [k] { return pinned(k); }, [k] { setPinned(k, !pinned(k)); });
  if (history.unread(k)) m->action("mark as read", [k] { nav.pop(); history.markRead(k); nav.toast("marked as read"); });
  if (history.totalUnread() > history.unread(k)) m->action("mark all as read", [] { nav.pop(); history.markAllRead(); nav.toast("all marked as read"); });
  ContactInfo* c = k.type == CONV_CONTACT && g_node ? g_node->contactByPrefix(k.id, 6) : nullptr;
  if (c) {
    uint8_t pub[32];
    memcpy(pub, c->id.pub_key, 32);
    m->toggle("favourite", [pub] { ContactInfo* x = g_node->contact(pub); return x && (x->flags & 1); },
              [pub] { g_node->toggleFavourite(pub); });
    if (c->type == ADV_TYPE_CHAT) m->submenu("play a game", [pub] { nav.pop(); match::openWith(pub); });
    m->submenu("contact details", [pub] { app::openContactDetail(pub); });
    m->action("copy public key", [pub] { char h[65]; mesh::Utils::toHex(h, pub, 32); nav.pop(); clip::copy(h, "public key"); });
  }
  regionRow(m, k);
  ChannelDetails ch;
  const int idx = k.type == CONV_CHANNEL && g_node ? g_node->findChannelBySecret(k.id) : -1;
  if (idx >= 0 && g_node->getChannel(idx, ch)) {
    uint8_t s[16];
    memcpy(s, ch.channel.secret, 16);
    m->submenu("play a game", [k] { nav.pop(); table::openWith(k); });
    m->action("copy channel key", [s] { char h[33]; mesh::Utils::toHex(h, s, 16); nav.pop(); clip::copy(h, "channel key"); });
  }
  if (history.last(k)) m->action("clear messages", [k] {
    nav.pop();
    confirm("Clear this chat?", "removes its messages from this device", [k] { history.clearConv(k); nav.toast("cleared"); });
  });
  if (idx >= 0) m->action("leave channel", [k] {
    nav.pop();
    confirm("Leave channel?", "you can re-join it with the same name or key", [k] {
      const int i = g_node ? g_node->findChannelBySecret(k.id) : -1;
      if (i >= 0) { setPinned(k, false); keepDraft(k, ""); g_node->removeChannel(i); nav.toast("left"); }
    });
  });
  nav.push(m);
}

struct ChatEntry {
  ConvKey key;
  char name[32];
  uint8_t kind;
  uint32_t lastTs, lastId;
  uint16_t unread;
  bool mention, pinned;
  char preview[72];
};

class ChatListView : public View {
public:
  ChatListView() { rebuild(); }
  bool wantsAllKeys() override { return true; }
  void resume() override { rebuild(); dirty = true; }
  void tick() override {
    if (app::dark()) return;                 // nobody looks: once, when it is lit again
    // A contact heard changes nothing here but a new name, and names are looked for among all
    // of them, a chat at a time: on a busy mesh that was every three seconds.
    if (history.gen != _hgen || (g_node && g_node->contactsGen() != _cgen && millis() - _built > 15000)) {
      rebuild(); dirty = true;
    }
  }
  void rotate(int d) override {
    const int n = _count + 1;
    _focus = ((_focus + d) % n + n) % n;
    follow();
    if (!_hl.go(_focus, _scroll)) dirty = true;
  }
  int slideRows(int (&y)[4]) override {
    int n = _hl.rows(y, _focus, _scroll);
    if (_popLo >= 0) { y[n * 2] = _popLo; y[n * 2 + 1] = _popHi; n++; _popLo = -1; }
    return n;
  }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }
  void key(char c) override {
    if (c == '\n') { press(); return; }
    if ((uint8_t)c < 0x20 || _filter.length() >= 16) return;
    _filter += c; _focus = 0; rebuild(); dirty = true;
  }
  const char* typed(int& before) override { before = _filter.length(); return _filter.c_str(); }
  bool backspace() override {
    if (!_filter.length()) return false;
    _filter.remove(_filter.length() - 1); _focus = 0; rebuild(); dirty = true;
    return true;
  }
  // Wheel held on a chat: its options.
  bool holds() override { return _focus < _count; }
  void hold() override { if (_focus < _count) openChatMenu(_e[_focus].key); }
  void press() override {
    if (_focus == _count) { newChatMenu(); return; }
    if (_focus < _count) {
      const ChatEntry& e = _e[_focus];
      nav.push(new ThreadView(e.key));
    }
  }

  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    char right[32];
    if (_filter.length()) snprintf(right, sizeof(right), "/%s", _filter.c_str());
    else snprintf(right, sizeof(right), "%d chats  hold: options", _count);
    g.setFont(&fonts::Font2);
    if (_lo < L::BODY_Y) drawHeader(g, "Messages", right);
    const int rowH = ROW, visible = SHOWN;
    const int n = _count + 1;
    follow();
    if (_lo <= 0) { _hl.whole(_focus, _scroll); _popLo = -1; }
    // The highlight lies under the rows: their words are written straight over it.
    g.fillRect(0, _hl.y(), L::W, rowH, t.focus);
    g.fillRect(0, _hl.y(), 3, rowH, t.green);
    for (int i = _scroll; i < n && i < _scroll + visible; i++) {
      const int y = L::BODY_Y + (i - _scroll) * rowH;
      const bool on = i == _focus;
      if (y >= _hi || y + rowH <= _lo) continue;
      if (i == _count) {
        g.setTextColor(on ? t.green : t.dim);
        g.drawString("+  new message / join channel", 16, y + 13);
        continue;
      }
      const ChatEntry& e = _e[i];
      drawAvatar(g, 26, y + rowH / 2, 16, e.name, e.kind);
      char nm[44];
      sanitize(e.name, nm, sizeof(nm) - 4);
      richFit(g, nm, L::W - 130);
      g.setTextColor(e.unread ? t.green : t.white);
      drawRich(g, nm, 52, y + 4);
      if (e.pinned) { g.fillCircle(8, y + 9, 3, t.amber); g.drawFastVLine(8, y + 12, 5, t.amber); }   // a pin
      if (e.lastTs && app::timeValid()) {
        const char* tt = timeAgo(e.lastTs);
        g.setTextColor(e.unread ? t.green : t.dim);
        g.drawString(tt, L::W - 12 - g.textWidth(tt), y + 4);
      }
      char pv[100];
      const char* draft = draftOf(e.key);
      const int in = *draft ? g.textWidth("draft: ") : 0;       // something half written there
      if (in) { g.setTextColor(t.amber); g.drawString("draft: ", 52, y + 23); }
      sanitize(in ? draft : e.preview, pv, sizeof(pv) - 4);
      richFit(g, pv, L::W - 110 - in);
      g.setTextColor(in ? t.txt : t.dim);
      drawRich(g, pv, 52 + in, y + 23);
      const uint8_t nm_ = notifyMode(e.key);
      if (e.unread) {
        char b[8];
        snprintf(b, sizeof(b), "%u", min<uint16_t>(e.unread, 99));
        const int bw = max(20, (int)g.textWidth(b) + 10);
        // One more: it pops. Drawn again until it is back, its row alone.
        motion::wanted();
        const int swell = (int)lroundf(2 * motion::pop(motion::idOf(&e.key.id, sizeof(e.key.id)), e.unread));
        if (motion::wanted()) { _popHi = max(_popLo < 0 ? 0 : _popHi, y + rowH); _popLo = _popLo < 0 ? y : min(_popLo, y); }
        // Muted chats still count unread, but quietly.
        drawPill(g, L::W - 12 - bw - swell, y + 23 - swell, bw + 2 * swell, 17 + 2 * swell, nm_ == NM_MUTED ? t.line : e.mention ? t.amber : t.green,
                 nm_ == NM_MUTED ? t.dim : t.bg, b);
      } else if (nm_ == NM_MUTED || nm_ == NM_SILENT) {
        g.setTextColor(t.dim);
        g.drawString(nm_ == NM_MUTED ? "muted" : "silent", L::W - 12 - g.textWidth(nm_ == NM_MUTED ? "muted" : "silent"), y + 23);
      } else if (e.mention) {
        g.setTextColor(t.amber);
        g.drawString("@", L::W - 24, y + 23);
      }
      g.drawFastHLine(52, y + rowH - 1, L::W - 60, t.line);
    }
    drawScrollbar(g, n, _scroll, visible, L::BODY_Y, L::H - L::BODY_Y);
  }

private:
  static constexpr int ROW = 44, SHOWN = 4;
  void follow() {
    if (_focus < _scroll) _scroll = _focus;
    if (_focus >= _scroll + SHOWN) _scroll = _focus - SHOWN + 1;
  }
  void add(const ConvKey& k, int chanIdx, const char* name, uint8_t kind) {
    if (_count >= MAX) return;
    if (_filter.length() && !strcasestr(name, _filter.c_str())) return;
    ChatEntry& e = _e[_count++];
    e.key = k;
    strlcpy(e.name, name, sizeof(e.name));
    e.kind = kind;
    const History::Chat* c = history.chat(k);
    HistMsg* m = c ? c->last : nullptr;
    e.lastTs = m ? m->ts : 0;
    e.lastId = m ? m->id : 0;
    e.unread = c ? c->unread : 0;
    e.mention = c && c->mention;
    if (m) {
      const bool out = m->flags & HF_OUT;
      char words[160];
      const char* said = shownText(*m, words, sizeof(words));
      if (out) snprintf(e.preview, sizeof(e.preview), "you: %s", said);
      else if (k.type == CONV_CHANNEL || (m->flags & HF_ROOM)) snprintf(e.preview, sizeof(e.preview), "%s: %s", m->sender, said);
      else strlcpy(e.preview, said, sizeof(e.preview));
    } else {
      strlcpy(e.preview, chanIdx >= 0 ? "no messages yet" : "", sizeof(e.preview));
    }
  }

  void rebuild() {
    // The highlight stays on its chat: a new message moves chats to the top, and a press
    // then opened whichever had slid under it. The top row stays the top row.
    ConvKey held;
    const bool holding = _focus > 0 && _focus < _count;
    if (holding) held = _e[_focus].key;
    _count = 0;
    _hgen = history.gen;
    _cgen = g_node ? g_node->contactsGen() : 0;
    _built = millis();
    if (!g_node) return;
    // Every channel is a chat, whether or not it has traffic yet.
    for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
      ChannelDetails ch;
      if (!g_node->getChannel(i, ch) || !ch.name[0]) continue;
      add(ConvKey::channel(ch.channel.secret), i, ch.name, 10);
    }
    uint16_t n;
    const History::Chat* had = history.chats(n);
    for (uint16_t i = 0; i < min<uint16_t>(n, 64); i++) {
      if (had[i].k.type != CONV_CONTACT) continue;
      char nm[32]; uint8_t kind;
      convName(had[i].k, nm, sizeof(nm), &kind);
      add(had[i].k, -1, nm, kind);
    }
    // Most recent activity first; channels with no traffic keep their slot order. The
    // ones kept at the top come before all of them, in the same order among themselves.
    for (int i = 0; i < _count; i++) _e[i].pinned = pinned(_e[i].key);
    for (int i = 1; i < _count; i++) {
      ChatEntry tmp = _e[i];
      int j = i - 1;
      while (j >= 0 && (_e[j].pinned != tmp.pinned ? tmp.pinned : _e[j].lastId < tmp.lastId)) { _e[j + 1] = _e[j]; j--; }
      _e[j + 1] = tmp;
    }
    if (holding) for (int i = 0; i < _count; i++) if (_e[i].key == held) { _focus = i; break; }
    if (_focus > _count) _focus = _count;
  }

  void newChatMenu();

  static constexpr int MAX = 104;
  ChatEntry _e[MAX];
  int _count = 0, _focus = 0, _scroll = 0;
  uint32_t _hgen = 0, _cgen = 0, _built = 0;
  int _lo = 0, _hi = L::H;                       // the rows of the screen being drawn
  int _popLo = -1, _popHi = 0;                   // the rows with a count on its way
  motion::RowMark _hl{L::BODY_Y, ROW, L::BODY_Y + ROW * SHOWN};
  String _filter;
};

// Hashtag channels derive their key from the name, exactly as the MeshCore app
// does: the first 16 bytes of SHA-256("#name").
static void hashtagSecret(const char* name, uint8_t* out16) {
  uint8_t h[32];
  mesh::Utils::sha256(h, 32, (const uint8_t*)name, strlen(name));
  memcpy(out16, h, 16);
}


void joinChannelFlow();
void ChatListView::newChatMenu() {
  auto* m = new MenuView("New");
  m->action("message a contact", [] { nav.pop(); app::openContacts(); });
  m->action("join a #hashtag channel", [] { nav.pop(); joinChannelFlow(); });
  m->action("add private channel (key)", [] { nav.pop(); addPrivateChannelFlow(); });
  m->action("add a contact by public key", [] { nav.pop(); addContactByKeyFlow(); });
  nav.push(m);
}

// A name, then the key: the box says whether it sees hex or base64, and stays open with
// what was typed until it is a key.
void addPrivateChannelFlow() {
  prompt("Private channel", "channel name", "", 30, [](const String& in) {
    String name = in;
    name.trim();
    if (!name.length()) return;
    auto* p = new PromptView("Channel key", "hex or base64, as the app shows it", "", 64, [name](const String& key) {
      uint8_t s[16];
      String say;
      if (!g_node || !clip::channelKey(key, s, say)) return;
      int idx = g_node->findChannelBySecret(s);
      if (idx >= 0) nav.toast("you have that channel already");
      else if (g_node->addChannelNamed(name.c_str(), s)) { nav.toast("channel added"); idx = g_node->findChannelBySecret(s); }
      else { nav.toast("no free channel slot (40)"); return; }
      app::openThreadForChannel(idx);
    });
    p->live = [](const String& v, String& say) { uint8_t s[16]; return clip::channelKey(v, s, say); };
    nav.push(p);
  });
}

void joinChannelFlow() {
  prompt("Join channel", "hashtag channel name, e.g. inw or #geg-bot", "#", 30, [](const String& in) {
    String name = in;
    name.trim();
    if (name.length() < 2) return;
    if (name[0] != '#') name = "#" + name;
    name.toLowerCase();
    uint8_t s[16];
    hashtagSecret(name.c_str(), s);
    if (!g_node) return;
    if (g_node->addChannelNamed(name.c_str(), s)) {
      nav.toast("joined");
      app::openThreadForChannel(g_node->findChannelBySecret(s));
    } else if (g_node->findChannelBySecret(s) >= 0) {
      app::openThreadForChannel(g_node->findChannelBySecret(s));
    } else nav.toast("no free channel slot (40)");
  });
}

void app::openChats() { nav.push(new ChatListView()); }

void app::openThreadForContact(const uint8_t* pub) {
  nav.push(new ThreadView(ConvKey::contact(pub)));
}

void app::openThreadForChannel(int idx) {
  if (!g_node || idx < 0) return;
  ChannelDetails ch;
  if (!g_node->getChannel(idx, ch) || !ch.name[0]) return;
  nav.push(new ThreadView(ConvKey::channel(ch.channel.secret)));
}
