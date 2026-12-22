// Games (Tools > games). Nothing here touches the mesh: messages still arrive, sound and
// show their banner while one is open. A game stops by itself when the screen dims or
// another page covers it, and goes on at the next key. Left in the middle it is kept, over a
// restart too, and is there paused the next time.
//   T-Deck  tap or swipe, or the trackball      M9  arrows and Enter
//   pager   the wheel and its press, or w a s d
#include <Preferences.h>
#include <esp_random.h>
#include "app.h"
#include "ui.h"
#include "backlight.h"
#include "mascot.h"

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
  GameView(const char* title, const char* key, const char* how) : _title(title), _key(key), _how(how), _best(bestOf(key)) {}
  ~GameView() override { finish(); }                 // each game has keep() in its own, while it is still whole
  bool wantsAllKeys() override { return true; }
  bool flows() override { return false; }            // the game has the screen, and the time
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
    }
    paint(g);
    if (motion::wanted()) _going = true;
    if (_state == PLAY) return;
    const Theme& t = nav.theme();
    const int w = W - 60, h = 62, x = 30, y = TOP + (H - TOP - h) / 2;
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
  bool newKey(char c) { return _state == PAUSED && (c | 0x20) == 'n' && startOver(); }
#if BOARD_HAS_TOUCH
  bool newTap(const TouchEvent& e) {
    const int h = 62, y = TOP + (H - TOP - h) / 2;
    return _state == PAUSED && e.x > W / 2 && e.x < W - 30 && e.y >= y && e.y < y + h && startOver();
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
  bool inMotion() const { return _going; }
  void over() { _state = OVER; _endedAt = millis(); _record = _score > _best; finish(); dropSave(_key); dirty = true; }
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
  void finish() { if (_score > _best) { _best = _score; keepBest(_key, _best); } }
  const char *_title, *_key, *_how;
  uint32_t _best, _last = 0, _endedAt = 0, _partAt = 0, _shown = 0, _pressAt = 0;
  State _state = READY;
  bool _record = false, _going = false;             // _going: something was still on its way in the last picture
  Part _p[PARTS];
  int _n = 0;
};

// ---- Sasquatch Run: he runs, you jump him over logs and rocks --------------------------
class RunGame : public GameView {
public:
  RunGame() : GameView("Sasquatch Run", "run", HOW) { restart(); takeUp(); }
  ~RunGame() override { keep(); }
  void press() override { jump(); }
  void rotate(int d) override { if (d) jump(); }
  void key(char c) override { if (!newKey(c)) jump(); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.type != TouchEvent::Down || e.y < TOP) return false;
    if (newTap(e)) return true;
    jump();
    return true;
  }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "tap to jump the logs" : GAME_KEYS ? "enter to jump the logs" : "press to jump the logs";
  static constexpr int GROUND = H - 22, TALL = 58, MX = 54;
  void restart() override {
    _y = _v = 0; _dist = 0; _phase = 0;
    for (auto& o : _o) o.w = 0;
    _next = W * 0.9f;
  }
  // Him above the trees, where there is only sky. (Below that all of it goes by on every picture.)
  static constexpr int SKY = GROUND - 78;
  void him() { mark(MX - 46, GROUND - (int)_y - TALL - 34, MX + 46, SKY); }
  void step(uint32_t ms) override {
    const float s = ms / 1000.0f;
    him();
    const float speed = min(150.0f + _dist / 45.0f, 300.0f);   // px a second, quicker as he goes
    const float dx = speed * s;
    _dist += dx; _phase += dx / 16.0f;
    _score = (uint32_t)(_dist / 10);
    if (_y > 0 || _v > 0) { _y += _v * s; _v -= 900 * s; if (_y <= 0) { _y = 0; _v = 0; } }
    for (auto& o : _o) {
      if (!o.w) continue;
      o.x -= dx;
      if (o.x + o.w < 0) { o.w = 0; continue; }
      // Kinder than it looks: only his middle and feet count.
      if (o.x < MX + 9 && o.x + o.w > MX - 9 && _y < o.h - 4) { over(); return; }
    }
    if ((_next -= dx) <= 0) {
      for (auto& o : _o) if (!o.w) { o.rock = rnd(3) == 0; o.w = o.rock ? 16 : 22 + rnd(3) * 8; o.h = o.rock ? 24 : 15; o.x = W; break; }
      _next = speed * (0.95f + rnd(90) / 100.0f);              // always room to land and jump again
    }
    mark(0, SKY, W, GROUND + 9);
    him();
  }
  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    for (int i = 0; i < 5; i++) {                   // far trees, a quarter of his speed
      const int span = W + 60, x = W - (((int)(_dist / 4) + i * span / 5) % span);
      const int h = 46 + (i * 37) % 30;
      g.fillTriangle(x, GROUND - h, x - h / 4, GROUND, x + h / 4, GROUND, t.panel);
    }
    g.drawFastHLine(0, GROUND, W, t.greenDim);
    for (int x = -((int)_dist % 40); x < W; x += 40) g.drawFastHLine(x, GROUND + 8, 14, t.line);
    for (const auto& o : _o) {
      if (!o.w) continue;
      const int x = (int)o.x;
      if (o.rock) g.fillTriangle(x + o.w / 2, GROUND - o.h, x - 3, GROUND, x + o.w + 3, GROUND, t.dim);
      else { g.fillRoundRect(x, GROUND - o.h, o.w, o.h, 6, t.amber); g.drawCircle(x + o.w - 7, GROUND - o.h / 2, 4, t.bg); }
    }
    SquatchPose pose;
    if (_y > 0) pose.armsUp = 1;
    drawSasquatch(g, t, MX, GROUND - (int)_y, TALL, _y > 0 ? 0.8f : _phase, t.amber, pose);
  }

private:
  struct Kept { float y, v, dist, phase, next; struct { float x; int16_t w, h, rock; } o[4]; };
  size_t save(uint8_t* out) override {
    Kept k = {_y, _v, _dist, _phase, _next, {}};
    for (int i = 0; i < 4; i++) k.o[i] = {_o[i].x, (int16_t)_o[i].w, (int16_t)_o[i].h, (int16_t)_o[i].rock};
    memcpy(out, &k, sizeof(k));
    return sizeof(k);
  }
  bool load(const uint8_t* in, size_t n) override {
    Kept k;
    if (n != sizeof(k)) return false;
    memcpy(&k, in, n);
    if (!(k.dist >= 0 && k.dist < 1e7f && k.y >= 0 && k.y < H && fabsf(k.v) < 2000 && k.next > -W && k.next < 4 * W)) return false;
    _y = k.y; _v = k.v; _dist = k.dist; _phase = k.phase; _next = k.next;
    for (int i = 0; i < 4; i++) { _o[i].x = k.o[i].x; _o[i].w = constrain(k.o[i].w, 0, 60); _o[i].h = constrain(k.o[i].h, 0, 40); _o[i].rock = k.o[i].rock; }
    return true;
  }
  void jump() { if (go()) return; if (_y <= 0) _v = 345; }
  struct Thing { float x; int w = 0, h = 0; bool rock = false; } _o[4];
  float _y = 0, _v = 0, _dist = 0, _phase = 0, _next = 0;
};

// ---- Snake -----------------------------------------------------------------------------
class SnakeGame : public GameView {
public:
  SnakeGame() : GameView("Snake", "snake", HOW) { restart(); takeUp(); }
  ~SnakeGame() override { keep(); }
  void press() override { go(); }
  void rotate(int d) override { if (!go() && d) turn((_want + (d > 0 ? 1 : 3)) & 3); }   // a wheel steers left and right
  bool roll(int dx, int dy) {
    if (!go()) turn(abs(dx) > abs(dy) ? (dx > 0 ? 1 : 3) : (dy > 0 ? 2 : 0));
    return true;
  }
  void key(char c) override { if (newKey(c) || go()) return; const int d = dirOf(c); if (d >= 0) turn(d); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.y < TOP && e.type != TouchEvent::Drag) return false;
    if (e.type == TouchEvent::Tap) { if (!newTap(e)) go(); return true; }
    if (e.type == TouchEvent::Down) { _ax = _ay = 0; return true; }
    if (e.type != TouchEvent::Drag || !playing()) return true;
    _ax += e.dx; _ay += e.dy;                       // turns as soon as the finger has gone far enough, not when it lifts
    if (abs(_ax) < 10 && abs(_ay) < 10) return true;
    turn(abs(_ax) > abs(_ay) ? (_ax > 0 ? 1 : 3) : (_ay > 0 ? 2 : 0));
    _ax = _ay = 0;
    return true;
  }
  bool swipeBack() override { return !playing(); }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "swipe or roll to steer" : GAME_WHEEL ? "turn the wheel to steer" : "arrows to steer";
  static constexpr int C = 12, NX = (W - 8) / C, NY = (H - TOP - 8) / C, N = NX * NY;
  static constexpr int X0 = (W - NX * C) / 2, Y0 = TOP + (H - TOP - NY * C) / 2;
  void restart() override {
    memset(_on, 0, sizeof(_on));
    _len = 4; _head = 3; _dir = _want = 1; _since = 0; _tailWas = -1;
    for (int i = 0; i < 4; i++) { _b[i] = (NY / 2) * NX + 3 + i; _on[_b[i]] = true; }
    feed();
  }
  void square(int a, int b) {                        // two squares, and what is between them
    const int x0 = min(a % NX, b % NX), x1 = max(a % NX, b % NX), y0 = min(a / NX, b / NX), y1 = max(a / NX, b / NX);
    mark(X0 + x0 * C, Y0 + y0 * C, X0 + (x1 + 1) * C, Y0 + (y1 + 1) * C);
  }
  void ends() {                                      // his head and his tail, on their way into and out of a square
    square(_b[(_head + N - 1) % N], _b[_head]);
    if (_tailWas >= 0) square(_tailWas, _b[(_head + N - _len + 1) % N]);
  }
  void step(uint32_t ms) override {
    const uint32_t pace = max(85, 190 - (int)_len * 2);
    if ((_since += ms) < pace) { if (motion::on() && _since < HOP_MS + 40) ends(); return; }   // still sliding into the square
    _since = min(_since - pace, (uint32_t)33);         // what is over counts for the next step, or the pace limps
    ends();
    _tailWas = _b[(_head + N - _len + 1) % N];
    _dir = _want;
    const int c = _b[_head];
    int x = c % NX, y = c / NX;
    if (_dir == 0) y--; else if (_dir == 1) x++; else if (_dir == 2) y++; else x--;
    if (x < 0 || y < 0 || x >= NX || y >= NY) { over(); return; }
    const int to = y * NX + x;
    const bool ate = to == _food;
    if (!ate) _on[_b[(_head + N - _len + 1) % N]] = false;      // the tail moves off first, so following it is fine
    if (_on[to]) { over(); return; }
    _head = (_head + 1) % N;
    _b[_head] = to; _on[to] = true;
    if (ate) { _len++; _score++; if (_len >= N) { over(); return; } feed(); square(_food, _food); }
    ends();
  }
  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    g.drawRect(X0 - 2, Y0 - 2, NX * C + 4, NY * C + 4, t.line);
    // The head slides into its square and the tail out of the one it left, quick enough
    // that he is never shown behind where he is.
    const float f = motion::on() && playing() && _tailWas >= 0 ? min(1.0f, (float)(_since + 33) / HOP_MS) : 1;
    auto between = [&](int from, int to, uint16_t col) {
      const float x = from % NX + (to % NX - from % NX) * f, y = from / NX + (to / NX - from / NX) * f;
      g.fillRoundRect(X0 + (int)lroundf(x * C) + 1, Y0 + (int)lroundf(y * C) + 1, C - 2, C - 2, 3, col);
    };
    if (f < 1) between(_tailWas, _b[(_head + N - _len + 1) % N], t.greenDim);
    for (int i = _len - 1; i >= 0; i--) {
      const int c = _b[(_head + N - i) % N];
      if (!i && f < 1) { between(_b[(_head + N - 1) % N], c, t.green); break; }
      if (!sees(g, X0 + (c % NX) * C, Y0 + (c / NX) * C, X0 + (c % NX + 1) * C, Y0 + (c / NX + 1) * C)) continue;
      g.fillRoundRect(X0 + (c % NX) * C + 1, Y0 + (c / NX) * C + 1, C - 2, C - 2, 3, i ? t.greenDim : t.green);
    }
    g.fillCircle(X0 + (_food % NX) * C + C / 2, Y0 + (_food / NX) * C + C / 2, C / 2 - 2, t.amber);
  }

private:
  // The board's size, which way, the food, and every square of him from the head back.
  size_t save(uint8_t* out) override {
    uint16_t* o = (uint16_t*)out;
    *o++ = NX; *o++ = NY; *o++ = _dir; *o++ = _food; *o++ = _len;
    for (int i = 0; i < _len; i++) *o++ = _b[(_head + N - i) % N];
    return (uint8_t*)o - out;
  }
  bool load(const uint8_t* in, size_t n) override {
    uint16_t h[5];
    if (n < sizeof(h)) return false;
    memcpy(h, in, sizeof(h));
    const int len = h[4];
    if (h[0] != NX || h[1] != NY || h[2] > 3 || h[3] >= N || len < 1 || len >= N || n != sizeof(h) + 2 * (size_t)len) return false;
    memset(_on, 0, sizeof(_on));
    for (int i = 0; i < len; i++) {
      uint16_t c;
      memcpy(&c, in + sizeof(h) + 2 * i, 2);
      if (c >= N || _on[c]) return false;
      _b[len - 1 - i] = c; _on[c] = true;
    }
    if (_on[h[3]]) return false;
    _len = len; _head = len - 1; _dir = _want = h[2]; _food = h[3]; _since = 0;
    return true;
  }
  static_assert(10 + 2 * N <= SAVE_MAX, "a full board must fit");
  void turn(int d) { if (((d + 2) & 3) != _dir) _want = d; }     // never straight back on itself
  void feed() { do _food = rnd(N); while (_on[_food]); }
  uint16_t _b[N];
  bool _on[N];
  static constexpr uint32_t HOP_MS = 90;
  int _len = 0, _head = 0, _dir = 1, _want = 1, _food = 0, _ax = 0, _ay = 0, _tailWas = -1;
  uint32_t _since = 0;
};

// ---- 2048 ------------------------------------------------------------------------------
class G2048 : public GameView {
public:
  G2048() : GameView("2048", "2048", HOW) { restart(); takeUp(); }
  ~G2048() override { keep(); }
  void press() override { pressed(); if (!go() && GAME_WHEEL) slide(_pick); }
  void rotate(int d) override {                      // a wheel picks a way, a press slides
    if (wobble(d) || go() || !d) return;
    _pick = (_pick + (d > 0 ? 1 : 3)) & 3;
    mark(CX - 30, CY - 30, CX + 31, CY + 31);
  }
  bool roll(int dx, int dy) { if (!go()) slide(abs(dx) > abs(dy) ? (dx > 0 ? 1 : 3) : (dy > 0 ? 2 : 0)); return true; }
  void key(char c) override { if (newKey(c) || go()) return; const int d = dirOf(c); if (d >= 0) slide(d); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.y < TOP && e.type != TouchEvent::Drag) return false;
    if (e.type == TouchEvent::Tap) { if (!newTap(e)) go(); return true; }
    if (e.type == TouchEvent::Down) { _ax = _ay = 0; _slid = false; return true; }
    if (e.type != TouchEvent::Drag || !playing() || _slid) return true;
    _ax += e.dx; _ay += e.dy;
    if (abs(_ax) < 16 && abs(_ay) < 16) return true;
    slide(abs(_ax) > abs(_ay) ? (_ax > 0 ? 1 : 3) : (_ay > 0 ? 2 : 0));
    _slid = true;                                   // one slide a swipe
    return true;
  }
  bool swipeBack() override { return !playing(); }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "swipe or roll to slide" : GAME_WHEEL ? "wheel picks a way, press slides" : "arrows to slide";
  static constexpr int C = (H - TOP - 8) / 4, X0 = (W - C * 4) / 2, Y0 = TOP + 4;
  static constexpr int CX = X0 + 4 * C + 44, CY = Y0 + 2 * C;      // the four ways, beside the board
  void restart() override { memset(_c, 0, sizeof(_c)); _at = 0; drop(); drop(); }
  void step(uint32_t) override {}
  void moving() override { mark(_hull.x0, _hull.y0, _hull.x1, _hull.y1); }      // what the last slide touched
  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    g.setTextDatum(textdatum_t::middle_center);
    // A slide: first every tile runs to its square, then the joined ones swell and the new
    // one grows in. The next slide can come at any moment: the board itself has moved.
    const float p = motion::phase(_at, 210), run = min(1.0f, p * 2);
    for (int i = 0; i < 16; i++) if (!_c[i] || p < 1) tile(g, t, X0 + (i % 4) * C, Y0 + (i / 4) * C, 0, 0);
    if (run < 1) {
      const float e = motion::easeOut(run);
      for (int k = 0; k < _runs; k++) {
        const Run& r = _run[k];
        const float x = r.from % 4 + (r.to % 4 - r.from % 4) * e, y = r.from / 4 + (r.to / 4 - r.from / 4) * e;
        tile(g, t, X0 + (int)lroundf(x * C), Y0 + (int)lroundf(y * C), r.v, 0);
      }
    } else {
      const float q = p * 2 - 1;
      for (int i = 0; i < 16; i++) {
        if (!_c[i]) continue;
        const int grow = p >= 1 ? 0 : i == _new ? -(int)lroundf((1 - q) * (C / 2 - 4)) : (_joined >> i) & 1 ? (int)lroundf(3 * sinf(q * 3.1416f)) : 0;
        tile(g, t, X0 + (i % 4) * C, Y0 + (i / 4) * C, _c[i], grow);
      }
    }
    g.setTextDatum(textdatum_t::top_left);
    if (!GAME_WHEEL) return;
    static const int8_t DX[4] = {0, 1, 0, -1}, DY[4] = {-1, 0, 1, 0};
    for (int d = 0; d < 4; d++) {
      const int x = CX + DX[d] * 16, y = CY + DY[d] * 16;       // which way a press slides
      g.fillTriangle(x + DX[d] * 11, y + DY[d] * 11, x - DY[d] * 9, y - DX[d] * 9, x + DY[d] * 9, y + DX[d] * 9, d == _pick ? t.green : t.line);
    }
  }

private:
  // A tile (v 0: the empty square) with its cell's corner at x, y; grow: px bigger all round.
  static void tile(Canvas& g, const Theme& t, int x, int y, int v, int grow) {
    if (!sees(g, x - 2, y - 2, x + C + 2, y + C + 2)) return;
    const uint16_t bg = !v ? t.panel : v < 3 ? t.greenDim : v < 6 ? t.blue : v < 9 ? t.green : t.amber;
    g.fillRoundRect(x + 2 - grow, y + 2 - grow, C - 4 + 2 * grow, C - 4 + 2 * grow, 5, bg);
    if (!v || grow < -8) return;
    char s[8];
    snprintf(s, sizeof(s), "%lu", 1UL << v);
    g.setFont(v < 10 ? (const lgfx::IFont*)&fonts::Font4 : (const lgfx::IFont*)&fonts::Font2);
    // Black or white, whichever the theme's colour shows better.
    const int lum = ((bg >> 11) & 31) * 2 * 3 + ((bg >> 5) & 63) * 6 + (bg & 31) * 2;
    g.setTextColor(lum > 330 ? TFT_BLACK : TFT_WHITE);
    g.drawString(s, x + C / 2, y + C / 2 + 1);
  }
  size_t save(uint8_t* out) override { memcpy(out, _c, 16); return 16; }
  bool load(const uint8_t* in, size_t n) override {
    if (n != 16) return false;
    int any = 0;
    for (int i = 0; i < 16; i++) { if (in[i] > 17) return false; any += in[i] != 0; }
    if (any < 2) return false;
    memcpy(_c, in, 16);
    return true;
  }
  void drop() {
    int n = 0;
    for (uint8_t v : _c) n += !v;
    if (!n) return;
    n = rnd(n);
    for (uint8_t& v : _c) if (!v && !n--) { v = rnd(10) ? 1 : 2; _new = &v - _c; return; }
  }
  // Cell k (0 = the edge slid to) of line i, for a slide in direction d.
  static int at(int d, int i, int k) { return d == 0 ? k * 4 + i : d == 2 ? (3 - k) * 4 + i : d == 3 ? i * 4 + k : i * 4 + 3 - k; }
  void slide(int d) {
    bool moved = false;
    _runs = 0; _joined = 0;
    for (int i = 0; i < 4; i++) {
      uint8_t out[4] = {};
      int n = 0;
      bool joined = false;
      for (int k = 0; k < 4; k++) {
        const uint8_t v = _c[at(d, i, k)];
        if (!v) continue;
        if (n && out[n - 1] == v && !joined) { out[n - 1]++; _score += 1UL << out[n - 1]; joined = true; }   // a joined tile doesn't join again
        else { out[n++] = v; joined = false; }
        _run[_runs++] = {(uint8_t)at(d, i, k), (uint8_t)at(d, i, n - 1), v};
        if (joined) _joined |= 1u << at(d, i, n - 1);
      }
      for (int k = 0; k < 4; k++) { uint8_t& c = _c[at(d, i, k)]; if (c != out[k]) { c = out[k]; moved = true; } }
    }
    if (!moved) return;
    if (inMotion()) moving();                          // the one before, where it had got to
    _at = motion::stamp();
    drop();
    _hull = {(int16_t)W, (int16_t)H, 0, 0};
    auto cell = [&](int i) {                           // a joined one swells a little past its square
      const int x = X0 + i % 4 * C, y = Y0 + i / 4 * C;
      _hull = {(int16_t)min<int>(_hull.x0, x - 2), (int16_t)min<int>(_hull.y0, y - 2), (int16_t)max<int>(_hull.x1, x + C + 2), (int16_t)max<int>(_hull.y1, y + C + 2)};
    };
    for (int k = 0; k < _runs; k++) if (_run[k].from != _run[k].to) { cell(_run[k].from); cell(_run[k].to); }
    for (int i = 0; i < 16; i++) if (i == _new || (_joined >> i) & 1) cell(i);
    moving();
    for (int i = 0; i < 16; i++)
      if (!_c[i] || (i % 4 < 3 && _c[i] == _c[i + 1]) || (i < 12 && _c[i] == _c[i + 4])) return;
    over();
  }
  uint8_t _c[16] = {};
  struct Run { uint8_t from, to, v; } _run[16];     // the last slide, for the picture only
  int _runs = 0, _new = -1;
  Part _hull = {0, 0, 0, 0};
  uint16_t _joined = 0;
  uint32_t _at = 0;
  int _pick = 3, _ax = 0, _ay = 0;
  bool _slid = false;
};

// ---- shared by the two block games --------------------------------------------------------
// Seven colours made of the theme's own.
uint16_t tint(const Theme& t, int k) {
  switch (k) {
    case 0: return t.green;
    case 1: return t.amber;
    case 2: return t.blue;
    case 3: return mixColor(t.amber, t.red, 0.7f);
    case 4: return mixColor(t.green, t.blue, 0.55f);
    case 5: return mixColor(t.dim, t.txt, 0.35f);
    default: return mixColor(mixColor(t.blue, t.red, 0.5f), t.txt, 0.2f);
  }
}
// Each colour with the light on its top edge and the shade under it, worked out once a frame.
struct Inks {
  uint16_t face[7], lit[7], shade[7];
  explicit Inks(const Theme& t) {
    for (int k = 0; k < 7; k++) {
      // A theme may have two of its colours much alike: the later one is made lighter or darker.
      const uint16_t was = face[k] = tint(t, k);
      for (int n = 0; n < 6 && alike(t, k); n++) face[k] = mixColor(was, n < 3 ? TFT_WHITE : TFT_BLACK, 0.2f * (n % 3 + 1));
      lit[k] = mixColor(face[k], TFT_WHITE, 0.4f); shade[k] = mixColor(face[k], TFT_BLACK, 0.35f);
    }
  }
  static int apart(uint16_t a, uint16_t b) { return 2 * abs((a >> 11) - (b >> 11)) + abs(((a >> 5) & 63) - ((b >> 5) & 63)) + 2 * abs((a & 31) - (b & 31)); }
  static constexpr int NEAR = 20;
private:
  bool alike(const Theme& t, int k) const {
    if (apart(face[k], t.panel) < 2 * NEAR) return true;
    for (int i = 0; i < k; i++) if (apart(face[k], face[i]) < NEAR) return true;
    return false;
  }
};
// One of those still in the bag, and out of it. Every kind comes once before any comes again,
// so nobody waits for ever for the one they need.
int fromBag(uint64_t& bag, int kinds) {
  if (!bag) bag = (1ULL << kinds) - 1;
  int n = 0;
  for (int i = 0; i < kinds; i++) n += (bag >> i) & 1;
  n = rnd(n);
  for (int i = 0; i < kinds; i++)
    if ((bag >> i) & 1 && !n--) { bag &= ~(1ULL << i); return i; }
  return 0;
}
// A word in the middle of the board for a moment ("+60"), rising as it goes.
struct Shout {
  char s[24] = "";
  uint32_t at = 0;
  static constexpr uint16_t MS = 800;
  void say(const char* what) { strlcpy(s, what, sizeof(s)); at = motion::stamp(); }
  static constexpr int HALF = 112, UP = 30, DOWN = 16;      // how far from the middle it can reach
  void draw(Canvas& g, const Theme& t, int cx, int cy) {
    const float p = motion::phase(at, MS);
    if (p >= 1) return;
    g.setFont(&fonts::Font4);
    const int w = g.textWidth(s) + 18, h = 30, y = cy - h / 2 - (int)lroundf(14 * motion::easeOut(p));
    g.fillRoundRect(cx - w / 2, y, w, h, 8, t.panel);
    g.drawRoundRect(cx - w / 2, y, w, h, 8, t.amber);
    g.setTextColor(t.amber);
    g.setTextDatum(textdatum_t::top_center);
    g.drawString(s, cx, y + 5);
    g.setTextDatum(textdatum_t::top_left);
  }
};

// ---- Squatch Blocks: three pieces at a time onto a board of 8 x 8, full rows and columns go -----
// A finger drags a piece; it hangs a little above the finger, and the squares it would land on
// are marked. With keys or a ball: pick one, move it, press. A wheel goes through the places
// where it fits. Backspace puts it back, space takes the next one.
class BlocksGame : public GameView {
public:
  BlocksGame() : GameView("Squatch Blocks", "blocks", HOW) { restart(); takeUp(); }
  ~BlocksGame() override { keep(); }
  void press() override { pressed(); if (!begin()) use(); }
  void rotate(int d) override { if (!wobble(d) && !begin() && d) wheel(d); }
  bool roll(int dx, int dy) { if (!begin()) steer(dx, dy); return true; }
  void key(char c) override {
    if (newKey(c) || begin()) return;
    if (c == '\n') { use(); return; }
    if (c == ' ') { swap(); return; }
    static const int8_t DX[4] = {0, 1, 0, -1}, DY[4] = {-1, 0, 1, 0};
    const int d = dirOf(c);
    if (d >= 0) steer(DX[d], DY[d]);
  }
  bool menuKey() { if (!playing()) return false; swap(); return true; }
  bool backspace() override {
    if (!playing() || _held < 0) return false;
    putBack();
    return true;
  }
  void resume() override { putBack(); GameView::resume(); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (_held >= 0 && !_byKeys) {                   // a finger has one: all of this is about that
      if (e.type == TouchEvent::Drag || e.type == TouchEvent::LongPress) { _fx = e.x; _fy = e.y; return true; }
      if (e.type == TouchEvent::Up || e.type == TouchEvent::Tap) { _fx = e.x; _fy = e.y; letGo(); return true; }
      putBack();                                    // a second finger, or the lift that never came
    }
    if (e.y < TOP) return false;
    if (e.type == TouchEvent::Tap) { if (!newTap(e)) begin(); return true; }
    if (e.type != TouchEvent::Down || !playing()) return true;
    for (int i = 0; i < 3; i++) {
      if (_hand[i] == NONE || e.x < slotX(i) || e.x >= slotX(i) + SW || e.y < slotY(i) || e.y >= slotY(i) + SH) continue;
      putBack();
      _held = i; _byKeys = _keys = false;
      _fx = e.x; _fy = e.y; _grabAt = motion::stamp();
    }
    return true;
  }
  bool swipeBack() override { return !playing(); }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "drag a piece onto the board" : GAME_WHEEL ? "press: pick, then place. wheel moves" : "enter: pick, then place";
  // A piece: how wide and high it is, and its rows from the top, the left square in bit 0.
  struct Shape { uint8_t w, h, r[5], ink; };
  static constexpr int KINDS = 37, B = 8;
  static constexpr uint8_t NONE = 0xFF;
  static const Shape& shape(int k) {
    static const Shape S[KINDS] = {
      {1, 1, {1}, 1},
      {2, 1, {3}, 2}, {1, 2, {1, 1}, 2},
      {3, 1, {7}, 2}, {1, 3, {1, 1, 1}, 2},
      {4, 1, {15}, 0}, {1, 4, {1, 1, 1, 1}, 0},
      {5, 1, {31}, 0}, {1, 5, {1, 1, 1, 1, 1}, 0},
      {2, 2, {3, 3}, 1}, {3, 3, {7, 7, 7}, 3}, {3, 2, {7, 7}, 3}, {2, 3, {3, 3, 3}, 3},
      {2, 2, {3, 1}, 4}, {2, 2, {3, 2}, 4}, {2, 2, {1, 3}, 4}, {2, 2, {2, 3}, 4},                            // small corners
      {3, 3, {7, 1, 1}, 4}, {3, 3, {7, 4, 4}, 4}, {3, 3, {1, 1, 7}, 4}, {3, 3, {4, 4, 7}, 4},                // big ones
      {3, 2, {7, 2}, 5}, {3, 2, {2, 7}, 5}, {2, 3, {1, 3, 1}, 5}, {2, 3, {2, 3, 2}, 5},
      {3, 2, {6, 3}, 6}, {3, 2, {3, 6}, 6}, {2, 3, {1, 3, 2}, 6}, {2, 3, {2, 3, 1}, 6},
      {3, 2, {1, 7}, 1}, {3, 2, {4, 7}, 1}, {3, 2, {7, 1}, 1}, {3, 2, {7, 4}, 1},
      {2, 3, {3, 1, 1}, 2}, {2, 3, {3, 2, 2}, 2}, {2, 3, {1, 1, 3}, 2}, {2, 3, {2, 2, 3}, 2},
    };
    return S[k];
  }
  // The board on the left with the pieces beside it: one above the other, or in a row where
  // the screen is wide enough for that.
  static constexpr int C = (H - TOP - 4) / B, BX = 4, BY = TOP + (H - TOP - C * B) / 2;
  static constexpr int SIDE = BX + C * B + 6;
  static constexpr bool ACROSS = W - SIDE > 260;
  static constexpr int SW = ACROSS ? (W - SIDE) / 3 : W - SIDE, SH = ACROSS ? SW : (H - TOP) / 3;
  static constexpr int S = ((SW < SH ? SW : SH) - 8) / 5;              // a square of a piece waiting there
  static int slotX(int i) { return SIDE + (ACROSS ? i * SW : 0); }
  static int slotY(int i) { return TOP + (ACROSS ? 0 : i * SH); }

  void restart() override {
    memset(_c, 0, sizeof(_c));
    _bag = 0; _streak = _dry = 0; _held = -1; _sel = 0; _x = _y = B / 2;
    _putAt = _goneAt = _backAt = _noAt = _shout.at = 0; _glad = false;
    _keys = !GAME_TOUCH;
    deal();
  }
  void step(uint32_t) override {}                   // nothing here waits for nobody

  // -- what changes: the board, the piece in hand (with all it would clear), the row of pieces
  // waiting, and beside them the words and him.
  void board() { mark(BX - 3, BY - 3, BX + C * B + 3, BY + C * B + 3); }
  void hand() {
    if (_held < 0) return;
    const int k = _hand[_held];
    const Shape& s = shape(k);
    uint8_t rows = 0, cols = 0;
    if (can(k, _x, _y)) full(k, _x, _y, rows, cols);
    if (rows || cols) board();
    const int x = _x * C, y = _y * C, vx = (int)_gx.value(), vy = (int)_gy.value();
    mark(BX + min(x, vx) - 7, BY + min(y, vy) - 3, BX + max(x, vx) + s.w * C + 8, BY + max(y, vy) + s.h * C + 4);
  }
  void waiting(int i) { mark(slotX(i), slotY(i), slotX(i) + SW, slotY(i) + SH); }
  void waiting() { mark(slotX(0), slotY(0), slotX(2) + SW, slotY(2) + SH); }
  void words() { if (ACROSS) mark(SIDE + SW * 3 / 4 + 42, H - 62, W, H); }
  void him() { if (ACROSS) mark(SIDE + SW * 3 / 4 - 44, H - 82, SIDE + SW * 3 / 4 + 42, H); }
  void moving() override {
    hand();
    if (goes(_ran, 0, _goneAt, GONE_MS)) board();
    if (goes(_ran, 1, _shout.at, Shout::MS)) mark(BX + C * B / 2 - Shout::HALF, BY + C * B / 2 - Shout::UP, BX + C * B / 2 + Shout::HALF, BY + C * B / 2 + Shout::DOWN);
    if (goes(_ran, 2, _dealtAt, 200)) waiting();
    if (_glad && (int32_t)(millis() - _goneAt) >= 700) { _glad = false; him(); }
  }

  bool can(int k, int x, int y) const {
    const Shape& s = shape(k);
    if (x < 0 || y < 0 || x + s.w > B || y + s.h > B) return false;
    for (int j = 0; j < s.h; j++) for (int i = 0; i < s.w; i++) if ((s.r[j] >> i) & 1 && _c[(y + j) * B + x + i]) return false;
    return true;
  }
  bool fits(int k) const {
    if (k == NONE) return false;
    for (int i = 0; i < B * B; i++) if (can(k, i % B, i / B)) return true;
    return false;
  }
  bool stuck() const { return !fits(_hand[0]) && !fits(_hand[1]) && !fits(_hand[2]); }
  // The rows and columns that would be full with that piece there.
  void full(int k, int x, int y, uint8_t& rows, uint8_t& cols) const {
    const Shape& s = shape(k);
    rows = cols = 0xFF;
    for (int j = 0; j < B; j++) for (int i = 0; i < B; i++) {
      const bool mine = i >= x && i < x + s.w && j >= y && j < y + s.h && (s.r[j - y] >> (i - x)) & 1;
      if (!mine && !_c[j * B + i]) { rows &= ~(1 << j); cols &= ~(1 << i); }
    }
  }
  void deal() {
    for (uint8_t& h : _hand) h = fromBag(_bag, KINDS);
    _dealtAt = motion::stamp();
  }
  // Down it goes. ox, oy: how far from there it was let go (px), so it is seen to settle.
  void place(int slot, int x, int y, int ox, int oy) {
    const int k = _hand[slot];
    const Shape& s = shape(k);
    hand(); waiting(); words();                      // the others may have no place any more
    uint8_t rows, cols;
    full(k, x, y, rows, cols);
    _put = 0; _ox = ox; _oy = oy; _putAt = motion::stamp();
    for (int j = 0; j < s.h; j++) for (int i = 0; i < s.w; i++)
      if ((s.r[j] >> i) & 1) { const int c = (y + j) * B + x + i; _c[c] = s.ink + 1; _put |= 1ULL << c; _score++; }
    _hand[slot] = NONE;
    _held = -1;
    int lines = 0;
    for (int i = 0; i < B; i++) lines += ((rows >> i) & 1) + ((cols >> i) & 1);
    if (lines) {
      memcpy(_was, _c, sizeof(_was));
      _gone = 0; _goneX = x * 2 + s.w - 1; _goneY = y * 2 + s.h - 1; _goneAt = motion::stamp();
      board();
      if (motion::on() && !_glad) { _glad = true; him(); }
      bool left = false;
      for (int c = 0; c < B * B; c++) {
        if ((rows >> (c / B)) & 1 || (cols >> (c % B)) & 1) { _c[c] = 0; _gone |= 1ULL << c; }
        else left |= _c[c] != 0;
      }
      // 10, 30, 60, 100 for one to four at once, times the streak: it goes on as long as
      // something clears at least every third piece.
      _streak = min(_streak + 1, 99); _dry = 0;
      const int got = lines * (lines + 1) * 5 * _streak + (left ? 0 : 100);
      _score += got;
      char b[24];
      if (!left) snprintf(b, sizeof(b), "all clear! +%d", got);
      else if (_streak > 1) snprintf(b, sizeof(b), "+%d  streak %d", got, _streak);
      else snprintf(b, sizeof(b), "+%d", got);
      _shout.say(b);
    } else if (_streak && ++_dry >= 3) _streak = _dry = 0;
    if (_hand[0] == NONE && _hand[1] == NONE && _hand[2] == NONE) deal();
    if (stuck()) { over(); return; }
    if (!fits(_hand[_sel])) pick(1);
  }

  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    const Inks ink(t);
    g.fillRoundRect(BX - 3, BY - 3, C * B + 6, C * B + 6, 5, t.panel);
    g.drawRoundRect(BX - 3, BY - 3, C * B + 6, C * B + 6, 5, t.line);
    const uint16_t grid = mixColor(t.panel, t.line, 0.8f);
    for (int i = 1; i < B; i++) { g.drawFastVLine(BX + i * C, BY, C * B, grid); g.drawFastHLine(BX, BY + i * C, C * B, grid); }

    // The piece in hand, and where it would land.
    float px = 0, py = 0;
    int lx = 0, ly = 0;
    bool lands = false;
    uint8_t rows = 0, cols = 0;
    const int k = _held >= 0 ? _hand[_held] : NONE;
    if (k != NONE) {
      if (_byKeys) { lx = _x; ly = _y; px = BX + _gx.to(_x * C, 22); py = BY + _gy.to(_y * C, 22); lands = can(k, _x, _y); }
      else { hang(k, px, py); lands = landing(k, px, py, lx, ly); }
      if (lands) full(k, lx, ly, rows, cols);
    }
    // What lies there. What the piece would clear is lit up already.
    const float down = motion::easeOut(motion::phase(_putAt, 120));
    for (int c = 0; c < B * B; c++) {
      if (!_c[c]) continue;
      const bool mine = (_put >> c) & 1 && down < 1;
      if (!mine && !sees(g, BX + c % B * C, BY + c / B * C, BX + c % B * C + C, BY + c / B * C + C)) continue;
      const bool lit = (rows >> (c / B)) & 1 || (cols >> (c % B)) & 1;
      tile(g, ink, BX + c % B * C + 1 + (mine ? (int)lroundf(_ox * (1 - down)) : 0), BY + c / B * C + 1 + (mine ? (int)lroundf(_oy * (1 - down)) : 0), C - 1, _c[c] - 1, lit);
    }
    // What was cleared goes from the piece outwards, each square shrinking away.
    const float gp = motion::phase(_goneAt, GONE_MS);
    if (gp < 1) for (int c = 0; c < B * B; c++) {
      if (!((_gone >> c) & 1) || _c[c]) continue;
      const float far = (abs(c % B * 2 - _goneX) + abs(c / B * 2 - _goneY)) / 2.0f;
      const float q = (gp * GONE_MS - far * 24) / 170.0f;
      if (q >= 1) continue;
      const int cut = q <= 0 ? 0 : (int)lroundf(q * q * (C / 2 - 1));
      g.fillRoundRect(BX + c % B * C + 1 + cut, BY + c / B * C + 1 + cut, C - 1 - 2 * cut, C - 1 - 2 * cut, 4, mixColor(ink.lit[_was[c] - 1], t.white, q <= 0 ? 0.3f : 0.3f + 0.5f * q));
    }
    // The pieces waiting.
    const float in = motion::easeOut(motion::phase(_dealtAt, 200));
    for (int i = 0; i < 3; i++) {
      const int h = _hand[i];
      if (!sees(g, slotX(i), slotY(i), slotX(i) + SW, slotY(i) + SH)) continue;
      if (_keys && playing() && i == _sel) g.drawRoundRect(slotX(i) + 1, slotY(i) + 1, SW - 3, SH - 3, 6, _held == i ? t.greenDim : t.green);
      if (h == NONE || i == _held) continue;
      const int s = max(3, (int)lroundf(S * in));
      float x = slotX(i) + (SW - shape(h).w * s) / 2.0f, y = slotY(i) + (SH - shape(h).h * s) / 2.0f;
      if (i == _back) {                             // let go where it doesn't fit: home again
        const float b = motion::easeOut(motion::phase(_backAt, 160));
        x = _bx + (x - _bx) * b; y = _by + (y - _by) * b;
      }
      piece(g, t, ink, h, x, y, s, !fits(h));
    }
    if (ACROSS) beside(g, t);
    _shout.draw(g, t, BX + C * B / 2, BY + C * B / 2);
    if (k != NONE) {
      ClipIn clip(g, 0, TOP, W, H - TOP);           // not over the score
      const Shape& s = shape(k);
      const uint16_t mark = mixColor(t.panel, ink.face[s.ink], 0.45f);
      if (lands && !_byKeys) for (int j = 0; j < s.h; j++) for (int i = 0; i < s.w; i++)
        if ((s.r[j] >> i) & 1) g.fillRoundRect(BX + (lx + i) * C + 1, BY + (ly + j) * C + 1, C - 1, C - 1, 4, mark);
      float size = C;
      if (!_byKeys) {                               // it grows out of its place into the hand
        const float b = motion::easeOut(motion::phase(_grabAt, 120));
        size = S + (C - S) * b;
        const float x = slotX(_held) + (SW - s.w * S) / 2.0f, y = slotY(_held) + (SH - s.h * S) / 2.0f;
        px = x + (px - x) * b; py = y + (py - y) * b;
      } else px += 4 * sinf(motion::phase(_noAt, 220) * 12.566f);         // no room there: it shakes its head
      if (_byKeys) for (int j = 0; j < s.h; j++) for (int i = 0; i < s.w; i++)      // a rim, to tell it from what lies there
        if ((s.r[j] >> i) & 1) g.fillRoundRect((int)lroundf(px) + i * C - 1, (int)lroundf(py) + j * C - 1, C + 3, C + 3, 5, lands ? t.txt : t.red);
      piece(g, t, ink, k, px, py, (int)lroundf(size), _byKeys && !lands);
    }
  }

private:
  static constexpr uint16_t GONE_MS = 420;
  static void tile(Canvas& g, const Inks& ink, int x, int y, int s, int c, bool lit) {
    g.fillRoundRect(x, y, s, s, s > 14 ? 4 : 2, lit ? ink.lit[c] : ink.face[c]);
    if (s < 8) return;
    g.drawFastHLine(x + 3, y + 1, s - 6, lit ? TFT_WHITE : ink.lit[c]);
    g.drawFastHLine(x + 3, y + s - 2, s - 6, ink.shade[c]);
    if (s > 14) g.drawCircle(x + s / 2, y + s / 2, s / 5, lit ? ink.face[c] : ink.shade[c]);      // sawn logs, seen from the end
  }
  static void piece(Canvas& g, const Theme& t, const Inks& ink, int k, float x, float y, int s, bool faint) {
    const Shape& p = shape(k);
    for (int j = 0; j < p.h; j++) for (int i = 0; i < p.w; i++) {
      if (!((p.r[j] >> i) & 1)) continue;
      const int tx = (int)lroundf(x) + i * s + 1, ty = (int)lroundf(y) + j * s + 1;
      if (faint) g.fillRoundRect(tx, ty, s - 1, s - 1, s > 14 ? 4 : 2, mixColor(t.panel, ink.face[p.ink], 0.35f));
      else tile(g, ink, tx, ty, s - 1, p.ink, false);
    }
  }
  void beside(Canvas& g, const Theme& t) {          // the room under the pieces on a wide screen
    const int x = SIDE + SW * 3 / 4, y = H - 10;
    if (!sees(g, x - 44, H - 82, W, H)) return;
    SquatchPose pose;
    if (_glad) { pose.armsUp = 1; pose.happy = true; }
    drawSasquatch(g, t, x, y, 58, 0.8f, t.amber, pose);
    g.setFont(&fonts::Font2);
    g.setTextColor(t.dim, t.bg);
    char s[24];
    if (_streak > 1) { snprintf(s, sizeof(s), "streak %d", _streak); g.setTextColor(t.amber, t.bg); g.drawString(s, x + 44, y - 50); g.setTextColor(t.dim, t.bg); }
    g.drawString(_held < 0 ? "press: pick it up" : "press: place it", x + 44, y - 32);
    g.drawString(_held < 0 ? "wheel: another one" : "backspace: put it back", x + 44, y - 16);
  }

  bool begin() { if (!go()) return false; _held = -1; return true; }     // paused in the middle of a move: it is back in its place
  void putBack() {
    if (_held < 0) return;
    hand(); waiting(_held); words();
    if (!_byKeys) { hang(_hand[_held], _bx, _by); _back = _held; _backAt = motion::stamp(); }
    _held = -1;
  }

  // -- a finger. The piece hangs above it, so it is seen; less and less so towards the bottom
  // edge, where the finger has nowhere further down to go.
  void hang(int k, float& px, float& py) const {
    const float lift = 28.0f * constrain((H - 4 - _fy) / 80.0f, 0.0f, 1.0f);
    px = _fx - shape(k).w * C / 2.0f;
    py = max(_fy - lift - shape(k).h * C, BY - 6.0f);     // and never up out of sight
  }
  // The nearest place it fits that is less than a square away.
  bool landing(int k, float px, float py, int& x, int& y) const {
    const float gx = (px - BX) / C, gy = (py - BY) / C;
    const int nx = (int)lroundf(gx), ny = (int)lroundf(gy);
    float best = 0.95f;
    bool any = false;
    for (int j = ny - 1; j <= ny + 1; j++) for (int i = nx - 1; i <= nx + 1; i++) {
      const float d = (i - gx) * (i - gx) + (j - gy) * (j - gy);
      if (d < best && can(k, i, j)) { best = d; x = i; y = j; any = true; }
    }
    return any;
  }
  void letGo() {
    float px, py;
    int x, y;
    hang(_hand[_held], px, py);
    if (playing() && landing(_hand[_held], px, py, x, y)) place(_held, x, y, (int)px - BX - x * C, (int)py - BY - y * C);
    else putBack();
    dirty = true;
  }

  // -- keys, a ball, a wheel
  bool shown() { if (_keys) return true; dirty = _keys = true; return false; }     // on a touchscreen the first of them only shows where it is
  void pick(int d) {                                // the next one that has a place
    waiting(_sel);
    for (int n = 0; n < 3; n++) { _sel = (_sel + (d > 0 ? 1 : 2)) % 3; if (fits(_hand[_sel])) break; }
    waiting(_sel);
  }
  void take() {                                     // into the hand, at the nearest place to the last one
    if (!fits(_hand[_sel])) pick(1);
    const int k = _hand[_sel];
    int best = 1000;
    const int ax = _x, ay = _y;
    for (int i = 0; i < B * B; i++) {
      const int d = (i % B - ax) * (i % B - ax) + (i / B - ay) * (i / B - ay);
      if (d < best && can(k, i % B, i / B)) { best = d; _x = i % B; _y = i / B; }
    }
    _held = _sel; _byKeys = true; _noAt = 0;
    _gx.set(_x * C); _gy.set(_y * C);
    hand(); waiting(_held); words();
  }
  void swap() { if (!shown()) return; const bool had = _held >= 0; if (had) hand(); pick(1); if (had) take(); }
  void use() {
    if (!shown()) return;
    if (_held < 0) take();
    else if (can(_hand[_held], _x, _y)) place(_held, _x, _y, 0, 0);
    else { _noAt = motion::stamp(); hand(); }
  }
  void steer(int dx, int dy) {
    if (!shown() || !(dx || dy)) return;
    if (_held < 0) { pick(dx + dy ? dx + dy : dx); return; }
    const Shape& s = shape(_hand[_held]);
    hand();
    _x = constrain(_x + dx, 0, B - s.w); _y = constrain(_y + dy, 0, B - s.h);
    hand();
  }
  void wheel(int d) {
    if (!shown()) return;
    if (_held < 0) { pick(d); return; }
    int c = _y * B + _x;
    hand();
    for (int n = min(abs(d), 8); n; n--) do c = (c + (d > 0 ? 1 : B * B - 1)) % (B * B); while (!can(_hand[_held], c % B, c / B));
    _x = c % B; _y = c / B;
    hand();
  }

  // The board, the hand, what is left in the bag and the streak.
  struct Kept { uint64_t bag; uint8_t c[B * B], hand[3], streak, dry, spare[3]; };
  size_t save(uint8_t* out) override {
    Kept k = {_bag, {}, {_hand[0], _hand[1], _hand[2]}, (uint8_t)_streak, (uint8_t)_dry, {}};
    memcpy(k.c, _c, sizeof(_c));
    memcpy(out, &k, sizeof(k));
    return sizeof(k);
  }
  bool load(const uint8_t* in, size_t n) override {
    Kept k;
    if (n != sizeof(k)) return false;
    memcpy(&k, in, n);
    if (k.bag >> KINDS || k.streak > 99 || k.dry > 2) return false;
    for (uint8_t h : k.hand) if (h != NONE && h >= KINDS) return false;
    uint8_t rows = 0xFF, cols = 0xFF;
    for (int i = 0; i < B * B; i++) { if (k.c[i] > 7) return false; if (!k.c[i]) { rows &= ~(1 << (i / B)); cols &= ~(1 << (i % B)); } }
    if (rows || cols) return false;                 // a full one would have gone
    memcpy(_c, k.c, sizeof(_c)); memcpy(_hand, k.hand, sizeof(_hand));
    _bag = k.bag; _streak = k.streak; _dry = k.dry;
    _dealtAt = 0;
    if (stuck()) return false;                      // that game would have been over
    if (!fits(_hand[_sel])) pick(1);
    return true;
  }
  uint8_t _c[B * B] = {}, _was[B * B] = {}, _hand[3] = {NONE, NONE, NONE};     // 0 empty, else its colour + 1
  uint64_t _bag = 0, _put = 0, _gone = 0;
  int _streak = 0, _dry = 0, _held = -1, _sel = 0, _x = 4, _y = 4, _back = -1;
  int _ox = 0, _oy = 0, _goneX = 0, _goneY = 0, _fx = 0, _fy = 0;
  float _bx = 0, _by = 0;
  uint32_t _putAt = 0, _goneAt = 0, _dealtAt = 0, _grabAt = 0, _backAt = 0, _noAt = 0;
  bool _byKeys = false, _keys = !GAME_TOUCH, _glad = false;      // _glad: his arms are up
  uint8_t _ran = 0;
  motion::Glide _gx, _gy;
  Shout _shout;
};

// ---- Rockslide: boulders come down the shaft; a full layer crumbles away ------------------------
// T-Deck: drag to move and lower, tap to turn, flick down to drop; or roll, click, space.
// Arrows: up turns, enter drops. A wheel moves, its press turns, space drops.
class RocksGame : public GameView {
public:
  RocksGame() : GameView("Rockslide", "rocks", HOW) { restart(); takeUp(); }
  ~RocksGame() override { keep(); }
  void press() override { pressed(); if (go()) return; if (GAME_KEYS) drop(); else turn(); }
  void rotate(int d) override { if (!wobble(d) && !go()) for (int n = min(abs(d), NX); n; n--) move(d > 0 ? 1 : -1); }
  bool roll(int dx, int dy) {
    if (go()) return true;
    if (abs(dx) >= abs(dy)) { for (int n = min(abs(dx), NX); n; n--) move(dx > 0 ? 1 : -1); }
    else if (dy > 0) { for (int n = min(dy, 4); n; n--) lower(); }
    else if (GAME_KEYS || millis() - _turnedAt > 180) turn();        // one roll of a ball is several steps, but one turn
    return true;
  }
  void key(char c) override {
    if (newKey(c) || go()) return;
    if (c == ' ' || c == '\n') { drop(); return; }
    switch (dirOf(c)) { case 0: turn(); break; case 1: move(1); break; case 2: lower(); break; case 3: move(-1); break; }
  }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.y < TOP && e.type != TouchEvent::Drag && e.type != TouchEvent::Swipe) return false;
    if (e.type == TouchEvent::Down) { _ax = _ay = 0; _downAt = millis(); _mine = _count; return true; }
    if (e.type == TouchEvent::Tap) { if (!newTap(e) && !go() && _mine == _count) turn(); return true; }
    if (!playing() || _mine != _count) return true;     // the piece this finger had has landed: the next one isn't its
    if (e.type == TouchEvent::Swipe) { if (e.dir == 'D' && millis() - _downAt < 320) drop(); return true; }
    if (e.type != TouchEvent::Drag) return true;
    _ax += e.dx; _ay += e.dy;
    const int far = C + 1;                              // about as far as the piece goes
    while (_mine == _count && (abs(_ax) >= far || _ay >= far)) {
      if (abs(_ax) >= abs(_ay)) { move(_ax > 0 ? 1 : -1); _ax += _ax > 0 ? -far : far; _ay = 0; }
      else { if (fits(_kind, _rot, _x, _y + 1)) lower(); _ay -= far; _ax = 0; }
    }
    if (_ay < 0) _ay = 0;                               // back up means nothing, and isn't owed
    return true;
  }
  bool swipeBack() override { return !playing(); }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "drag, tap to turn, flick to drop" : GAME_WHEEL ? "wheel moves, press turns, space drops" : "up turns, enter drops";
  static constexpr int NX = 9, NY = 16, C = (H - TOP - 4) / NY, WX = (W - NX * C) / 2, WY = H - 2 - NY * C;
  static constexpr int LAYERS = 8;                      // layers a level
  enum : uint8_t { INK = 7, UP = 8, RIGHT = 16, DOWN = 32, LEFT = 64 };        // a square: its colour + 1, and where its boulder goes on
  struct Four { int8_t x[4], y[4]; };

  // The four squares of a kind turned r quarters, in its own box.
  static Four cells(int k, int r) {
    static const uint8_t BOX[7] = {4, 2, 3, 3, 3, 3, 3};
    static const uint16_t MAP[7] = {0x0F0, 0x0F, 0x3A, 0x1E, 0x33, 0x39, 0x3C};
    const int n = BOX[k];
    Four f = {};
    for (int i = 0, m = 0; i < n * n; i++) {
      if (!((MAP[k] >> i) & 1)) continue;
      int x = i % n, y = i / n;
      for (int q = r & 3; q; q--) { const int w = x; x = n - 1 - y; y = w; }
      f.x[m] = x; f.y[m++] = y;
    }
    return f;
  }
  static uint8_t links(const Four& f, int i) {
    uint8_t l = 0;
    for (int j = 0; j < 4; j++) {
      const int dx = f.x[j] - f.x[i], dy = f.y[j] - f.y[i];
      if (!dx && dy == -1) l |= UP; else if (!dx && dy == 1) l |= DOWN; else if (!dy && dx == 1) l |= RIGHT; else if (!dy && dx == -1) l |= LEFT;
    }
    return l;
  }
  bool fits(int k, int r, int x, int y) const {
    const Four f = cells(k, r);
    for (int i = 0; i < 4; i++) {
      const int cx = x + f.x[i], cy = y + f.y[i];
      if (cx < 0 || cx >= NX || cy < 0 || cy >= NY || _c[cy][cx]) return false;
    }
    return true;
  }
  int level() const { return 1 + _layers / LAYERS; }
  uint32_t pace() const {                               // ms a square: a tenth quicker each level, and never a blur
    float p = 850;
    for (int l = min(level(), 20); l > 1; l--) p *= 0.9f;
    return max(130, (int)p);
  }

  void restart() override {
    memset(_c, 0, sizeof(_c));
    _bag = 0; _layers = 0; _clearAt = _trailAt = _shout.at = 0; _cheerAt = 0;
    memset(_fell, 0, sizeof(_fell)); _nGone = 0;
    _next = fromBag(_bag, 7);
    spawn();
  }
  void spawn() {                                        // the next one, at the top; no room for it and that was that
    _kind = _next; _next = fromBag(_bag, 7);
    _rot = 0; _y = _kind ? 0 : -1; _x = (NX - (_kind == 0 ? 4 : _kind == 1 ? 2 : 3)) / 2;
    _since = _rest = 0; _moves = 0; _low = _y; _count++;
    _gx.set(_x * C); _gy.set(_y * C);
    if (!fits(_kind, _rot, _x, _y)) over();
  }
  // -- what changes: a boulder between where it is drawn and where it is, its shadow, the
  // shaft, and what stands beside it.
  void cellsAt(int x0, int y0, int x1, int y1) {        // the piece there and there, in px from the shaft's corner
    const Four f = cells(_kind, _rot);
    int l = 9, r = 0, u = 9, d = 0;
    for (int i = 0; i < 4; i++) { l = min(l, (int)f.x[i]); r = max(r, (int)f.x[i]); u = min(u, (int)f.y[i]); d = max(d, (int)f.y[i]); }
    mark(max(WX, WX + x0 + l * C), max(TOP, WY + y0 + u * C), min(WX + NX * C, WX + x1 + (r + 1) * C), min(H - 2, WY + y1 + (d + 1) * C));
  }
  void piece() {
    const int x = _x * C, y = _y * C, vx = (int)floorf(_gx.value()), vy = (int)floorf(_gy.value());     // over the shaft's edge it is less than none
    cellsAt(min(x, vx), min(y, vy), max(x, vx) + 1, max(y, vy) + 1);
  }
  void piece2() { piece(); const int to = floorY() * C; cellsAt(_x * C, to, _x * C, to); }      // and its shadow
  void trail() { mark(WX + _tx * C, max(TOP, WY + _ty * C), WX + (_tx + 4) * C, min(H - 2, WY + (_tTo + 4) * C)); }
  void shaft() { mark(WX, TOP, WX + NX * C, H - 2); }
  void coming() { const int rx = W - (WX - 8) / 2; mark(rx - 32, TOP + 24, rx + 32, TOP + 24 + 4 * C); }
  void him() { const int rx = W - (WX - 8) / 2; mark(rx - 44, TOP + 24 + 4 * C, rx + 44, H); }
  void moving() override {
    piece();
    if (goes(_ran, 0, _clearAt, CLEAR_MS)) shaft();
    if (goes(_ran, 1, _trailAt, 200)) trail();
    if (goes(_ran, 2, _shout.at, Shout::MS)) mark(W / 2 - Shout::HALF, TOP + (H - TOP) / 2 - 20 - Shout::UP, W / 2 + Shout::HALF, TOP + (H - TOP) / 2 - 20 + Shout::DOWN);
  }
  void step(uint32_t ms) override {
    if (_cheerAt && (int32_t)(millis() - _cheerAt) > 900) { _cheerAt = 0; him(); }
    if (motion::phase(_clearAt, CLEAR_MS) < 1) return;  // the layers are still coming down
    if (!fits(_kind, _rot, _x, _y + 1)) {               // it lies on something: a moment to push it about yet
      _since = 0;
      if ((_rest += ms) >= REST_MS) land();
      return;
    }
    if ((_since += ms) < pace()) return;
    _since = min(_since - pace(), (uint32_t)33);        // what is over counts for the next step, or the pace limps
    fall();
  }
  void fall() { piece(); _y++; piece(); if (_y > _low) { _low = _y; _moves = 0; _rest = 0; } }
  // Moved or turned, it may lie a little longer; not for ever.
  void stirred() { if (_moves < 12) { _moves++; _rest = 0; } piece2(); }
  void move(int d) { if (playing() && fits(_kind, _rot, _x + d, _y)) { piece2(); _x += d; stirred(); } }
  void lower() {
    if (!playing()) return;
    if (fits(_kind, _rot, _x, _y + 1)) { fall(); _since = 0; } else _rest += REST_MS / 2;       // down while it lies: settled sooner
  }
  void turn() {
    if (!playing()) return;
    _turnedAt = millis();
    // Against a wall, the floor or another boulder it steps aside if there is room there.
    static const int8_t TRY[][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, -1}, {-1, -1}, {2, 0}, {-2, 0}, {0, -2}};
    for (const auto& s : TRY) if (fits(_kind, _rot + 1, _x + s[0], _y + s[1])) { piece2(); _rot = (_rot + 1) & 3; _x += s[0]; _y += s[1]; stirred(); return; }
  }
  int floorY() const { int y = _y; while (fits(_kind, _rot, _x, y + 1)) y++; return y; }
  void drop() {
    if (!playing()) return;
    const int to = floorY();
    piece2();
    if (_ran >> 1 & 1) trail();                         // the last one's, still in the picture
    if (to - _y > 1) { _trailAt = motion::stamp(); _trail = cells(_kind, _rot); _tx = _x; _ty = _y; _tTo = to; _tInk = _kind; }
    _score += (to - _y) / 2;
    _y = to;
    land();
  }
  void land() {
    const Four f = cells(_kind, _rot);
    piece();
    for (int i = 0; i < 4; i++) _c[_y + f.y[i]][_x + f.x[i]] = (_kind + 1) | links(f, i);
    _score++;
    clear();
    spawn();
    piece2(); coming();
  }
  void clear() {
    bool full[NY];
    int n = 0;
    for (int y = 0; y < NY; y++) {
      full[y] = true;
      for (int x = 0; x < NX; x++) full[y] &= _c[y][x] != 0;
      if (!full[y]) continue;
      memcpy(_gone[n], _c[y], NX); _goneY[n++] = y;     // four at the very most: no boulder is taller
      for (int x = 0; x < NX; x++) {                    // what is left of a boulder is one of its own
        if (y) _c[y - 1][x] &= ~DOWN;
        if (y < NY - 1) _c[y + 1][x] &= ~UP;
      }
    }
    int to = NY - 1;
    uint8_t fell[NY] = {};
    for (int y = NY - 1; y >= 0; y--) {
      if (full[y]) continue;
      if (to != y) memcpy(_c[to], _c[y], NX);
      fell[to] = to - y;
      to--;
    }
    while (to >= 0) memset(_c[to--], 0, NX);
    if (!n) return;
    static const uint8_t WORTH[5] = {0, 10, 30, 60, 100};
    const int was = level(), got = WORTH[n] * was;
    memcpy(_fell, fell, sizeof(_fell)); _nGone = n; _clearAt = motion::stamp(); _cheerAt = millis() | 1;
    _score += got; _layers += n;
    shaft(); him();
    mark((WX - 8) / 2 - 60, TOP + 20, (WX - 8) / 2 + 60, TOP + 98);
    char b[24];
    if (level() != was) snprintf(b, sizeof(b), "level %d", level()); else snprintf(b, sizeof(b), "+%d", got);
    _shout.say(b);
  }

  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    const Inks ink(t);
    const uint16_t well = mixColor(t.bg, t.panel, 0.6f);
    g.fillRect(WX, TOP, NX * C, H - TOP, well);
    for (int x = 1; x < NX; x++) g.drawFastVLine(WX + x * C - 1, WY, NY * C, mixColor(well, t.line, 0.25f));
    // The shaft: rough walls and a floor.
    for (int i = 0, y = TOP; y < H; i++, y += 11) {
      const int l = 4 + (i * 7) % 4, r = 4 + (i * 5 + 2) % 4;
      g.fillRoundRect(WX - 1 - l, y, l, 10, 2, t.line); g.fillRoundRect(WX + NX * C, y, r, 10, 2, t.line);
    }
    g.drawFastHLine(WX, H - 2, NX * C, t.line); g.drawFastHLine(WX, H - 1, NX * C, t.line);

    const float p = motion::phase(_clearAt, CLEAR_MS);
    const float q = constrain((p - 0.45f) / 0.55f, 0.0f, 1.0f), sunk = 1 - q * q;      // first the layer crumbles, then what lay on it comes down
    {
    ClipIn clip(g, WX, TOP, NX * C, H - TOP - 2);
    for (int y = 0; y < NY; y++) for (int x = 0; x < NX; x++)
      if (_c[y][x] && (p < 1 || sees(g, WX + x * C, WY + y * C, WX + x * C + C, WY + y * C + C))) stone(g, ink, WX + x * C, WY + y * C - (p < 1 ? (int)lroundf(_fell[y] * C * sunk) : 0), _c[y][x], well);
    if (p < 1) for (int k = 0; k < _nGone; k++) for (int x = 0; x < NX; x++) {
      const int h = (x * 7 + k * 5) % 9;                // each its own way down
      const float a = p * 1.5f - h * 0.05f;
      if (a >= 1) continue;
      const float b = a > 0 ? a : 0;
      const int s = (int)lroundf((C - 1) * (1 - 0.75f * b));
      g.fillRoundRect(WX + x * C + (C - s) / 2 + (int)((h - 4) * 2 * b), WY + _goneY[k] * C + (C - s) / 2 + (int)(b * b * C * 2.5f), s, s, 2,
                      mixColor(ink.lit[(_gone[k][x] & INK) - 1], t.white, b < 0.2f ? 0.5f : 0.1f));
    }
    // Dropped: where it came down, for a moment.
    const float d = motion::phase(_trailAt, 200);
    if (d < 1) for (int i = 0; i < 4; i++) {
      if (links(_trail, i) & UP) continue;
      const int x = WX + (_tx + _trail.x[i]) * C, y0 = WY + (_ty + _trail.y[i]) * C, y1 = WY + (_tTo + _trail.y[i]) * C;
      for (int s = 0; s < 4; s++) g.fillRect(x + 2, y0 + (y1 - y0) * s / 4, C - 5, (y1 - y0) / 4 + 1, mixColor(well, ink.face[_tInk], (1 - d) * 0.12f * (s + 1)));
    }
    if (!ended()) {
      const Four f = cells(_kind, _rot);
      const int to = floorY();
      if (p >= 1 && to != _y) for (int i = 0; i < 4; i++) shadow(g, WX + (_x + f.x[i]) * C, WY + (to + f.y[i]) * C, links(f, i), mixColor(well, ink.face[_kind], 0.2f), mixColor(well, ink.face[_kind], 0.65f));
      const int px = WX + (int)lroundf(_gx.to(_x * C, 20)), py = WY + (int)lroundf(_gy.to(_y * C, 24));
      for (int i = 0; i < 4; i++) stone(g, ink, px + f.x[i] * C, py + f.y[i] * C, (_kind + 1) | links(f, i), well);
    }
    }
    beside(g, t, ink);
    _shout.draw(g, t, W / 2, TOP + (H - TOP) / 2 - 20);
  }

private:
  static constexpr uint16_t CLEAR_MS = 420, REST_MS = 500;
  // One square of a boulder: joined to its neighbours, cut at the corners it has to itself.
  static void stone(Canvas& g, const Inks& ink, int x, int y, uint8_t c, uint16_t under) {
    const int k = (c & INK) - 1, w = C - (c & RIGHT ? 0 : 1), h = C - (c & DOWN ? 0 : 1), r = x + w - 1, b = y + h - 1;
    g.fillRect(x, y, w, h, ink.face[k]);
    if (!(c & UP)) g.drawFastHLine(x, y, w, ink.lit[k]);
    if (!(c & LEFT)) g.drawFastVLine(x, y, h, ink.lit[k]);
    if (!(c & DOWN)) g.drawFastHLine(x, b, w, ink.shade[k]);
    if (!(c & RIGHT)) g.drawFastVLine(r, y, h, ink.shade[k]);
    auto corner = [&](int cx, int cy, int dx, int dy) { g.drawPixel(cx, cy, under); g.drawPixel(cx + dx, cy, under); g.drawPixel(cx, cy + dy, under); };
    if (!(c & (UP | LEFT))) corner(x, y, 1, 1);
    if (!(c & (UP | RIGHT))) corner(r, y, -1, 1);
    if (!(c & (DOWN | LEFT))) corner(x, b, 1, -1);
    if (!(c & (DOWN | RIGHT))) corner(r, b, -1, -1);
    g.drawFastHLine(x + 3, y + C / 2 + (k & 1), 3, ink.shade[k]);       // a crack, a fleck
    g.drawPixel(x + 7 - (k & 1), y + 4, ink.lit[k]);
  }
  static void shadow(Canvas& g, int x, int y, uint8_t l, uint16_t in, uint16_t rim) {
    const int w = C - (l & RIGHT ? 0 : 1), h = C - (l & DOWN ? 0 : 1);
    g.fillRect(x, y, w, h, in);
    if (!(l & UP)) g.drawFastHLine(x, y, w, rim);
    if (!(l & DOWN)) g.drawFastHLine(x, y + h - 1, w, rim);
    if (!(l & LEFT)) g.drawFastVLine(x, y, h, rim);
    if (!(l & RIGHT)) g.drawFastVLine(x + w - 1, y, h, rim);
  }
  // The next one on the right; how far down on the left, and him, who likes it when they crumble.
  void beside(Canvas& g, const Theme& t, const Inks& ink) {
    const int lx = (WX - 8) / 2, rx = W - lx;
    char s[16];
    if (!sees(g, 0, TOP, lx + 62, H) && !sees(g, rx - 46, TOP, W, H)) return;
    g.setTextDatum(textdatum_t::top_center);
    g.setFont(&fonts::Font2); g.setTextColor(t.dim, t.bg);
    g.drawString("next", rx, TOP + 6);
    g.drawString("level", lx, TOP + 6);
    g.drawString("layers", lx, TOP + 54);
    g.setFont(&fonts::Font4); g.setTextColor(t.txt, t.bg);
    snprintf(s, sizeof(s), "%d", level()); g.drawString(s, lx, TOP + 22);
    snprintf(s, sizeof(s), "%d", _layers); g.drawString(s, lx, TOP + 70);
    g.setTextDatum(textdatum_t::top_left);
    const int bw = 5 * C, bh = 4 * C, by = TOP + 24;
    g.fillRoundRect(rx - bw / 2 - 2, by, bw + 4, bh, 6, t.panel);
    const Four f = cells(_next, 0);
    int x1 = 0, y0 = 9, y1 = 0;
    for (int i = 0; i < 4; i++) { x1 = max(x1, (int)f.x[i]); y0 = min(y0, (int)f.y[i]); y1 = max(y1, (int)f.y[i]); }
    for (int i = 0; i < 4; i++)
      stone(g, ink, rx - (x1 + 1) * C / 2 + f.x[i] * C, by + (bh - (y1 - y0 + 1) * C) / 2 + (f.y[i] - y0) * C, (_next + 1) | links(f, i), t.panel);
    SquatchPose pose;
    if (_cheerAt) { pose.armsUp = 1; pose.happy = true; }
    if (sees(g, rx - 46, TOP + 24 + 4 * C, W, H)) drawSasquatch(g, t, rx, H - 8, 58, 0.8f, t.amber, pose);
  }

  // The size of the shaft, the piece on its way and the next, the bag, the layers, and every square.
  struct Kept { uint8_t nx, ny, kind, rot; int8_t x, y; uint8_t next, bag; uint32_t layers; uint8_t c[NY][NX]; };
  static_assert(sizeof(Kept) <= SAVE_MAX, "the whole shaft must fit");
  size_t save(uint8_t* out) override {
    Kept k;
    memset(&k, 0, sizeof(k));                           // the bytes between them too: the same game, the same save
    k.nx = NX; k.ny = NY; k.kind = _kind; k.rot = _rot; k.x = _x; k.y = _y; k.next = _next; k.bag = (uint8_t)_bag; k.layers = _layers;
    memcpy(k.c, _c, sizeof(_c));
    memcpy(out, &k, sizeof(k));
    return sizeof(k);
  }
  bool load(const uint8_t* in, size_t n) override {
    Kept k;
    if (n != sizeof(k)) return false;
    memcpy(&k, in, n);
    if (k.nx != NX || k.ny != NY || k.kind > 6 || k.rot > 3 || k.next > 6 || k.bag > 127 || k.layers > 1000000) return false;
    for (int y = 0; y < NY; y++) {
      bool all = true;
      for (int x = 0; x < NX; x++) {
        const uint8_t c = k.c[y][x];
        all &= c != 0;
        if (!c) continue;
        if (!(c & INK) || c & 0x80) return false;
        // Where it says it goes on, it must, and in the same colour.
        const uint8_t r = x < NX - 1 ? k.c[y][x + 1] : 0, d = y < NY - 1 ? k.c[y + 1][x] : 0;
        if (((c & RIGHT) != 0) != ((r & LEFT) != 0) || ((c & DOWN) != 0) != ((d & UP) != 0)) return false;
        if ((c & RIGHT && (r ^ c) & INK) || (c & DOWN && (d ^ c) & INK) || (!x && c & LEFT) || (!y && c & UP)) return false;
      }
      if (all) return false;
    }
    memcpy(_c, k.c, sizeof(_c));
    if (!fits(k.kind, k.rot, k.x, k.y)) return false;
    _kind = k.kind; _rot = k.rot; _x = k.x; _y = _low = k.y; _next = k.next; _bag = k.bag; _layers = k.layers;
    _since = _rest = 0; _moves = 0;
    _gx.set(_x * C); _gy.set(_y * C);
    return true;
  }
  uint8_t _c[NY][NX] = {}, _gone[4][NX] = {}, _fell[NY] = {};
  int _goneY[4] = {}, _nGone = 0;
  uint64_t _bag = 0;
  int _kind = 0, _next = 0, _rot = 0, _x = 0, _y = 0, _low = 0, _moves = 0, _layers = 0;
  int _tx = 0, _ty = 0, _tTo = 0, _tInk = 0, _ax = 0, _ay = 0;
  Four _trail = {};
  uint8_t _ran = 0;
  uint32_t _since = 0, _rest = 0, _count = 0, _mine = 0, _downAt = 0, _turnedAt = 0, _clearAt = 0, _trailAt = 0, _cheerAt = 0;
  motion::Glide _gx, _gy;
  Shout _shout;
};

}  // namespace

void openGames() {
  auto* m = new MenuView("Games");
  m->action("Sasquatch Run", [] { nav.push(new RunGame()); });
  m->action("Snake", [] { nav.push(new SnakeGame()); });
  m->action("2048", [] { nav.push(new G2048()); });
  m->action("Squatch Blocks", [] { nav.push(new BlocksGame()); });
  m->action("Rockslide", [] { nav.push(new RocksGame()); });
  nav.push(m);
}
