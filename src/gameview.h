// What every game is built on: start page, pause, best score, the places that changed, and the
// game kept while it is closed. games.cpp has the small ones, camerashy.cpp the one seen
// through his eyes.
#pragma once
#include <Preferences.h>
#include <esp_random.h>
#include "app.h"
#include "ui.h"
#include "backlight.h"
#include "mascot.h"
#include "settings.h"
#include "gamepatches.h"

void markUiDirty();                     // main.cpp

#if defined(BOARD_HAS_TOUCH) && BOARD_HAS_TOUCH
#define GAME_TOUCH true
#else
#define GAME_TOUCH false
#endif
#if (defined(BOARD_HAS_TOUCH) && BOARD_HAS_TOUCH) || (defined(BOARD_KEYS_ONLY) && BOARD_KEYS_ONLY)
#define GAME_WHEEL false
#else
#define GAME_WHEEL true                 // the pager: one wheel, no ball or arrows
#endif

#if defined(BOARD_KEYS_ONLY) && BOARD_KEYS_ONLY
#define GAME_KEYS true
#else
#define GAME_KEYS false
#endif

namespace {

uint32_t bestOf(const char* k) {
  Preferences p;
  if (!p.begin("inw-games", true)) return 0;      // none played yet
  const uint32_t v = p.getUInt(k, 0);
  p.end();
  return v;
}
void keepBest(const char* k, uint32_t v) {
  Preferences p;
  if (!p.begin("inw-games", false)) return;
  p.putUInt(k, v);
  p.end();
}
// A game left in the middle, under its key and ".g". A flash that already holds the same is not
// written again.
constexpr size_t SAVE_MAX = 1400;
constexpr uint8_t SAVE_VER = 1;
struct SaveHead { uint8_t ver, spare[3]; uint32_t score; };
String saveKey(const char* k) { return String(k) + ".g"; }
void dropSave(const char* k) {
  Preferences p;
  if (!p.begin("inw-games", false)) return;
  if (p.isKey(saveKey(k).c_str())) p.remove(saveKey(k).c_str());
  p.end();
}
int rnd(int n) { return (int)(esp_random() % (uint32_t)n); }

constexpr int TOP = L::BODY_Y, W = L::W, H = L::H;

class GameView : public View {
public:
  GameView(const char* title, const char* key, const char* how) : _title(title), _key(key), _how(how), _best(bestOf(key)) { gsnd::open(); gsnd::rest(true); }
  ~GameView() override { finish(); gsnd::close(); }                 // each game has keep() in its own, while it is still whole
  bool wantsAllKeys() override { return true; }
  bool flows() override { return false; }            // the game has the screen, and the time
  bool isGame() override { return true; }
  // A whole picture takes 80 ms: only the places where something changed are drawn and sent.
  // They are marked when it changes, and for as long as it is on its way.
  int parts(Part (&p)[PARTS]) override {
    const uint32_t now = millis();
    if (_going && (_n || now - _partAt >= 16)) { _going = false; moving(); }
    if (_score != _shown && _state == PLAY) { mark(W - 240, L::HEAD_Y, W, TOP); _shown = _score; }
    const int n = _n;
    for (int i = 0; i < n; i++) p[i] = _p[i];
    _n = 0;
    if (n) _partAt = now;
    return n;
  }
#if BOARD_HAS_TOUCH
  bool coasts() override { return false; }
#endif
  void tick() override {
    const uint32_t now = millis();
    gsnd::rest(_state != PLAY);
    const uint32_t dt = now - _last;
    if (dt < 33) return;                            // no faster than the screen is sent
    _last = now;
    if (_state != PLAY) return;
    if (dimmer.asleep() || dimmer.dimmed()) { _state = PAUSED; keep(); dirty = true; return; }
    step(min<uint32_t>(dt, 100));
  }
  void resume() override { if (_state == PLAY) { _state = PAUSED; keep(); } dirty = true; }
  void draw(Canvas& g) override {
    motion::wanted();
    if (sees(g, 0, 0, W, TOP)) {
      char s[32];
      snprintf(s, sizeof(s), "%lu   best %lu", (unsigned long)_score, (unsigned long)max(_best, _score));
      drawHeader(g, _title, s);
      if (GAME_TOUCH) speaker(g, soundX(g), L::HEAD_Y + 12);
    }
    paint(g);
    if (motion::wanted()) _going = true;
    if (_state == PLAY) return;
    const Theme& t = nav.theme();
    const int w = W - 60, h = BOX, x = 30, y = BOX_Y;
    g.fillRoundRect(x, y, w, h, 8, t.panel);
    g.drawRoundRect(x, y, w, h, 8, t.green);
    g.setTextDatum(textdatum_t::top_center);
    g.setFont(&fonts::Font4);
    g.setTextColor(t.green, t.panel);
    g.drawString(_state == READY ? _title : _state == PAUSED ? "Paused" : _record ? "New best!" : "Game over", W / 2, y + 8);
    g.setFont(&fonts::Font2);
    g.setTextColor(t.txt, t.panel);
    if (_state == PAUSED) {                         // go on, or start again
      g.drawString(GAME_TOUCH ? "go on" : ON, W / 2 - w / 4, y + 38);
      g.setTextColor(t.dim, t.panel);
      g.drawString(GAME_TOUCH ? "new game" : "n: new game", W / 2 + w / 4, y + 38);
      g.drawFastVLine(W / 2, y + 38, 14, t.line);
    } else g.drawString(_state == READY ? _how : AGAIN, W / 2, y + 38);
    g.drawFastHLine(x + 12, y + SOUND_ROW, w - 24, t.line);
    const char* so = soundSays();
    const int tw = g.textWidth(so);
    g.setTextColor(ui_settings.gamesQuiet || !heard() ? t.dim : t.txt, t.panel);
    g.drawString(so, W / 2 + 10, y + SOUND_ROW + 5);
    speaker(g, W / 2 - tw / 2 - 12, y + SOUND_ROW + 13);
    g.setTextDatum(textdatum_t::top_left);
  }

protected:
  enum State : uint8_t { READY, PLAY, PAUSED, OVER };
  virtual void restart() = 0;
  virtual void step(uint32_t ms) = 0;               // marks what it moves
  virtual void paint(Canvas& g) = 0;
  virtual void moving() {}                          // marks what was still on its way in the last picture
  // That place has changed. Places that overlap become one, so nothing is drawn of two moments.
  void mark(int x0, int y0, int x1, int y1) {
    Part a = {(int16_t)max(x0, 0), (int16_t)max(y0, (int)L::HEAD_Y), (int16_t)min(x1, W), (int16_t)min(y1, H)};
    if (a.x0 >= a.x1 || a.y0 >= a.y1) return;
    auto join = [&](int i) {
      a = {min(a.x0, _p[i].x0), min(a.y0, _p[i].y0), max(a.x1, _p[i].x1), max(a.y1, _p[i].y1)};
      _p[i] = _p[--_n];
    };
    for (int i = 0; i < _n; i++)
      if (a.x0 < _p[i].x1 && _p[i].x0 < a.x1 && a.y0 < _p[i].y1 && _p[i].y0 < a.y1) { join(i); i = -1; }
    if (_n == PARTS) {                              // no more room: with the one that makes it grow least
      int best = 0;
      long least = 0;
      for (int i = 0; i < _n; i++) {
        const long grown = (long)(max(a.x1, _p[i].x1) - min(a.x0, _p[i].x0)) * (max(a.y1, _p[i].y1) - min(a.y0, _p[i].y0)) - (long)(_p[i].x1 - _p[i].x0) * (_p[i].y1 - _p[i].y0);
        if (!i || grown < least) { least = grown; best = i; }
      }
      join(best);
      mark(a.x0, a.y0, a.x1, a.y1);
      return;
    }
    _p[_n++] = a;
  }
  // Is any of that place being drawn now?
  static bool sees(Canvas& g, int x0, int y0, int x1, int y1) {
    int32_t x, y, w, h;
    g.getClipRect(&x, &y, &w, &h);
    return x0 < x + w && x < x1 && y0 < y + h && y < y1;
  }
  // Something begun at `at` that lasts `ms`: is it, or was it in the last picture? `bit`: its own in `was`.
  static bool goes(uint8_t& was, int bit, uint32_t at, uint16_t ms) {
    const int32_t e = (int32_t)(millis() - at);
    const bool now = at && e < ms && e > -1000, before = (was >> bit) & 1;
    was = now ? was | 1 << bit : was & ~(1 << bit);
    return now || before;
  }
  // The wheel moving a click under the finger that presses it is not a turn.
  void pressed() { _pressAt = millis() | 1; }
  bool wobble(int d) const { return GAME_WHEEL && abs(d) < 2 && _pressAt && (int32_t)(millis() - _pressAt) < 120; }
  // What the game is made of, to be kept and taken back. load() says no to what can't be.
  virtual size_t save(uint8_t* out) = 0;
  virtual bool load(const uint8_t* in, size_t n) = 0;
  void keep() {
    if (_state != PLAY && _state != PAUSED) return;
    uint8_t* b = (uint8_t*)malloc(sizeof(SaveHead) + SAVE_MAX);
    if (!b) return;
    const SaveHead h = {SAVE_VER, {0, 0, 0}, _score};
    memcpy(b, &h, sizeof(h));
    const size_t n = sizeof(h) + save(b + sizeof(h));
    Preferences p;
    if (p.begin("inw-games", false)) { p.putBytes(saveKey(_key).c_str(), b, n); p.end(); }
    free(b);
  }
  void takeUp() {                                    // from each game's constructor, once it is whole
    Preferences p;
    if (!p.begin("inw-games", true)) return;
    const String k = saveKey(_key);
    const size_t n = p.isKey(k.c_str()) ? p.getBytesLength(k.c_str()) : 0;
    uint8_t* b = n > sizeof(SaveHead) && n <= sizeof(SaveHead) + SAVE_MAX ? (uint8_t*)malloc(n) : nullptr;
    if (b && p.getBytes(k.c_str(), b, n) == n) {
      SaveHead h;
      memcpy(&h, b, sizeof(h));
      if (h.ver == SAVE_VER && load(b + sizeof(h), n - sizeof(h))) { _score = h.score; _state = PAUSED; }
      else restart();
    }
    free(b);
    p.end();
  }
  bool startOver() { _state = READY; return go(); }
  // Paused: N, or a tap on the box's right half, starts a new game.
  // V, and on glass the speaker beside the title or in the box: the games' sounds on and off.
  bool newKey(char c) { return soundKey(c) || (_state == PAUSED && (c | 0x20) == 'n' && startOver()); }
  virtual bool everyKey() const { return false; }     // every key does something while it runs: V too
  bool soundKey(char c) { return (c | 0x20) == 'v' && !(_state == PLAY && everyKey()) && flipSound(); }
#if BOARD_HAS_TOUCH
  bool newTap(const TouchEvent& e) {
    if (_state != PLAY && e.x >= 30 && e.x < W - 30 && e.y >= BOX_Y + SOUND_ROW && e.y < BOX_Y + BOX + 6) return flipSound();
    return _state == PAUSED && e.x > W / 2 && e.x < W - 30 && e.y >= BOX_Y && e.y < BOX_Y + SOUND_ROW && startOver();
  }
  // The speaker beside the title: each game asks this first.
  bool soundTap(const TouchEvent& e) {
    return e.type == TouchEvent::Tap && e.y >= L::HEAD_Y && e.y < TOP && _speakerX && abs(e.x - _speakerX) < 22 && flipSound();
  }
#endif
  // An input: starts, or goes on, when it isn't running, and is then used up.
  bool go() {
    if (_state == PLAY) return false;
    if (millis() - _endedAt < 500 && _state == OVER) return true;   // the key still being hammered at the end
    if (_state != PAUSED) { finish(); _score = 0; _record = false; restart(); }
    _state = PLAY; _last = millis(); dirty = true;
    return true;
  }
  void over() {
    _state = OVER; _endedAt = millis(); _record = _score > _best;
    gsnd::synth(snd::later(_record ? snd::BEST : snd::OVER, 260));      // after what ended it
    finish(); dropSave(_key); dirty = true;
  }
  bool inMotion() const { return _going; }
  bool playing() const { return _state == PLAY; }
  bool ended() const { return _state == OVER; }
  static int dirOf(char c) {                        // 0 up, 1 right, 2 down, 3 left
    switch (c | 0x20) { case 'w': return 0; case 'd': return 1; case 's': return 2; case 'a': return 3; }
    return -1;
  }
  uint32_t _score = 0;

private:
  static constexpr const char* AGAIN = GAME_TOUCH ? "tap to play" : GAME_KEYS ? "enter to play" : "press to play";
  static constexpr const char* ON = GAME_KEYS ? "enter: go on" : "press: go on";
  // -- its sounds. What the device says goes first: where it keeps quiet, so does the game.
  static constexpr int BOX = 82, BOX_Y = TOP + (H - TOP - BOX) / 2, SOUND_ROW = 57;
  static bool heard() { return ui_settings.volume && app::soundAllowed(); }
  static const char* soundSays() {
    if (!ui_settings.sound || !ui_settings.volume) return "sounds are off in settings";
    if (!heard()) return "do not disturb is on";
    if (GAME_TOUCH) return ui_settings.gamesQuiet ? "sound off" : "sound on";
    return ui_settings.gamesQuiet ? "v: sound off" : "v: sound on";
  }
  bool flipSound() {
    ui_settings.gamesQuiet = !ui_settings.gamesQuiet;
    markUiDirty();
    gsnd::tick();
    if (!ui_settings.gamesQuiet) gsnd::synth(snd::ON);
    mark(0, L::HEAD_Y, W, TOP);
    if (_state != PLAY) dirty = true;
    return true;
  }
  int soundX(Canvas& g) { g.setFont(&fonts::Font2); return _speakerX = max(82, 18 + (int)g.textWidth(_title) + 16); }      // clear of the way back, which is the title's left end
  static void speaker(Canvas& g, int x, int y) {      // x, y: its middle. Crossed out when it won't be heard
    const Theme& t = nav.theme();
    const bool on = !ui_settings.gamesQuiet && heard();
    const uint16_t c = on ? t.txt : t.dim;
    g.fillRect(x - 7, y - 2, 3, 5, c);
    for (int i = 0; i < 4; i++) g.drawFastVLine(x - 4 + i, y - 2 - i, 5 + 2 * i, c);
    if (on) { for (int i = -2; i <= 2; i++) g.drawPixel(x + 3 - (abs(i) == 2), y + i, c); for (int i = -4; i <= 4; i++) g.drawPixel(x + 6 - (abs(i) > 2) - (abs(i) == 4), y + i, c); }
    else for (int i = 0; i < 5; i++) { g.drawPixel(x + 3 + i, y - 2 + i, t.red); g.drawPixel(x + 4 + i, y - 2 + i, t.red); g.drawPixel(x + 7 - i, y - 2 + i, t.red); g.drawPixel(x + 8 - i, y - 2 + i, t.red); }
  }
  void finish() { if (_score > _best) { _best = _score; keepBest(_key, _best); } }
  const char *_title, *_key, *_how;
  uint32_t _best, _last = 0, _endedAt = 0, _partAt = 0, _shown = 0, _pressAt = 0;
  State _state = READY;
  bool _record = false, _going = false;             // _going: something was still on its way in the last picture
  Part _p[PARTS];
  int _n = 0, _speakerX = 0;
};

}  // namespace
