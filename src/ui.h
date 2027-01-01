// View stack over a single PSRAM canvas. The home carousel is the root; every
// screen it opens is pushed on top and Backspace pops it. A view only redraws
// when marked dirty, since the panel shares its bus with the radio and SD.

#pragma once
#ifndef BOARD_HAS_TOUCH
#define BOARD_HAS_TOUCH 0
#endif
#ifndef BOARD_KEYS_ONLY
#define BOARD_KEYS_ONLY 0
#endif
#include <Arduino.h>
#include <functional>
#include <vector>
#include "display_config.h"
#include "theme.h"
#include "fx_motion.h"

using Canvas = lgfx::LGFX_Sprite;

namespace fx { bool active(); }       // fx.h: effects running keep the screen redrawing

// Layout constants shared by every screen.
namespace L {
  constexpr int W = 480, H = 222;
  constexpr int STATUS_H = 18;          // status bar
  constexpr int HEAD_Y = 18, HEAD_H = 24;
  constexpr int BODY_Y = 42;            // first content pixel under a header
  constexpr int ROW_H = 20;
}

// A clip inside the one already set, which is back afterwards: when only some rows of a screen
// are drawn (View::drawRows) they are drawn under one, and clearing it would let the rest out.
struct ClipIn {
  ClipIn(Canvas& c, int nx, int ny, int nw, int nh) : g(c) {
    g.getClipRect(&x, &y, &w, &h);
    const int l = max<int>(x, nx), t = max<int>(y, ny);
    g.setClipRect(l, t, max(0, min<int>(x + w, nx + nw) - l), max(0, min<int>(y + h, ny + nh) - t));
  }
  ~ClipIn() { g.setClipRect(x, y, w, h); }
  Canvas& g;
  int32_t x, y, w, h;
};

class View {
public:
  virtual ~View() {}
  // Draw everything below the status bar. The canvas is cleared to bg first.
  virtual void draw(Canvas& g) = 0;
  virtual void rotate(int d) {}
  virtual void press() {}
  // Backspace. Return true if handled (e.g. deleted a character); false pops.
  virtual bool backspace() { return false; }
  // The text being typed here and how much of it is before the cursor, for a held
  // backspace (hold_erase.h). nullptr: none.
  virtual const char* typed(int& before) { return nullptr; }
  virtual void key(char c) {}
  // Move the text cursor `steps` characters (negative: left). firstOfHold: the start of
  // a hold-space-and-turn, whose space press typed a space to take back. False when
  // this screen has no text cursor to move (the wheel then does its usual).
  virtual bool moveCursor(int steps, bool firstOfHold) { return false; }
  virtual void tick() {}                 // every loop, set dirty when needed
  virtual void resume() { dirty = true; } // revealed again after a child popped
  // The wheel held down does something here (its own menu): a press then acts on release.
  virtual bool holds() { return false; }
  virtual void hold() {}
  // Views that draw straight to the panel (the carousel) override this.
  virtual bool customRender() { return false; }
  virtual void render(bool full) {}
  virtual bool isHome() { return false; }
  virtual bool isLock() { return false; }
  // The theme's colours drift behind it (flow.h). Not where the plain background is part of
  // the picture: a map, a game, a QR code, the lock scenes.
  virtual bool flows() { return !isLock() && !customRender(); }
  // True: since its last picture only these rows have changed.
  virtual bool movingRows(int& y0, int& y1) { return false; }
  virtual void drawMoving(Canvas& g) { draw(g); }        // just those, over its last picture
  // Something small on its way (the highlight of a list, a switch's knob): the rows changed
  // since the last picture, as up to two ranges of y. Only they are drawn and sent, a quarter
  // of a whole picture's time. Asked on every pass while nothing is dirty; 0: all at rest.
  virtual int slideRows(int (&y)[4]) { return 0; }
  virtual void drawRows(Canvas& g, int y0, int y1) { draw(g); }    // clipped to them already
  // ...and rows of the last picture that are only somewhere else now (a chat scrolled): they
  // go from y0..y1 by dy within it, and what slideRows gave is drawn over that. Asked after it.
  struct Shift { int y0 = 0, y1 = 0, dy = 0; };
  virtual Shift shifted() { return Shift(); }
  // ...or places that are narrow as well (a game: one boulder in its shaft), none over another.
  // draw() is asked for each, clipped to it. Only for a view without the flowing colours.
  struct Part { int16_t x0, y0, x1, y1; };
  static constexpr int PARTS = 12;
  virtual int parts(Part (&p)[PARTS]) { return 0; }
  // ...or a picture that is another one all over each time (a walk through the woods). It is
  // made and sent below the header in bands, in the fast memory: each is on its way to the
  // panel while the next is made, so it takes only the longer of the two, and the canvas in the
  // slow memory is left out of it. STREAMS: this is how it goes now; FRESH: and there is a new
  // one; HEAD: the header has changed. draw() must give the same picture.
  enum : uint8_t { STREAMS = 1, FRESH = 2, HEAD = 4 };
  static constexpr int STREAM_Y = L::BODY_Y;
  virtual uint8_t streams() { return 0; }
  virtual bool isGame() { return false; }        // big saves wait until it is closed (store_writer.h)
  virtual void beforeBands() {}                          // what all its rows have in common
  virtual void band(Canvas& g, int y, int rows) {}       // row 0 of g is row y of the screen
  virtual bool wantsAllKeys() { return false; }  // don't treat letters as shortcuts
  // The T-Deck's ball and the M9's menu key: nothing here calls them but the screens that are
  // the same on all three (matches.cpp, tableview.cpp).
  virtual bool roll(int dx, int dy) { return false; }
  virtual bool menuKey() { return false; }
  bool dirty = true;
};

class Nav {
public:
  void begin(LGFX* d, Theme* t);
  void push(View* v);
  void pop();                      // deletes the view
  void popTo(View* v);             // pop until v is on top
  void popToHome();
  View* top() { return _depth ? _stack[_depth - 1] : nullptr; }
  int depth() const { return _depth; }
  void replaceTop(View* v);

  void toast(const char* msg, uint16_t ms = 2500);
  // Puts a notice on screen right away, before a slow blocking job starts.
  // Shown at once (no slide-in): the caller is about to block.
  // A page change still to be drawn would be drawn instead of the notice: drop it.
  void busy(const char* msg) { toast(msg, 60000); _toastAt = 0; _trans = 0; draw(); }
  void banner(const char* title, const char* text, uint16_t ms = 4500);
  void invalidate() { if (top()) top()->dirty = true; _statusDirty = true; }
  void statusChanged() { _statusDirty = true; }

  void rotate(int d)  { if (top()) top()->rotate(d); }
  void press()        { if (top()) top()->press(); }
  void key(char c)    { if (top()) top()->key(c); }
  void backspace();
  void tick();
  void draw();
  // Draw the top view into the canvas without sending it to the panel, for a
  // transition to reveal (or collapse) the real picture.
  void compose(bool overlays = true);

  Canvas& canvas() { _whole = false; forget(); return _canvas; }    // whoever asks may draw on it, and send it: no longer the last picture
  Canvas& asShown();                             // the same, once, with the colours behind it (flow.h) as the panel has them
  Canvas& ruler() { return _canvas; }            // to measure text with, and nothing else
  int slideCanvas(int (&y)[4]);                  // the top view's slideRows(), drawn into the canvas
  uint32_t drewAt = 0;                           // the last new picture (the colours drifting by themselves are none): saves wait for a still page
  uint32_t slideN = 0, slideUs = 0;              // pictures of only the moving rows, and the time they took
  uint32_t flowRounds = 0;                       // times the colours have gone on by themselves
  LGFX* display() { return _d; }
  Theme& theme() { return *_t; }
  // Overlays (toast, banner) painted on top of whatever the view drew.
  void drawOverlays(lgfx::LovyanGFX& g);
  bool overlayActive() const { return _toastUntil || _bannerUntil || fx::active(); }

private:
  LGFX* _d = nullptr;
  Theme* _t = nullptr;
  Canvas _canvas;
  View* _stack[12] = {nullptr};
  int _depth = 0;
  char _toast[64] = "";
  uint32_t _toastUntil = 0, _toastAt = 0;
  float _toastFrom = 0, _bannerFrom = 0;         // how far in it was when it was (re)started
  char _bannerTitle[48] = "", _bannerText[128] = "";
  uint32_t _bannerUntil = 0, _bannerAt = 0;
  bool _statusDirty = true;
  uint32_t _lastStatus = 0;
  // A push or pop since the last frame: the old picture is saved (fx::scratch) and
  // the next draw() animates to the new one. Holds an fx::Trans.
  uint8_t _trans = 0;
  void beginTransition(uint8_t kind);
  void sendCanvas(int dx = 0);
  void flowTick();
  bool slideTick(bool bar);
  void drawBar();
  bool _barPops = false;                         // its count of new messages is on its way
  int drawSlide(int n, int (&y)[4], bool lies);    // lies: a notice was just taken off the canvas
  void sendRows(int y0, int y1);
  void sendRect(int x0, int y0, int x1, int y1);
  // What the panel shows below the bar: for every row, in pieces of 32 pixels, a sum of the
  // canvas as it was when they were sent. A piece with the same sum again is not sent again: a
  // page that moved along leaves the empty half beside a message as it is.
  static constexpr int PIECE = 32, PIECES = L::W / PIECE;
  uint32_t* _sum = nullptr;                      // PSRAM
  uint16_t _known[L::H] = {0};                   // a bit for each piece whose sum is right
  void forget() { memset(_known, 0, sizeof(_known)); }      // the panel is drawn on some other way
  void learn(int x0, int y0, int x1, int y1);    // the canvas is what the panel shows there, and about to change
  uint32_t changed(int y, int from, int to);
  void sendPart(const View::Part& p);
  bool stream();
  Canvas _bandCv[2];                             // the two bands to draw in, for stream()
  bool _whole = false;                           // the canvas holds the last picture sent (and what was under a notice is kept)
  // The banner (0) and the toast (1): the rows each can reach, and those rows as they are
  // without it. So one that comes, moves or goes is only its own rows sent again.
  static constexpr int OVL_Y0[2] = {0, L::H - 56}, OVL_Y1[2] = {74, L::H};
  void layOverlays();
  void liftOverlays();
  uint16_t* _under = nullptr;                    // PSRAM
  bool _kept[2] = {false, false};
  uint8_t _ovlMoved = 0;                         // bits: that one is not where the last picture has it
  void sendBand(int y, int rows, int dx);
  uint16_t* _band = nullptr;                     // two of them: one is on its way out while the next is made
  uint8_t _bandI = 0;
  bool _laid = false;                            // a shake was in the last picture, or a notice with nothing kept under it
  bool _sentFlows = false, _oldFlows = false;    // the last picture sent, and the one a change starts from, had them
  uint32_t _flowAt = 0;                          // when this round of them began
public:
  void cancelTransition() { _trans = 0; }   // e.g. the screen is about to go dark anyway
};

extern Nav nav;

// ---- drawing helpers ----------------------------------------------------------
void drawHeader(Canvas& g, const char* title, const char* right = nullptr);
void drawScrollbar(Canvas& g, int total, int first, int visible, int y0, int h);
void drawPill(Canvas& g, int x, int y, int w, int h, uint16_t bg, uint16_t fg, const char* text);
void drawToggle(Canvas& g, int x, int y, bool on, float at = -1);   // at: 0..1, the knob on its way
uint16_t mixColor(uint16_t a, uint16_t b, float f);
// Make message text safe for the bitmap font: UTF-8 punctuation to ASCII,
// emoji and anything unmappable to a single marker.
void sanitize(const char* in, char* out, size_t cap);
// Word-wrap `text` into lines no wider than `w` pixels in the current font.
// Returns the number of lines; each line is a (start, len) pair into `text`.
// Rich text: sanitized strings may hold 2-byte emoji markers; these draw and
// measure them as 16 px colour glyphs. drawUtf8/widthUtf8 sanitize first.
int  richWidth(lgfx::LovyanGFX& g, const char* s, int n = -1);
int  drawRich(lgfx::LovyanGFX& g, const char* s, int x, int y, int n = -1);
void richEmojiDrop(int px);   // emoji drawn this much lower (bigger chat text); 0 = as before
void richFit(lgfx::LovyanGFX& g, char* s, int maxW);
int  drawUtf8(lgfx::LovyanGFX& g, const char* utf8, int x, int y, int maxW = 0);
int  widthUtf8(lgfx::LovyanGFX& g, const char* utf8);
void drawEmojiGlyph(lgfx::LovyanGFX& g, int idx, int x, int y, int scale = 1);
uint16_t emojiCount();
uint32_t emojiCodepoint(uint16_t i);
int emojiFind(uint32_t cp);
int wrapText(Canvas& g, const char* text, int w, uint16_t* starts, uint8_t* lens, int maxLines);
const char* timeAgo(uint32_t epoch);
const char* clockText(uint32_t epoch, bool withDate = false);
const char* dateText(uint32_t epoch);   // "Mon, Sep 28"
uint16_t nameColor(const char* name);      // stable per-name avatar colour
uint16_t nameInk(const char* name, uint16_t ink);   // that colour for writing the name, beside writing in `ink`
void drawAvatar(Canvas& g, int cx, int cy, int r, const char* name, uint8_t kind);

// ---- generic menu --------------------------------------------------------------
enum class RowKind : uint8_t { Action, Value, Toggle, Submenu, Adjust, Info, Header };

struct MenuRow {
  RowKind kind;
  String label;
  std::function<String()> value;          // Value/Adjust/Info right column
  std::function<bool()> toggled;          // Toggle state
  std::function<void()> onPress;
  std::function<void(int)> onAdjust;      // Adjust: rotate while editing
};

class MenuView : public View {
public:
  explicit MenuView(const String& title) : _title(title) {}
  MenuView& header(const String& label);
  MenuView& action(const String& label, std::function<void()> fn);
  MenuView& submenu(const String& label, std::function<void()> fn, std::function<String()> value = nullptr);
  MenuView& value(const String& label, std::function<String()> v, std::function<void()> fn = nullptr);
  MenuView& toggle(const String& label, std::function<bool()> get, std::function<void()> flip);
  MenuView& adjust(const String& label, std::function<String()> v, std::function<void(int)> step);
  MenuView& info(const String& label, std::function<String()> v);
  void clear() { _rows.clear(); _focus = 0; _scroll = 0; _drawnScroll = -1; _knobRow = _rollRow = -1; }

  void draw(Canvas& g) override;
  int slideRows(int (&y)[4]) override;
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }
  void rotate(int d) override;
  void press() override;
  bool backspace() override;
  void key(char c) override;
  void tick() override;
  String title() const { return _title; }
  void setTitle(const String& t) { _title = t; dirty = true; }
  // Rebuild hook: called on resume so rows reflect state changed by children.
  std::function<void(MenuView&)> rebuild;
  void resume() override;
  bool popup = false;                     // the T-Deck's: a small window there, a screen here
  uint32_t refreshMs = 1000;              // live values refresh this often

protected:
  bool focusable(int i) const { return _rows[i].kind != RowKind::Header && _rows[i].kind != RowKind::Info; }
  void moveFocus(int d);
  String _title;
  std::vector<MenuRow> _rows;
  int _focus = 0, _scroll = 0;
  int _drawnFocus = -1;                   // the view follows the focus only when it moves
  bool _editing = false;
  uint32_t _lastRefresh = 0;
  // Motion (fx_motion.h): the highlight slides to its row, the switch last flipped eases
  // over, a value just stepped rolls.
  void place();                           // the page follows the focus, when that has moved
  motion::Glide _mark, _knob;
  bool _slide = false, _again = false;    // something of that is on its way; the focused row's value was stepped
  int _markY = 0, _lastOn = 0, _drawnScroll = -1;      // as in the last picture
  int _lo = 0, _hi = L::H;                // the rows of the screen being drawn
  int _knobRow = -1, _rollRow = -1, _rollDir = 1;
  uint32_t _rollAt = 0;
  char _rollNow[20] = "", _rollWas[20] = "";
};

// ---- signs --------------------------------------------------------------------------
// Every sign a password can hold, to pick from: the keyboards lack some (< > ^ and more).
void openSigns(std::function<void(char)> put);

// ---- text prompt ------------------------------------------------------------------
class PromptView : public View {
public:
  PromptView(const String& title, const String& hint, const String& initial, size_t maxLen,
             std::function<void(const String&)> done, bool secret = false)
    : _title(title), _hint(hint), _buf(initial), _maxLen(maxLen), _done(done), _secret(secret) {}
  void draw(Canvas& g) override;
  void key(char c) override;
  bool backspace() override;
  const char* typed(int& before) override { before = cursorAt(); return _buf.c_str(); }
  // A key, the cursor's blink: only the box and the line under it are drawn again.
  int slideRows(int (&y)[4]) override { if (!_box) return 0; _box = false; y[0] = BOX_Y; y[1] = BOX_Y + BOX_H + 26; return 1; }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; draw(g); _lo = 0; }
  void press() override { commit(); }
  bool holds() override;                   // the wheel held: what was copied goes in
  void hold() override { paste(); }
  bool moveCursor(int steps, bool firstOfHold) override;
  void rotate(int) override;
  void tick() override;
  bool wantsAllKeys() override { return true; }
  // Looks at what is typed after every key: what it says is shown under the box, and while
  // it answers false the box stays open instead of losing what was typed.
  std::function<bool(const String&, String&)> live;
  void paste();                            // what was copied (clip.h)
  void signs();
private:
  void commit();
  void check();
  static constexpr int BOX_Y = L::BODY_Y + 32, BOX_H = 36;
  bool _box = false;
  int _lo = 0;                             // the first row being drawn
  int cursorAt() const { return _cur < 0 || _cur > (int)_buf.length() ? (int)_buf.length() : _cur; }
  int _cur = -1, _winStart = 0;            // the cursor's place in _buf (-1: the end), and the first character shown
  int _spaceAt = -1;                       // the space last typed: a hold of it moves the cursor and takes it back
  bool _fine = true;
  String _say;
  String _title, _hint, _buf;
  size_t _maxLen;
  std::function<void(const String&)> _done;
  bool _secret, _caret = true;
  bool _show = false;              // a secret shown in the clear (the wheel toggles it)
  uint32_t _blink = 0, _typedAt = 0;
};

// ---- confirm ------------------------------------------------------------------------
class ConfirmView : public View {
public:
  ConfirmView(const String& q, const String& detail, std::function<void()> yes, std::function<void()> no = nullptr)
    : _q(q), _detail(detail), _yes(yes), _no(no) {}
  void draw(Canvas& g) override;
  void rotate(int d) override { _sel = !_sel; _slide = true; }
  int slideRows(int (&y)[4]) override { if (!_slide) return 0; _slide = false; y[0] = _by; y[1] = _by + 26; return 1; }
  void press() override;
  void key(char c) override { if (c == 'y') { _sel = true; press(); } else if (c == 'n') { _sel = false; press(); } }
private:
  String _q, _detail;
  std::function<void()> _yes, _no;  // _no: told when the answer was no (most askers don't need to know)
  bool _sel = false;               // cursor starts on "no"
  motion::Glide _selAt;            // 0: no, 1: yes, on its way between them
  bool _slide = false;
  int _x = 30, _w = 0, _by = 146;  // where draw() put the box and its buttons
};

// ---- a scrollable page of text lines (logs, info, telemetry) -----------------------
class TextPageView : public View {
public:
  TextPageView(const String& title, std::function<void(std::vector<String>&)> fill, uint32_t refreshMs = 1000)
    : _title(title), _fill(fill), _refresh(refreshMs) {}
  void draw(Canvas& g) override;
  void rotate(int d) override;
  void tick() override;
  std::function<void()> onPress;
  void press() override { if (onPress) onPress(); }
private:
  String _title;
  std::function<void(std::vector<String>&)> _fill;
  std::vector<String> _lines;
  uint32_t _refresh, _last = 0;
  int _scroll = 0;
  bool _stickBottom = false;
public:
  void stickToBottom() { _stickBottom = true; }
};

// Convenience
inline void confirm(const String& q, const String& detail, std::function<void()> yes, std::function<void()> no = nullptr) {
  nav.push(new ConfirmView(q, detail, yes, no));
}
inline void prompt(const String& title, const String& hint, const String& initial, size_t maxLen,
                   std::function<void(const String&)> done, bool secret = false) {
  nav.push(new PromptView(title, hint, initial, maxLen, done, secret));
}
