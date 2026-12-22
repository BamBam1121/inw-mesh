// Games (Tools > games). Nothing here touches the mesh: messages still arrive, sound and
// show their banner while one is open. A game stops by itself when the screen dims or
// another page covers it, and goes on at the next key.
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
int rnd(int n) { return (int)(esp_random() % (uint32_t)n); }

constexpr int TOP = L::BODY_Y, W = L::W, H = L::H;

class GameView : public View {
public:
  GameView(const char* title, const char* key, const char* how) : _title(title), _key(key), _how(how), _best(bestOf(key)) {}
  ~GameView() override { finish(); }
  bool wantsAllKeys() override { return true; }
  bool flows() override { return false; }            // the game has the screen, and the time
#if BOARD_HAS_TOUCH
  bool coasts() override { return false; }
#endif
  void tick() override {
    const uint32_t now = millis();
    const uint32_t dt = now - _last;
    if (dt < 33) return;                            // no faster than the screen is sent
    _last = now;
    if (_state != PLAY) return;
    if (dimmer.asleep() || dimmer.dimmed()) { _state = PAUSED; dirty = true; return; }
    if (step(min<uint32_t>(dt, 100))) dirty = true;
  }
  void resume() override { if (_state == PLAY) _state = PAUSED; dirty = true; }
  void draw(Canvas& g) override {
    char s[32];
    snprintf(s, sizeof(s), "%lu   best %lu", (unsigned long)_score, (unsigned long)max(_best, _score));
    drawHeader(g, _title, s);
    paint(g);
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
    g.drawString(_state == READY ? _how : AGAIN, W / 2, y + 38);
    g.setTextDatum(textdatum_t::top_left);
  }

protected:
  enum State : uint8_t { READY, PLAY, PAUSED, OVER };
  virtual void restart() = 0;
  virtual bool step(uint32_t ms) = 0;               // true: something moved
  virtual void paint(Canvas& g) = 0;
  // An input: starts, or goes on, when it isn't running, and is then used up.
  bool go() {
    if (_state == PLAY) return false;
    if (millis() - _endedAt < 500 && _state == OVER) return true;   // the key still being hammered at the end
    if (_state != PAUSED) { finish(); _score = 0; _record = false; restart(); }
    _state = PLAY; _last = millis(); dirty = true;
    return true;
  }
  void over() { _state = OVER; _endedAt = millis(); _record = _score > _best; finish(); dirty = true; }
  bool playing() const { return _state == PLAY; }
  static int dirOf(char c) {                        // 0 up, 1 right, 2 down, 3 left
    switch (c | 0x20) { case 'w': return 0; case 'd': return 1; case 's': return 2; case 'a': return 3; }
    return -1;
  }
  uint32_t _score = 0;

private:
  static constexpr const char* AGAIN = GAME_TOUCH ? "tap to play" : "press to play";
  void finish() { if (_score > _best) { _best = _score; keepBest(_key, _best); } }
  const char *_title, *_key, *_how;
  uint32_t _best, _last = 0, _endedAt = 0;
  State _state = READY;
  bool _record = false;
};

// ---- Sasquatch Run: he runs, you jump him over logs and rocks --------------------------
class RunGame : public GameView {
public:
  RunGame() : GameView("Sasquatch Run", "run", HOW) { restart(); }
  void press() override { jump(); }
  void rotate(int d) override { if (d) jump(); }
  void key(char c) override { jump(); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.type != TouchEvent::Down || e.y < TOP) return false;
    jump();
    return true;
  }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "tap to jump the logs" : "press to jump the logs";
  static constexpr int GROUND = H - 22, TALL = 58, MX = 54;
  void restart() override {
    _y = _v = 0; _dist = 0; _phase = 0;
    for (auto& o : _o) o.w = 0;
    _next = W * 0.9f;
  }
  bool step(uint32_t ms) override {
    const float s = ms / 1000.0f;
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
      if (o.x < MX + 9 && o.x + o.w > MX - 9 && _y < o.h - 4) { over(); return true; }
    }
    if ((_next -= dx) <= 0) {
      for (auto& o : _o) if (!o.w) { o.rock = rnd(3) == 0; o.w = o.rock ? 16 : 22 + rnd(3) * 8; o.h = o.rock ? 24 : 15; o.x = W; break; }
      _next = speed * (0.95f + rnd(90) / 100.0f);              // always room to land and jump again
    }
    return true;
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
  void jump() { if (go()) return; if (_y <= 0) _v = 345; }
  struct Thing { float x; int w = 0, h = 0; bool rock = false; } _o[4];
  float _y = 0, _v = 0, _dist = 0, _phase = 0, _next = 0;
};

// ---- Snake -----------------------------------------------------------------------------
class SnakeGame : public GameView {
public:
  SnakeGame() : GameView("Snake", "snake", HOW) { restart(); }
  void press() override { go(); }
  void rotate(int d) override { if (!go() && d) turn((_want + (d > 0 ? 1 : 3)) & 3); }   // a wheel steers left and right
  bool roll(int dx, int dy) {
    if (!go()) turn(abs(dx) > abs(dy) ? (dx > 0 ? 1 : 3) : (dy > 0 ? 2 : 0));
    return true;
  }
  void key(char c) override { if (go()) return; const int d = dirOf(c); if (d >= 0) turn(d); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.y < TOP && e.type != TouchEvent::Drag) return false;
    if (e.type == TouchEvent::Tap) { go(); return true; }
    if (e.type == TouchEvent::Down) { _ax = _ay = 0; return true; }
    if (e.type != TouchEvent::Drag || !playing()) return true;
    _ax += e.dx; _ay += e.dy;                       // turns as soon as the finger has gone far enough, not when it lifts
    if (abs(_ax) < 18 && abs(_ay) < 18) return true;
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
    _len = 4; _head = 3; _dir = _want = 1; _since = 0;
    for (int i = 0; i < 4; i++) { _b[i] = (NY / 2) * NX + 3 + i; _on[_b[i]] = true; }
    feed();
  }
  bool step(uint32_t ms) override {
    const uint32_t pace = max(85, 190 - (int)_len * 2);
    if ((_since += ms) < pace) return false;
    _since = 0;
    _dir = _want;
    const int c = _b[_head];
    int x = c % NX, y = c / NX;
    if (_dir == 0) y--; else if (_dir == 1) x++; else if (_dir == 2) y++; else x--;
    if (x < 0 || y < 0 || x >= NX || y >= NY) { over(); return true; }
    const int to = y * NX + x;
    const bool ate = to == _food;
    if (!ate) _on[_b[(_head + N - _len + 1) % N]] = false;      // the tail moves off first, so following it is fine
    if (_on[to]) { over(); return true; }
    _head = (_head + 1) % N;
    _b[_head] = to; _on[to] = true;
    if (ate) { _len++; _score++; if (_len >= N) { over(); return true; } feed(); }
    return true;
  }
  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    g.drawRect(X0 - 2, Y0 - 2, NX * C + 4, NY * C + 4, t.line);
    for (int i = 0; i < _len; i++) {
      const int c = _b[(_head + N - i) % N];
      g.fillRoundRect(X0 + (c % NX) * C + 1, Y0 + (c / NX) * C + 1, C - 2, C - 2, 3, i ? t.greenDim : t.green);
    }
    g.fillCircle(X0 + (_food % NX) * C + C / 2, Y0 + (_food / NX) * C + C / 2, C / 2 - 2, t.amber);
  }

private:
  void turn(int d) { if (((d + 2) & 3) != _dir) _want = d; }     // never straight back on itself
  void feed() { do _food = rnd(N); while (_on[_food]); }
  uint16_t _b[N];
  bool _on[N];
  int _len = 0, _head = 0, _dir = 1, _want = 1, _food = 0, _ax = 0, _ay = 0;
  uint32_t _since = 0;
};

// ---- 2048 ------------------------------------------------------------------------------
class G2048 : public GameView {
public:
  G2048() : GameView("2048", "2048", HOW) { restart(); }
  void press() override { if (!go() && GAME_WHEEL) slide(_pick); }
  void rotate(int d) override { if (!go() && d) { _pick = (_pick + (d > 0 ? 1 : 3)) & 3; dirty = true; } }   // a wheel picks a way, a press slides
  bool roll(int dx, int dy) { if (!go()) slide(abs(dx) > abs(dy) ? (dx > 0 ? 1 : 3) : (dy > 0 ? 2 : 0)); return true; }
  void key(char c) override { if (go()) return; const int d = dirOf(c); if (d >= 0) slide(d); }
#if BOARD_HAS_TOUCH
  bool touch(const TouchEvent& e) override {
    if (e.y < TOP && e.type != TouchEvent::Drag) return false;
    if (e.type == TouchEvent::Tap) { go(); return true; }
    if (e.type == TouchEvent::Down) { _ax = _ay = 0; _slid = false; return true; }
    if (e.type != TouchEvent::Drag || !playing() || _slid) return true;
    _ax += e.dx; _ay += e.dy;
    if (abs(_ax) < 26 && abs(_ay) < 26) return true;
    slide(abs(_ax) > abs(_ay) ? (_ax > 0 ? 1 : 3) : (_ay > 0 ? 2 : 0));
    _slid = true;                                   // one slide a swipe
    return true;
  }
  bool swipeBack() override { return !playing(); }
#endif

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "swipe or roll to slide" : GAME_WHEEL ? "wheel picks a way, press slides" : "arrows to slide";
  static constexpr int C = (H - TOP - 8) / 4, X0 = (W - C * 4) / 2, Y0 = TOP + 4;
  void restart() override { memset(_c, 0, sizeof(_c)); drop(); drop(); }
  bool step(uint32_t) override { return false; }
  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    g.setTextDatum(textdatum_t::middle_center);
    for (int i = 0; i < 16; i++) {
      const int x = X0 + (i % 4) * C, y = Y0 + (i / 4) * C, v = _c[i];
      const uint16_t bg = !v ? t.panel : v < 3 ? t.greenDim : v < 6 ? t.blue : v < 9 ? t.green : t.amber;
      g.fillRoundRect(x + 2, y + 2, C - 4, C - 4, 5, bg);
      if (!v) continue;
      char s[8];
      snprintf(s, sizeof(s), "%lu", 1UL << v);
      g.setFont(v < 10 ? (const lgfx::IFont*)&fonts::Font4 : (const lgfx::IFont*)&fonts::Font2);
      // Black or white, whichever the theme's colour shows better.
      const int lum = ((bg >> 11) & 31) * 2 * 3 + ((bg >> 5) & 63) * 6 + (bg & 31) * 2;
      g.setTextColor(lum > 330 ? TFT_BLACK : TFT_WHITE);
      g.drawString(s, x + C / 2, y + C / 2 + 1);
    }
    g.setTextDatum(textdatum_t::top_left);
    if (!GAME_WHEEL) return;
    const int cx = X0 + 4 * C + 44, cy = Y0 + 2 * C;      // which way a press slides
    static const int8_t DX[4] = {0, 1, 0, -1}, DY[4] = {-1, 0, 1, 0};
    for (int d = 0; d < 4; d++) {
      const int x = cx + DX[d] * 16, y = cy + DY[d] * 16;
      g.fillTriangle(x + DX[d] * 11, y + DY[d] * 11, x - DY[d] * 9, y - DX[d] * 9, x + DY[d] * 9, y + DX[d] * 9, d == _pick ? t.green : t.line);
    }
  }

private:
  void drop() {
    int n = 0;
    for (uint8_t v : _c) n += !v;
    if (!n) return;
    n = rnd(n);
    for (uint8_t& v : _c) if (!v && !n--) { v = rnd(10) ? 1 : 2; return; }
  }
  // Cell k (0 = the edge slid to) of line i, for a slide in direction d.
  static int at(int d, int i, int k) { return d == 0 ? k * 4 + i : d == 2 ? (3 - k) * 4 + i : d == 3 ? i * 4 + k : i * 4 + 3 - k; }
  void slide(int d) {
    bool moved = false;
    for (int i = 0; i < 4; i++) {
      uint8_t out[4] = {};
      int n = 0;
      bool joined = false;
      for (int k = 0; k < 4; k++) {
        const uint8_t v = _c[at(d, i, k)];
        if (!v) continue;
        if (n && out[n - 1] == v && !joined) { out[n - 1]++; _score += 1UL << out[n - 1]; joined = true; }   // a joined tile doesn't join again
        else { out[n++] = v; joined = false; }
      }
      for (int k = 0; k < 4; k++) { uint8_t& c = _c[at(d, i, k)]; if (c != out[k]) { c = out[k]; moved = true; } }
    }
    if (!moved) return;
    drop();
    dirty = true;
    for (int i = 0; i < 16; i++)
      if (!_c[i] || (i % 4 < 3 && _c[i] == _c[i + 1]) || (i < 12 && _c[i] == _c[i + 4])) return;
    over();
  }
  uint8_t _c[16] = {};
  int _pick = 3, _ax = 0, _ay = 0;
  bool _slid = false;
};

}  // namespace

void openGames() {
  auto* m = new MenuView("Games");
  m->action("Sasquatch Run", [] { nav.push(new RunGame()); });
  m->action("Snake", [] { nav.push(new SnakeGame()); });
  m->action("2048", [] { nav.push(new G2048()); });
  nav.push(m);
}
