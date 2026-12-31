// Camera Shy (Tools > games): the woods through his eyes. Everyone wants a picture of him and
// he would rather not. A pine cone sends the tourists off, drones and bears are put to sleep
// with a few, and somewhere in every place is the way on. Eight places made by hand
// (camerashy_levels.h), then new ones made up for ever, each checked to have a way through.
//
// The picture: one ray for each column of the screen through a map of squares, the walls
// drawn as columns, ground and roof row by row, figures over them, from pictures made in
// code (camerashy_art.h). All that depends on where he stands is worked out first (look),
// then any rows of it can be drawn by themselves: a dozen at a time, straight in the fast
// memory, each on its way to the panel while the next are drawn (View::band). A board that
// still can't keep the pace gets every second column twice as wide. About 200 KB in PSRAM
// while it is open, nothing when it is closed; the radio is served between any two frames.
//
//   T-Deck  left thumb walks, right thumb looks, a tap throws; or w a s d (q e step aside),
//           the ball turns, its click or space throws
//   M9      arrows, Enter throws (or w a s d q e)
//   pager   w a s d, the wheel turns, its press throws
//   all     m: the map
#include "gameview.h"
#include "camerashy.h"
#include "camerashy_art.h"
#include "keyboard.h"
#if BOARD_HAS_TOUCH
#include "touch_gt911.h"
#endif
#include "since.h"
#pragma GCC optimize("O2")             // the drawing: the rest of the firmware is built for size

extern Keyboard keyboard;              // main.cpp

namespace {

using namespace shyart;

constexpr int VH = H - TOP;
constexpr float PLANE = 0.42f * W / VH < 0.95f ? 0.42f * W / VH : 0.95f;      // half the width of what he sees, a step ahead
constexpr float SCALE = W / 2 / PLANE;           // pixels a square is wide, a step ahead
constexpr int MAPW = 24, SHADES = 16, RIDGE = 1024;
constexpr int MOST_FOES = 20, MOST_THINGS = 48, MOST_PLANTS = 32, MOST_GATES = 24, MOST_DROPS = 12, MOST_THROWN = 6;
constexpr int HEARTS = 5, GATE_MS = 450;
constexpr float BODY = 0.24f;                    // how wide he is, for the walls

class ShyGame : public GameView {
public:
  ShyGame() : GameView("Camera Shy", "shy", HOW) {
    _m = (Mem*)ps_malloc(sizeof(Mem));
    if (!_m) return;
    memset(_m, 0, sizeof(Mem));
    for (int x = 0; x < W; x++) _m->turn[x] = (int16_t)lroundf(atanf((2.0f * x / W - 1) * PLANE) * RIDGE / 6.28319f);
    restart();
    takeUp();
  }
  ~ShyGame() override { if (_m) keep(); free(_m); }

  void press() override { pressed(); if (_m && !go()) toss(); }
  void rotate(int d) override { if (_m && !wobble(d) && !go()) turnBy(d * 0.12f); }
  bool roll(int dx, int dy) {
    if (!_m || go()) return true;
#if BOARD_KEYS_ONLY                        // the arrow keys
    for (; dx; dx += dx > 0 ? -1 : 1) walkKey(dx > 0 ? 'd' : 'a');
    for (; dy; dy += dy > 0 ? -1 : 1) walkKey(dy > 0 ? 's' : 'w');
#else
    turnBy(dx * 0.11f);                    // the ball: a push that way
    if (dy) push(dy < 0 ? 0 : 1, min(abs(dy), 6) * 70);
#endif
    return true;
  }
  void key(char c) override {
    if (!_m || newKey(c) || go()) return;
    if (c == ' ' || c == '\n') { toss(); return; }
    c |= 0x20;
    if (c == 'm') { _map = !_map; _fresh = true; return; }
    if (strchr("wasdqe", c)) walkKey(c);
  }
  bool menuKey() { if (_m && playing()) { _map = !_map; _fresh = true; } return true; }
#if BOARD_HAS_TOUCH
  // The thumbs are read from the glass itself (thumbs), two at a time. What arrives here only
  // says that a finger is the game's: not a banner's, the title's or the status bar's.
  bool touch(const TouchEvent& e) override {
    if (soundTap(e)) return true;
    if (e.y < TOP && e.type != TouchEvent::Drag) return false;
    if (e.type == TouchEvent::Down) _mine = true;
    if (e.type == TouchEvent::Tap && !playing() && _m && !newTap(e)) go();
    return true;
  }
  bool swipeBack() override { return !playing(); }
#endif
  void tick() override {
#if BOARD_HAS_TOUCH
    thumbs();
#endif
    if (_m && !painted() && !dimmer.asleep() && painted(8000)) dirty = true;
    if (playing()) keyboard.forGame();
    GameView::tick();
  }
  // While he walks it is sent in bands (ui.h).
  uint8_t streams() override {
    if (!_m || !playing() || !painted()) return 0;
    uint8_t s = STREAMS;
    if (_fresh) s |= FRESH;
    if (_score != _shownScore) { _shownScore = _score; s |= HEAD; }
    _fresh = false;
    return s;
  }
  void beforeBands() override { const uint32_t t0 = micros(); look(); _cost = micros() - t0; }
  void band(Canvas& g, int y, int rows) override {
    const uint32_t t0 = micros();
    rowsOf(g, (uint16_t*)g.getBuffer(), y - TOP, y - TOP + rows, y);
    _cost += micros() - t0;
    if (y + rows >= H) paced(_cost);
  }

protected:
  static constexpr const char* HOW = GAME_TOUCH ? "left thumb walks, right looks, tap throws" : GAME_KEYS ? "arrows to walk, enter to throw" : "w to walk, wheel turns, press throws";
  enum : uint8_t { TOURIST = 0, YOUNGSTER, DRONE, BEAR };
  enum : uint8_t { IDLE = 0, HUNT, AIM, REST, OFF, OUT, GONE };

  struct Foe { float x, y, hx, hy; uint16_t t, step; uint8_t kind, hp, state, off; };       // hx, hy: where it is heading
  struct Thing { uint8_t x, y; char what; };
  struct Gate { uint8_t x, y; uint16_t open; };           // ms it has been opening
  struct Spot { float x, y; };
  struct Flying { float x, y, dx, dy; uint16_t t, on; };
  // A figure to draw, how far off it is, and then where on the screen that puts it.
  struct One { float d; const uint8_t* pic; float x, y, tall, lift; float deep, left, size, head; const uint16_t* ink; int16_t x0, x1, y0, y1; };
  struct Col { const uint8_t* tex; const uint16_t* ink; uint32_t step, v; };   // a column of wall, and where on it its top row is

  // All of it that is big.
  struct Mem {
    char map[MAPW * MAPW];
    uint8_t seen[MAPW * MAPW], gateAt[MAPW * MAPW];
    Foe foe[MOST_FOES];
    Thing thing[MOST_THINGS], plant[MOST_PLANTS];
    Gate gate[MOST_GATES];
    float far[W];                                         // how far each column's wall is
    int16_t top[W], bot[W], ridge[W], turn[W];
    Col col[W];
    uint16_t shade[SHADES][INKS];
    uint16_t sky[VH];
    uint8_t hills[RIDGE];
    One list[MOST_FOES * 3 + MOST_THINGS + MOST_PLANTS + MOST_DROPS + MOST_THROWN];
    uint8_t wall[WALLS][PIC], pic[PICS][PIC];
  };

  // ---- places -------------------------------------------------------------------------
  char& at(int x, int y) { return _m->map[y * MAPW + x]; }
  static bool wallish(char c) { return c == '#' || c == '%' || c == '=' || c == 'X'; }
  static bool gateish(char c) { return c == 'D' || c == 'L'; }
  static int kindOf(int level) { return level <= N_PLACES ? PLACES[level - 1].kind : (level - 1) % KINDS; }
  static const char* nameOf(int level) {
    static const char* const DEEP[KINDS] = {"deep woods", "a deep cave", "deep snow", "an old camp"};
    return level <= N_PLACES ? PLACES[level - 1].name : DEEP[kindOf(level)];
  }

  // The map of a level: read from its page, or made up from its seed. Then everyone and
  // everything in it is lifted off the ground onto lists.
  void enter(int level, uint32_t seed) {
    Mem& m = *_m;
    _level = level; _seed = seed;
    memset(m.map, '#', sizeof(m.map));
    if (level <= N_PLACES) {
      const Place& p = PLACES[level - 1];
      _w = p.w; _h = p.h;
      for (int y = 0; y < _h; y++) for (int x = 0; x < _w; x++) at(x, y) = p.rows[y][x];
    } else makeUp(level, seed);
    memset(m.seen, 0, sizeof(m.seen)); memset(m.gateAt, 0xFF, sizeof(m.gateAt));
    _foes = _things = _plants = _gates = 0;
    for (int y = 0; y < _h; y++) for (int x = 0; x < _w; x++) {
      char& c = at(x, y);
      if (wallish(c) || c == '.') continue;
      if (gateish(c)) {
        if (_gates < MOST_GATES) { m.gateAt[y * MAPW + x] = _gates; m.gate[_gates++] = {(uint8_t)x, (uint8_t)y, 0}; } else c = '.';
        continue;
      }
      const char* const LOOK = ">v<^";
      if (const char* l = strchr(LOOK, c)) { _x = x + 0.5f; _y = y + 0.5f; _a = (l - LOOK) * 1.570796f; }
      else if (strchr("tydB", c)) {
        const uint8_t k = c == 't' ? TOURIST : c == 'y' ? YOUNGSTER : c == 'd' ? DRONE : BEAR;
        if (_foes < MOST_FOES) m.foe[_foes++] = {x + 0.5f, y + 0.5f, x + 0.5f, y + 0.5f, (uint16_t)(300 + (hash(x, y, level) % 1500)), 0, k, full(k), IDLE, 0};
      } else if (strchr("cbkp", c)) { if (_things < MOST_THINGS) m.thing[_things++] = {(uint8_t)x, (uint8_t)y, c}; }
      else if (_plants < MOST_PLANTS) m.plant[_plants++] = {(uint8_t)x, (uint8_t)y, c};
      c = '.';
    }
    _taken = 0; _hasKey = false; _drops = 0; _nextDrop = 0; _since = 0;
    memset(_fly, 0, sizeof(_fly));
    _vx = _vy = _va = _owed = 0; _map = false;
    memset(_push, 0, sizeof(_push)); _runOn = false;
    dress();
  }
  static uint8_t full(uint8_t kind) { return kind == DRONE ? 2 : kind == BEAR ? 3 : 1; }

  // A maze with a few ways round and some clearings. His way on lies at its furthest dead
  // end, mostly behind a locked gate, with the key somewhere else. Tried again until it is
  // sure that he can get there.
  void makeUp(int level, uint32_t seed) {
    uint32_t r = seed | 1;
    auto roll = [&](int n) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return (int)((r >> 4) % (uint32_t)n); };
    const int n = min(23, 15 + (level - N_PLACES - 1) / 2 * 2), over = level - N_PLACES;
    static const int8_t DX[4] = {1, 0, -1, 0}, DY[4] = {0, 1, 0, -1};
    uint16_t* far = (uint16_t*)_m->shade;                 // mixed again afterwards (dress)
    uint16_t* queue = far + MAPW * MAPW;
    static_assert(sizeof(_m->shade) >= 2 * 2 * MAPW * MAPW, "room to work in");
    for (int go = 0; go < 200; go++) {
      _w = _h = n;
      memset(_m->map, '#', sizeof(_m->map));
      // Dug out from square to square, back when stuck.
      int top = 0;
      queue[top++] = MAPW + 1; at(1, 1) = '.';
      while (top) {
        const int c = queue[top - 1], x = c % MAPW, y = c / MAPW;
        int ways[4], k = 0;
        for (int d = 0; d < 4; d++) {
          const int nx = x + 2 * DX[d], ny = y + 2 * DY[d];
          if (nx > 0 && ny > 0 && nx < n - 1 && ny < n - 1 && at(nx, ny) == '#') ways[k++] = d;
        }
        if (!k) { top--; continue; }
        const int d = ways[roll(k)];
        at(x + DX[d], y + DY[d]) = '.'; at(x + 2 * DX[d], y + 2 * DY[d]) = '.';
        queue[top++] = (y + 2 * DY[d]) * MAPW + x + 2 * DX[d];
      }
      for (int i = 0; i < 2 + n / 8; i++) {                // clearings
        const int x = 1 + 2 * roll((n - 4) / 2), y = 1 + 2 * roll((n - 4) / 2), s = 3;
        if (x + y < 8) continue;
        for (int a = 0; a < s; a++) for (int b = 0; b < s; b++) at(min(x + a, n - 2), min(y + b, n - 2)) = '.';
      }
      for (int i = 0; i < n; i++) {                        // ways round
        const int x = 1 + roll(n - 2), y = 1 + roll(n - 2);
        if (at(x, y) != '#') continue;
        const bool across = at(x - 1, y) == '.' && at(x + 1, y) == '.' && at(x, y - 1) == '#' && at(x, y + 1) == '#';
        const bool down = at(x, y - 1) == '.' && at(x, y + 1) == '.' && at(x - 1, y) == '#' && at(x + 1, y) == '#';
        if (across || down) at(x, y) = '.';
      }
      // How far everything is, and the furthest dead end that lies against solid wall.
      auto flood = [&](bool locked) {
        for (int i = 0; i < MAPW * MAPW; i++) far[i] = 0xFFFF;
        int head = 0, tail = 0;
        far[MAPW + 1] = 0; queue[tail++] = MAPW + 1;
        while (head < tail) {
          const int c = queue[head++];
          for (int d = 0; d < 4; d++) {
            const int to = c + DX[d] + DY[d] * MAPW;
            if (far[to] != 0xFFFF || wallish(_m->map[to]) || (locked && _m->map[to] == 'L')) continue;
            far[to] = far[c] + 1; queue[tail++] = to;
          }
        }
        return tail;
      };
      auto open = [&](int x, int y) { int k = 0; for (int d = 0; d < 4; d++) k += !wallish(at(x + DX[d], y + DY[d])); return k; };
      flood(false);
      int ex = 0, ey = 0, ox = 0, oy = 0; uint16_t best = 0;
      for (int y = 1; y < n - 1; y++) for (int x = 1; x < n - 1; x++) {
        if (at(x, y) != '.' || open(x, y) != 1 || far[y * MAPW + x] <= best || far[y * MAPW + x] == 0xFFFF) continue;
        for (int d = 0; d < 4; d++) {
          const int wx = x + DX[d], wy = y + DY[d];
          if (!wallish(at(wx, wy))) continue;
          int others = 0;                                  // nobody may reach it from its other side
          for (int e = 0; e < 4; e++) { const int a = wx + DX[e], b = wy + DY[e]; if (a >= 0 && b >= 0 && a < n && b < n) others += !wallish(at(a, b)); }
          if (others == 1) { ex = x; ey = y; ox = wx; oy = wy; best = far[y * MAPW + x]; break; }
        }
      }
      if (best < n) continue;                              // too short a walk
      at(ox, oy) = 'X';
      bool locked = false;
      if (roll(4)) for (int d = 0; d < 4; d++) {
        const int x = ex + DX[d], y = ey + DY[d];
        if (at(x, y) != '.') continue;
        locked = (wallish(at(x - 1, y)) && wallish(at(x + 1, y))) || (wallish(at(x, y - 1)) && wallish(at(x, y + 1)));
        if (locked && far[y * MAPW + x] < best) at(x, y) = 'L'; else locked = false;
        break;
      }
      const int reach = flood(true);
      // Somewhere free, at least so far off; a dead end if asked for one.
      const int NEAR = 7;                                  // folk: nor just behind the wall from where he starts
      auto spot = [&](char c, int away, bool dead) {
        for (int i = 0; i < 400; i++) {
          const int s = queue[roll(reach)], x = s % MAPW, y = s / MAPW;
          if (at(x, y) != '.' || far[s] < away || (away == NEAR && (x - 1) * (x - 1) + (y - 1) * (y - 1) < 16) || (x == ex && y == ey) || (dead && i < 250 && open(x, y) != 1)) continue;
          at(x, y) = c;
          return true;
        }
        return false;
      };
      if (locked && !spot('k', n / 2, true)) continue;
      for (int y = 1; y < n - 1; y++) for (int x = 1; x < n - 1; x++) {     // a few gates
        if (at(x, y) != '.' || far[y * MAPW + x] < 4 || roll(16)) continue;
        const bool ns = wallish(at(x - 1, y)) && wallish(at(x + 1, y)) && !wallish(at(x, y - 1)) && !wallish(at(x, y + 1));
        const bool we = wallish(at(x, y - 1)) && wallish(at(x, y + 1)) && !wallish(at(x - 1, y)) && !wallish(at(x + 1, y));
        if (ns || we) at(x, y) = 'D';
      }
      for (int i = 0; i < 3 + over / 4; i++) spot('c', 3, i & 1);
      for (int i = 0; i < 2 + over / 6; i++) spot('b', 6, true);
      for (int i = 0; i < 3; i++) spot('p', 5, true);
      for (int i = 0; i < min(MOST_FOES, 8 + over * 2 / 3); i++) {
        const int what = roll(10);
        spot(what < 4 ? 't' : what < 6 ? 'y' : what < 8 ? 'd' : 'B', NEAR, false);
      }
      for (int i = 0; i < 8; i++) spot(kindOf(level) == CAVE ? 'm' : i % 3 ? 'f' : 'm', 1, false);
      for (int y = 0; y < n; y++) for (int x = 0; x < n; x++)                // walls of one sort lie together
        if (at(x, y) == '#') { const uint32_t v = hash(x / 5, y / 5, (int)(seed & 0xFFFF)) % 7; if (v > 4) at(x, y) = v == 5 ? '%' : '='; }
      at(1, 1) = !wallish(at(2, 1)) ? '>' : 'v';
      if (wayThrough()) return;
    }
    // Never seen to happen: a place made by hand rather than none.
    const Place& p = PLACES[0];
    _w = p.w; _h = p.h;
    memset(_m->map, '#', sizeof(_m->map));
    for (int y = 0; y < _h; y++) for (int x = 0; x < _w; x++) at(x, y) = p.rows[y][x];
  }
  // Can he get from where he starts to his way on, fetching the key first if it takes one?
  bool wayThrough() {
    uint8_t* been = _m->seen;                              // cleared afterwards (enter)
    bool key = false;
    for (int turn = 0; turn < 2; turn++) {
      memset(been, 0, MAPW * MAPW);
      for (int i = 0; i < MAPW * MAPW; i++) if (strchr("><^v", _m->map[i])) been[i] = 1;
      bool more = true, found = false;
      while (more) {
        more = false;
        for (int y = 1; y < _h - 1; y++) for (int x = 1; x < _w - 1; x++) {
          const int i = y * MAPW + x;
          if (been[i] || wallish(_m->map[i]) || (_m->map[i] == 'L' && !key)) continue;
          if (been[i - 1] || been[i + 1] || been[i - MAPW] || been[i + MAPW]) { been[i] = 1; more = true; if (_m->map[i] == 'k') found = true; }
        }
      }
      for (int i = 0; i < MAPW * MAPW; i++) {
        if (_m->map[i] != 'X') continue;
        const int x = i % MAPW, y = i / MAPW;
        if ((x && been[i - 1]) || (x < MAPW - 1 && been[i + 1]) || (y && been[i - MAPW]) || (y < MAPW - 1 && been[i + MAPW])) return true;
      }
      if (!found) return false;
      key = true;
    }
    return false;
  }

  void restart() override {
    if (!_m) return;
    _hearts = 3; _cones = 10; _safe = 0; _toss = 0; _bob = 0;
    enter(1, 1);
    arrive();
  }
  void arrive() {                                          // what a new place says
    snprintf(_line, sizeof(_line), "%d: %s", _level, nameOf(_level));
    static const char* const HINT[N_PLACES] = {"don't let them take your picture", "phones have to come close", "find the key first", "snowballs do as well",
                                               "it's their home, be quick", "bears only want a hug", "mind the drones", "they all want a picture"};
    say(_line, _level <= N_PLACES ? HINT[_level - 1] : kindOf(_level) == SNOW ? "bundle up" : "deeper than any map", 3200);
    air();
  }
  // ---- what is heard --------------------------------------------------------------------
  // How loud something at x, y is: with the distance, a little less from behind, and less
  // round a corner. One speaker can't say left or right; near and ahead it can.
  uint8_t loud(float x, float y, float reach, float most = 255) const {
    const float dx = x - _x, dy = y - _y, d = sqrtf(dx * dx + dy * dy);
    if (d >= reach) return 0;
    const float near = 1 - d / reach, ahead = d > 0.3f ? (dx * cosf(_a) + dy * sinf(_a)) / d : 1;
    return (uint8_t)(most * near * near * (0.8f + 0.2f * ahead) * (clear(_x, _y, x, y) ? 1 : 0.6f));
  }
  uint32_t dice(uint32_t n) { _dice ^= _dice << 13; _dice ^= _dice >> 17; _dice ^= _dice << 5; return _dice % n; }      // its own: the places are not made of it
  void air() {                                             // the wind in the trees, a cave's breath
    if (_bed > 0) gsnd::stop(_bed, 700);
    const int kind = kindOf(_level);
    _bed = gsnd::synth(kind == CAVE ? snd::DEEP : kind == SNOW ? snd::COLDWIND : snd::WIND, kind == CAMP ? 90 : 135);      // quiet: it is there all the time
    _next = 2500;
  }
  void foot() {                                            // by what is under it
    const int kind = kindOf(_level);
    const float v = min(1.0f, sqrtf(_vx * _vx + _vy * _vy) / 2.6f);
    if (v < 0.15f) return;
    const gsnd::Patch& p = gateish(at((int)_x, (int)_y)) ? snd::BOARDS : kind == CAVE ? snd::STONE : kind == SNOW ? snd::CRUNCH : snd::GRASS;
    gsnd::synth(p, (uint8_t)(150 + 100 * v), (_left = !_left) ? 1 : 0.92f);
  }
  // Those near him, and the small noises of the place.
  void listen(uint32_t ms) {
    if ((_ears += ms) < 120) return;
    const uint32_t gone = _ears;
    _ears = 0;
    const Foe *drone = nullptr, *bear = nullptr, *sleeper = nullptr;
    float dd = 1e9f, bd = 1e9f, sd = 1e9f;
    for (int i = 0; i < _foes; i++) {
      const Foe& e = _m->foe[i];
      const float d = (e.x - _x) * (e.x - _x) + (e.y - _y) * (e.y - _y);
      if (e.kind == DRONE && e.state < OFF && d < dd) { dd = d; drone = &e; }
      if (e.kind == BEAR && e.state < OFF && d < bd) { bd = d; bear = &e; }
      if (e.kind == BEAR && e.state == OUT && d < sd) { sd = d; sleeper = &e; }
    }
    const uint8_t hum = drone ? loud(drone->x, drone->y, 7.5f) : 0;
    if (hum > 3 && !gsnd::playing(_hum)) _hum = gsnd::synth(snd::DRONE, hum);
    else if (_hum > 0) { if (hum > 3) gsnd::volume(_hum, hum, 160); else { gsnd::stop(_hum, 300); _hum = -1; } }
    auto due = [&](int& t) { t -= (int)gone; return t <= 0; };
    if (due(_snuffle)) { const uint8_t v = bear && bear->state != IDLE ? loud(bear->x, bear->y, 7) : 0; if (v > 6) { gsnd::synth(snd::SNUFFLE, v, bear->state == REST ? 1.15f : 1); _snuffle = 1900 + dice(2600); } else _snuffle = 300; }
    if (due(_snore)) { const uint8_t v = sleeper ? loud(sleeper->x, sleeper->y, 6) : 0; if (v > 6) { gsnd::synth(snd::SNORE, v); _snore = 2700 + dice(500); } else _snore = 400; }
    if (!due(_next)) return;
    const int kind = kindOf(_level);
    if (kind == CAVE) { gsnd::synth(snd::DRIP, 50 + dice(160), 0.8f + dice(50) / 100.0f); _next = 900 + dice(4200); return; }
    if (kind == SNOW) { _next = 5000; return; }
    const Thing* fire = nullptr;
    float fd = 30;
    for (int i = 0; i < _plants; i++) {
      const Thing& t = _m->plant[i];
      const float d = (t.x + 0.5f - _x) * (t.x + 0.5f - _x) + (t.y + 0.5f - _y) * (t.y + 0.5f - _y);
      if (t.what == 'F' && d < fd) { fd = d; fire = &t; }
    }
    if (fire) { gsnd::synth(snd::CRACKLE, loud(fire->x + 0.5f, fire->y + 0.5f, 5.5f), 0.7f + dice(70) / 100.0f); _next = 140 + dice(700); return; }
    if (dice(5)) gsnd::synth(snd::CRICKET, 90 + dice(150), 0.94f + dice(12) / 100.0f); else gsnd::synth(snd::OWL, 60 + dice(120));
    _next = 1800 + dice(6000);
  }
  void say(const char* a, const char* b = nullptr, uint16_t ms = 1700) { _msg = a; _msg2 = b; _msgAt = millis() | 1; _msgMs = ms; }

  // ---- walking ------------------------------------------------------------------------
  bool shut(int x, int y) const {
    if (x < 0 || y < 0 || x >= _w || y >= _h) return true;
    const char c = _m->map[y * MAPW + x];
    return wallish(c) || (gateish(c) && _m->gate[_m->gateAt[y * MAPW + x]].open < GATE_MS * 3 / 4);
  }
  bool room(float x, float y, float r) const {
    return !shut((int)floorf(x - r), (int)floorf(y - r)) && !shut((int)floorf(x + r), (int)floorf(y - r)) &&
           !shut((int)floorf(x - r), (int)floorf(y + r)) && !shut((int)floorf(x + r), (int)floorf(y + r));
  }
  // Moves by so much, along a wall if there is one in the way. False: stuck fast.
  bool slide(float& x, float& y, float dx, float dy, float r) const {
    const int n = 1 + (int)(max(fabsf(dx), fabsf(dy)) / 0.1f);
    dx /= n; dy /= n;
    bool any = false;
    for (int i = 0; i < n; i++) {
      if (dx && room(x + dx, y, r)) { x += dx; any = true; }
      if (dy && room(x, y + dy, r)) { y += dy; any = true; }
    }
    return any;
  }
  // Nothing solid between two points.
  bool clear(float x0, float y0, float x1, float y1) const {
    const float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    if (len < 0.01f) return true;
    float hit; int side; char what;
    return cast(x0, y0, dx / len, dy / len, hit, side, what, nullptr) >= 0 && hit >= len;
  }
  // From x, y along dx, dy to the first wall: how far, which side of it, and what. A gate
  // stands in the middle of its square and lets by what it has slid away from. Returns how
  // far along the wall it was met, 0..1.
  float cast(float x, float y, float dx, float dy, float& far, int& side, char& what, uint8_t* mark) const {
    int mx = (int)x, my = (int)y;
    const float ex = fabsf(dx) < 1e-6f ? 1e6f : fabsf(1 / dx), ey = fabsf(dy) < 1e-6f ? 1e6f : fabsf(1 / dy);
    const int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    float nx = (dx < 0 ? x - mx : mx + 1 - x) * ex, ny = (dy < 0 ? y - my : my + 1 - y) * ey;
    const char* map = _m->map;
    int cell = my * MAPW + mx;
    if (mark) mark[cell] = 1;
    if (gateish(map[cell])) {                              // standing in one: only half of it is ahead
      const Gate& g = _m->gate[_m->gateAt[cell]];
      const bool ns = wallish(map[cell - 1]);              // walls left and right: it runs across
      const float to = ns ? (my + 0.5f - y) / (fabsf(dy) < 1e-6f ? 1e-6f : dy) : (mx + 0.5f - x) / (fabsf(dx) < 1e-6f ? 1e-6f : dx);
      const float u = ns ? x + dx * to - mx : y + dy * to - my, open = (float)g.open / GATE_MS;
      if (to > 0.02f && u > open && u < 1) { far = to; side = ns; what = map[cell]; return u - open; }
    }
    for (int i = 0; i < 64; i++) {
      if (nx < ny) { far = nx; nx += ex; cell += sx; mx += sx; side = 0; } else { far = ny; ny += ey; cell += sy * MAPW; my += sy; side = 1; }
      if (mark) mark[cell] = 1;
      const char c = map[cell];
      if (c == '.') continue;
      if (gateish(c)) {
        const float to = far + 0.5f * (side ? ey : ex);
        const float u = side ? x + dx * to - mx : y + dy * to - my, open = (float)_m->gate[_m->gateAt[cell]].open / GATE_MS;
        if (u >= 0 && u < 1 && u > open) { far = to; what = c; return u - open; }
        continue;
      }
      what = c;
      const float u = side ? x + dx * far : y + dy * far, f = u - floorf(u);
      return (side ? dy > 0 : dx < 0) ? 1 - f : f;         // never seen from its back: writing the right way round
    }
    far = 64; side = 0; what = '#';
    return 0;
  }

  // A key that walks. Where releases can be seen (keyboard.down) it lasts as long as it is
  // held; where not, each press is a push, and a second one soon after keeps him walking
  // until another way is pressed.
  void walkKey(char c) {
    _map = false; _fresh = true;
    const bool tells = keyboard.tellsHeld(), held = keyboard.down(c);
    if (c == 'a' || c == 'd') { if (!held) turnBy(c == 'd' ? 0.27f : -0.27f); else turnBy(c == 'd' ? 0.05f : -0.05f); return; }
    const int i = c == 'w' ? 0 : c == 's' ? 1 : c == 'q' ? 2 : 3;
    _runOn = !tells && i == 0 && (_runOn || (_lastW && millis() - _lastW < 420));
    _lastW = i == 0 ? millis() | 1 : 0;
    push(i, tells ? 90 : 340);
  }
  void push(int i, int ms) { _map = false; _push[i] = max((int)_push[i], ms); _push[i ^ 1] = 0; if (i != 0) _runOn = false; }
  void turnBy(float a) { _map = false; _owed = constrain(_owed + a, -3.2f, 3.2f); _fresh = true; }

  void walk(uint32_t ms) {
    const float s = ms / 1000.0f;
    float f = _stickY, side = _stickX, turn = 0;
    const char KEYS4[] = "wsqe";
    for (int i = 0; i < 4; i++) {
      const bool on = _push[i] > 0 || keyboard.down(KEYS4[i]) || (i == 0 && _runOn);
      _push[i] = _push[i] > (int)ms ? _push[i] - (int)ms : 0;
      if (on) (i < 2 ? f : side) += (i == 0 || i == 3) ? 1 : -1;
    }
    if (keyboard.down('a')) turn--;
    if (keyboard.down('d')) turn++;
    if (f || side || turn) dimmer.note();                  // a key held down says nothing more by itself
    f = constrain(f, -1.0f, 1.0f); side = constrain(side, -1.0f, 1.0f);
    const float len = sqrtf(f * f + side * side), k = len > 1 ? 1 / len : 1;
    // He gets going and stops over a tenth of a second or so.
    const float ease = 1 - expf(-s * 14);
    _vx += (f * k * (f < 0 ? 2.0f : 2.9f) - _vx) * ease;
    _vy += (side * k * 2.3f - _vy) * ease;
    if (fabsf(_vx) < 0.02f && !f) _vx = 0;
    if (fabsf(_vy) < 0.02f && !side) _vy = 0;
    _va += (turn * 2.7f - _va) * (1 - expf(-s * (turn ? 7 : 22)));       // a held turn starts gently, to aim with
    if (fabsf(_va) < 0.01f && !turn) _va = 0;
    const float bit = _owed * (1 - expf(-s * 22));
    _owed -= bit; if (fabsf(_owed) < 0.002f) _owed = 0;
    _a += _va * s + bit;
    _a -= floorf(_a / 6.283185f) * 6.283185f;
    const float c = cosf(_a), n = sinf(_a);
    const float dx = (_vx * c - _vy * n) * s, dy = (_vx * n + _vy * c) * s;
    if (!dx && !dy) return;
    slide(_x, _y, dx, dy, BODY);
    const int step = (int)(_bob / 6.283185f);
    _bob += sqrtf(dx * dx + dy * dy) * 5.2f;
    if ((int)(_bob / 6.283185f) != step) foot();
    if (_bob > 62.83185f) _bob -= 62.83185f;
    // What he is walking into: a gate, or his way on.
    const float reach = BODY + 0.14f;
    const float l = sqrtf(dx * dx + dy * dy);
    for (int i = -1; i <= 1; i++) {
      const float px = _x + dx / l * reach - dy / l * BODY * i, py = _y + dy / l * reach + dx / l * BODY * i;
      const int mx = (int)px, my = (int)py;
      if (mx < 0 || my < 0 || mx >= _w || my >= _h) continue;
      const char w = at(mx, my);
      if (w == 'X' && !i) { _leave = true; return; }
      if (!gateish(w)) continue;
      Gate& g = _m->gate[_m->gateAt[my * MAPW + mx]];
      if (g.open) continue;
      if (w == 'L' && !_hasKey) { if (!_msg || _msg != LOCKED) { say(LOCKED, "there must be a key somewhere"); gsnd::synth(snd::LOCKED); } }
      else { g.open = 1; if (w == 'L') { say("unlocked"); gsnd::synth(snd::UNLOCK); gsnd::synth(snd::later(snd::GATE, 220)); } else gsnd::synth(snd::GATE); }
    }
  }
  static constexpr const char* LOCKED = "locked";

  // ---- throwing -----------------------------------------------------------------------
  void toss() {
    _fresh = true;
    if (_map) { _map = false; return; }
    if (_toss || _since < 300) return;
    _toss = 1;
    if (!_cones) { say("nothing left to throw", "the ones you threw lie about"); gsnd::synth(snd::EMPTY); return; }
    gsnd::synth(snd::THROW);
    float dx = cosf(_a), dy = sinf(_a);
    // Near enough is good enough: it goes for whoever stands closest to the middle.
    float best = GAME_TOUCH ? 0.16f : 0.21f;
    for (int i = 0; i < _foes; i++) {
      const Foe& e = _m->foe[i];
      if (e.state >= OFF) continue;
      const float ex = e.x - _x, ey = e.y - _y, d = sqrtf(ex * ex + ey * ey);
      if (d > 9 || d < 0.05f) continue;
      const float fwd = (ex * cosf(_a) + ey * sinf(_a)) / d, off = acosf(constrain(fwd, -1.0f, 1.0f));
      if (off < best + 0.2f / d && clear(_x, _y, e.x, e.y)) { best = off; dx = ex / d; dy = ey / d; }
    }
    for (auto& f : _fly) if (!f.on) { f = {_x, _y, dx, dy, 0, 1}; _cones--; return; }
  }
  void fly(uint32_t ms) {
    for (auto& f : _fly) {
      if (!f.on) continue;
      f.t += ms;
      const float go = 8.5f * ms / 1000;
      const int n = 1 + (int)(go / 0.12f);
      for (int i = 0; i < n && f.on; i++) {
        const float x = f.x + f.dx * go / n, y = f.y + f.dy * go / n;
        if (shut((int)x, (int)y) || height(f.t) < 0.06f) { drop(f.x, f.y); f.on = 0; if (kindOf(_level) == SNOW) gsnd::synth(snd::CRUNCH, loud(f.x, f.y, 12), 1.2f); else gsnd::synth(snd::CONELANDS, loud(f.x, f.y, 12)); break; }
        f.x = x; f.y = y;
        for (int k = 0; k < _foes; k++) {
          Foe& e = _m->foe[k];
          const float ex = e.x - x, ey = e.y - y, r = e.kind == BEAR ? 0.42f : 0.34f;
          if (e.state >= OFF || ex * ex + ey * ey > r * r) continue;
          f.on = 0; hit(e);
          break;
        }
      }
    }
  }
  static float height(uint16_t t) { const float s = t / 1000.0f; return 0.36f + 0.75f * s - 0.95f * s * s; }
  void drop(float x, float y) {                            // it lies there and can be picked up again
    _drop[_nextDrop] = {x, y};
    _nextDrop = (_nextDrop + 1) % MOST_DROPS;
    if (_drops < MOST_DROPS) _drops++;
  }
  void hit(Foe& e) {
    static const uint8_t WORTH[4] = {50, 40, 80, 100};
    const uint8_t v = max<uint8_t>(loud(e.x, e.y, 14), 90);
    gsnd::synth(snd::BONK, v);
    if (--e.hp) { e.state = REST; e.t = 700; return; }
    _score += WORTH[e.kind];
    gsnd::synth(snd::later(e.kind == BEAR ? snd::TOBED : e.kind == DRONE ? snd::DRONEDOWN : snd::EEK, 90), v, e.kind == YOUNGSTER ? 1.25f : 1);
    if (e.kind >= DRONE) { e.state = OUT; e.t = 0; say(e.kind == BEAR ? "sleep tight, bear" : "the drone needs a nap"); }
    else { e.state = OFF; e.t = 2600; say(e.kind == TOURIST ? "off he runs" : "off to tell the others"); }
  }

  // ---- everyone else ------------------------------------------------------------------
  void shot(const Foe& e) {                                // a picture, or a hug
    if (_safe) return;
    _safe = 1500;
    if (e.kind != BEAR) _flashAt = millis() | 1;
    gsnd::synth(e.kind == TOURIST ? snd::SHUTTER : e.kind == YOUNGSTER ? snd::PHONE : e.kind == DRONE ? snd::FROMABOVE : snd::HUG);
    if (--_hearts <= 0) { _hearts = 0; over(); return; }
    gsnd::synth(snd::HURT);
    say(e.kind == BEAR ? "a big hug" : e.kind == DRONE ? "seen from above" : "click", e.kind == BEAR ? "too big" : "they got a picture");
  }
  void live(Foe& e, uint32_t ms) {
    if (e.state == GONE) return;
    if (e.state == OUT) { e.step += ms; return; }
    const float s = ms / 1000.0f, dx = _x - e.x, dy = _y - e.y, d = sqrtf(dx * dx + dy * dy);
    const int hard = min(_level - 1, 14);
    static const float QUICK[4] = {1.2f, 1.75f, 1.55f, 1.5f}, RANGE[4] = {5.2f, 2.6f, 4.0f, 0};
    const float pace = QUICK[e.kind] * (1 + 0.04f * hard);
    e.t = e.t > ms ? e.t - ms : 0;
    if (e.state == OFF) {                                  // away from him, whichever way is open
      if (!e.t) { e.state = GONE; return; }
      const float l = d > 0.01f ? 1 / d : 0, ax = -dx * l, ay = -dy * l, q = 3.1f * s;
      if (!slide(e.x, e.y, ax * q, ay * q, 0.2f)) { const float w = e.off ? 1 : -1; if (!slide(e.x, e.y, -ay * q * w, ax * q * w, 0.2f)) e.off ^= 1; }
      e.step += ms;
      return;
    }
    const bool sees = d < 9.5f && clear(e.x, e.y, _x, _y);
    if (sees) { e.hx = _x; e.hy = _y; }
    if (e.kind == BEAR && d < 0.75f && e.state != REST) {
      const float l = 1 / max(d, 0.05f);
      shot(e); e.state = REST; e.t = 2200;
      slide(_x, _y, dx * l * 0.5f, dy * l * 0.5f, BODY);
      return;
    }
    switch (e.state) {
      case REST: if (!e.t) { e.state = sees ? HUNT : IDLE; e.t = 500; } return;
      case AIM:
        if (!sees || d > RANGE[e.kind] + 1.6f) { e.state = HUNT; e.t = 0; return; }       // round a corner in time
        if (!e.t) { shot(e); e.state = REST; e.t = 1900 - 50 * hard; }
        return;
      case IDLE:
        if (sees && _since > 900) { e.state = HUNT; e.t = 250; return; }
        if (!e.t) {                                        // a little stroll
          static const int8_t DX[4] = {1, 0, -1, 0}, DY[4] = {0, 1, 0, -1};
          const int k = rnd(6);
          e.t = 900 + rnd(1400);
          const int tx = (int)e.x + (k < 4 ? DX[k] : 0), ty = (int)e.y + (k < 4 ? DY[k] : 0);
          if (!shut(tx, ty)) { e.hx = tx + 0.5f; e.hy = ty + 0.5f; }
        }
        break;
      case HUNT:
        if (sees && e.kind != BEAR && d < RANGE[e.kind] && !e.t) { e.state = AIM; e.t = max(560, 1200 - 50 * hard); gsnd::synth(snd::AIMING, max<uint8_t>(loud(e.x, e.y, 9), 40)); return; }
        break;
    }
    const float hx = e.hx - e.x, hy = e.hy - e.y, l = sqrtf(hx * hx + hy * hy);
    if (l < 0.12f || (sees && d < 0.6f)) { if (e.state == HUNT && !sees) { e.state = IDLE; e.t = 600; } return; }
    const float q = min(pace * (e.state == IDLE ? 0.5f : 1) * s, l);
    float mx = hx / l * q, my = hy / l * q;
    for (int i = 0; i < _foes; i++) {                      // not all on one spot
      const Foe& o = _m->foe[i];
      const float ox = e.x - o.x, oy = e.y - o.y, od = ox * ox + oy * oy;
      if (&o == &e || o.state >= OFF || od > 0.4f) continue;
      const float p = 0.8f * s / max(0.2f, sqrtf(od));
      mx += (od ? ox : 0.3f) * p; my += oy * p;
    }
    if (!slide(e.x, e.y, mx, my, 0.22f) && e.state == IDLE) { e.hx = e.x; e.hy = e.y; }
    e.step += ms;
  }

  void pick() {
    for (int i = 0; i < _things; i++) {
      if ((_taken >> i) & 1) continue;
      const Thing& t = _m->thing[i];
      const float dx = t.x + 0.5f - _x, dy = t.y + 0.5f - _y;
      if (dx * dx + dy * dy > 0.3f) continue;
      const bool snow = kindOf(_level) == SNOW;
      if (t.what == 'c') { if (_cones >= 30) continue; _cones = min(30, _cones + 6); say(snow ? "six snowballs" : "six pine cones"); if (snow) gsnd::synth(snd::CRUNCH, 255, 1.3f); gsnd::synth(snd::CONES); }
      else if (t.what == 'b') { if (_hearts >= HEARTS) continue; _hearts++; say("berries", "better already"); gsnd::synth(snd::BERRY); }
      else if (t.what == 'k') { _hasKey = true; say("the key", "now where was that gate"); gsnd::synth(snd::KEYS); }
      else { _score += 25; say("a picture of you", "nobody needs to see that"); gsnd::synth(snd::SNAPSHOT); }
      _taken |= 1ULL << i;
    }
    for (int i = 0; i < _drops; i++) {
      const float dx = _drop[i].x - _x, dy = _drop[i].y - _y;
      if (dx * dx + dy * dy > 0.2f || _cones >= 30) continue;
      _cones++; gsnd::synth(snd::ONECONE);
      _drop[i] = _drop[--_drops]; _nextDrop = _drops % MOST_DROPS;
      i--;
    }
  }

  void step(uint32_t ms) override {
    if (!_m || _map) return;                               // looking at the map: the woods wait
    if (!painted()) { dirty = true; return; }
    _fresh = true;
    const uint32_t all = ms;
    while (ms) {
      const uint32_t n = min<uint32_t>(ms, 34);
      ms -= n;
      _since = min<uint32_t>(_since + n, 60000);
      _safe = _safe > (int)n ? _safe - (int)n : 0;
      if (_toss && (_toss += n) > 360) _toss = 0;
      walk(n);
      if (_leave) { _leave = false; onward(); dirty = true; return; }
      for (int i = 0; i < _gates; i++) if (_m->gate[i].open) _m->gate[i].open = min<int>(GATE_MS, _m->gate[i].open + n);
      fly(n);
      for (int i = 0; i < _foes && playing(); i++) live(_m->foe[i], n);
      if (!playing()) return;
      pick();
    }
    listen(all);
    // What he has seen of the place, for the map.
    for (int i = -8; i <= 8; i++) {
      float far; int side; char what;
      const float a = _a + i * 0.075f;
      cast(_x, _y, cosf(a), sinf(a), far, side, what, _m->seen);
    }
  }
  void onward() {
    _score += 100 + 20 * _hearts;
    _cones = max(_cones, 6);
    if (_hearts < 3) _hearts++;
    enter(_level + 1, esp_random() | 1);
    arrive();
    gsnd::synth(snd::DONE);
  }

#if BOARD_HAS_TOUCH
  // Two thumbs: one that landed on the left walks (as if on a stick, from where it landed),
  // the other looks round. A short touch on either throws.
  struct Thumb { bool on = false, walks = false, moved = false; int x0 = 0, y0 = 0, x = 0, y = 0; uint32_t at = 0; };
  void thumbs() {
    int16_t x[2], y[2];
    int n = touchPanel.fingers(x, y);
    if (!playing() || !_m) { _thumb[0].on = _thumb[1].on = false; _stickX = _stickY = 0; _mine = false; _wait = n > 0; return; }
    if (_wait) { _wait = n > 0; n = 0; }                    // the finger that started it isn't walking yet
    bool used[2] = {false, false};
    for (auto& t : _thumb) {                                // whose finger is whose: the nearest
      if (!t.on) continue;
      int best = -1, near = 90 * 90;
      for (int i = 0; i < n; i++) {
        const int d = (x[i] - t.x) * (x[i] - t.x) + (y[i] - t.y) * (y[i] - t.y);
        if (!used[i] && d < near) { near = d; best = i; }
      }
      if (best < 0) {                                       // lifted
        t.on = false;
        if (t.walks) _stickX = _stickY = 0;
        if (!t.moved && millis() - t.at < 260) { if (t.x0 > W - mapSide() - 14 && t.y0 < TOP + mapSide() + 14) { _map = !_map; _fresh = true; } else toss(); }
        continue;
      }
      used[best] = true;
      const int dx = x[best] - t.x;
      t.x = x[best]; t.y = y[best];
      if (!t.moved && (abs(t.x - t.x0) > 9 || abs(t.y - t.y0) > 9)) {
        t.moved = true;
        if (!t.walks) continue;                             // it looks from here on, without a jump
      }
      if (!t.moved) continue;
      if (!t.walks) { turnBy(dx * 0.0095f * 320 / W); continue; }
      _map = false;
      const int far = 40;                                   // further out it takes the middle along
      const float ox = t.x - t.x0, oy = t.y - t.y0, l = sqrtf(ox * ox + oy * oy);
      if (l > far) { t.x0 = t.x - (int)(ox * far / l); t.y0 = t.y - (int)(oy * far / l); }
      auto bent = [](float v) { const float a = fabsf(v) / 32; return a < 0.16f ? 0.0f : min(1.0f, (a - 0.16f) / 0.7f) * (v < 0 ? -1 : 1); };
      _stickX = bent(t.x - t.x0); _stickY = -bent(t.y - t.y0);
    }
    if (!n) { _mine = false; return; }
    if (!_mine) return;                                     // it landed on something else: a banner, the title
    for (int i = 0; i < n; i++) {
      if (used[i] || y[i] < TOP) continue;
      for (auto& t : _thumb) {
        if (t.on) continue;
        const bool other = (&t == _thumb ? _thumb[1] : _thumb[0]).on && (&t == _thumb ? _thumb[1] : _thumb[0]).walks;
        t = Thumb(); t.on = true; t.walks = x[i] < W / 2 && !other;
        t.x0 = t.x = x[i]; t.y0 = t.y = y[i]; t.at = millis();
        break;
      }
    }
  }
  Thumb _thumb[2];
  bool _mine = false, _wait = false;
#endif

  // ---- the picture --------------------------------------------------------------------
  static uint16_t sw(uint16_t c) { return (uint16_t)(c << 8 | c >> 8); }        // as the frame buffer keeps it
  static uint16_t rgb(int r, int g, int b) { return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3); }
  // The pictures are painted a few milliseconds at a time, while the screen is dark between
  // two places, so that nothing else has to wait. True when all are there.
  bool painted(uint32_t us = 0) {
    const uint32_t t0 = micros();
    while (_walls < WALLS * 4 || _pics < PICS) {
      if (!us || micros() - t0 > us) return false;
      if (_walls < WALLS * 4) { paintWall(_m->wall[_walls / 4], kindOf(_level), _walls / 4, _walls % 4); _walls++; } else { shyart::paint(_m->pic[_pics], _pics); _pics++; }
    }
    return true;
  }
  void dress() {                                           // the walls of this sort of place
    const int kind = kindOf(_level);
    if (_dressed != kind) {
      _walls = 0;
      _dressed = kind;
      for (int a = 0; a < RIDGE; a++) {                    // far treetops, or hills
        const int u = a * N / RIDGE;
        const float hill = cloud(u, 0, 9, 1, 201) * 16 + cloud(u, 0, 23, 1, 202) * 7;
        const int t = a % 14, tree = kind == SNOW ? 0 : (int)((7 - abs(t - 7)) * (0.7f + 0.9f * (hash(a / 14, 1, 203) % 100) / 100));
        _m->hills[a] = (uint8_t)((6 + hill + tree) * VH / 198);
      }
    }
    _mixed = 0xFFFFFFFF;
  }
  // The inks for each distance: into the haze, or into a flash, or up out of the dark.
  void mix() {
    const Theme& t = nav.theme();
    float flash = _flashAt ? 1 - sinceNoted(millis(), _flashAt) / 420.0f : 0;
    if (flash <= 0) { flash = 0; _flashAt = 0; }
    const float dark = playing() && _since < 700 ? 1 - _since / 700.0f : 0;
    const uint32_t now = (uint32_t)(flash * 60) << 24 | (uint32_t)(dark * 60) << 16 | (uint16_t)(t.bg ^ t.green ^ t.amber << 1);
    if (now == _mixed) return;
    _mixed = now;
    const int kind = kindOf(_level);
    const uint16_t brown = rgb(132, 88, 52), black = 0;
    const uint16_t base[INKS / 8] = {0, mixColor(brown, t.amber, 0.22f), mixColor(t.greenDim, t.green, 0.18f), mixColor(t.dim, t.line, 0.3f), mixColor(t.amber, brown, 0.35f),
                                     mixColor(t.white, t.blue, 0.2f), t.red, t.blue, mixColor(rgb(226, 176, 130), t.txt, 0.15f), mixColor(t.dim, t.white, 0.15f),
                                     mixColor(mixColor(brown, t.amber, 0.3f), t.line, kind == CAVE ? 0.45f : 0.25f)};
    uint16_t c[INKS];
    for (int r = 1; r < INKS / 8; r++) for (int i = 0; i < 8; i++)
      c[r * 8 + i] = i < 5 ? mixColor(black, base[r], 0.16f + i * 0.21f) : mixColor(base[r], t.white, (i - 4) * 0.13f);
    c[CLEAR] = c[BLACK] = mixColor(t.bg, black, 0.5f); c[WHITE] = t.white; c[DARKRED] = mixColor(t.red, black, 0.45f); c[RED] = t.red;
    c[GLOW] = t.amber; c[GLOW + 1] = mixColor(t.amber, t.white, 0.35f); c[GLOW + 2] = mixColor(t.amber, t.white, 0.75f);
    const uint16_t haze = kind == CAVE ? mixColor(t.bg, black, 0.35f) : kind == SNOW ? mixColor(t.line, t.blue, 0.22f) : mixColor(mixColor(t.bg, t.line, 0.65f), kind == CAMP ? t.amber : t.greenDim, 0.12f);
    auto end = [&](uint16_t v) { return sw(flash ? mixColor(v, t.white, flash * 0.6f) : dark ? mixColor(v, black, dark) : v); };
    for (int s = 0; s < SHADES; s++) {
      const float f = s / 15.0f;
      for (int i = 0; i < INKS; i++) _m->shade[s][i] = end(i >= GLOW && i < 8 ? mixColor(c[i], haze, f * 0.35f) : mixColor(c[i], haze, 0.94f * powf(f, 0.85f)));
    }
    const uint16_t high = mixColor(t.bg, t.blue, kind == SNOW ? 0.16f : 0.07f), low = mixColor(haze, kind == CAMP || kind == WOODS ? t.amber : t.white, 0.14f);
    for (int y = 0; y < VH; y++) _m->sky[y] = end(mixColor(high, low, min(1.0f, (float)y / (VH / 2)) * min(1.0f, (float)y / (VH / 2))));
    _hills = end(mixColor(haze, high, 0.45f));
    _star = end(mixColor(high, t.white, 0.7f)); _moon = end(mixColor(t.white, t.amber, 0.25f));
  }

  // A row of ground (BELOW) or of a cave's roof: how far it lies is the same all along it.
  template <int S, bool BELOW> void flat(uint16_t* p, int y, float dist, const uint8_t* tex, const int16_t* edge, float haze, int more) const {
    const int s = (int)(dist * haze) + more;
    const uint16_t* const ink = _m->shade[min(SHADES - 1, s)];
    uint16_t* const end = p + W;
    if (s >= SHADES + 2) {                                 // so far off it is one colour
      const uint16_t i = ink[tex[N * 7 + 9]];
      for (; p < end; p += S, edge += S) if (BELOW ? y >= *edge : y < *edge) { p[0] = i; if (S == 2) p[1] = i; }
      return;
    }
    const float c = cosf(_a), n = sinf(_a);
    // Unsigned: it only ever goes round and round in one square.
    uint32_t fu = (uint32_t)(int32_t)((_x + dist * (c + n * PLANE)) * 65536), fv = (uint32_t)(int32_t)((_y + dist * (n - c * PLANE)) * 65536);
    const uint32_t du = (uint32_t)(int32_t)(-n * PLANE * 2 * dist * S / W * 65536), dv = (uint32_t)(int32_t)(c * PLANE * 2 * dist * S / W * 65536);
    for (; p < end; p += S, edge += S, fu += du, fv += dv) {
      if (BELOW ? y < *edge : y >= *edge) continue;
      const uint16_t i = ink[tex[((fu >> 10) & 63) << 6 | ((fv >> 10) & 63)]];
      p[0] = i; if (S == 2) p[1] = i;
    }
  }
  // S: columns drawn at a time, 1 or 2. First every column's ray...
  template <int S> void rays() {
    Mem& m = *_m;
    const int hor = _hor;
    const float c = cosf(_a), n = sinf(_a);
    const bool cave = kindOf(_level) == CAVE;
    const float haze = cave ? 1.9f : 1.45f;                // shades a square
    _lowest = VH; _highest = 0;                            // where ground and sky begin
    for (int x = 0; x < W; x += S) {
      const float k = ((2 * x + S) / (float)W - 1) * PLANE, dx = c - n * k, dy = n + c * k;
      float far; int side; char what;
      const float u = cast(_x, _y, dx, dy, far, side, what, nullptr);
      if (far < 0.05f) far = 0.05f;
      const uint8_t* tex = m.wall[what == '#' ? W_A : what == '%' ? W_B : what == '=' ? W_C : what == 'D' ? W_GATE : what == 'L' ? W_LOCK : W_OUT] + (min(N - 1, (int)(u * N)) * N);
      const float half = SCALE / far * 0.5f;
      const int y0 = half >= hor ? 0 : (int)ceilf(hor - half), y1 = hor + half >= VH ? VH : (int)ceilf(hor + half);
      const uint32_t step = (uint32_t)(far * (N * 65536.0f / SCALE));
      m.col[x] = {tex, m.shade[min(SHADES - 1, (int)(far * haze) + side)], step, (uint32_t)((y0 - hor + half) * step)};
      m.far[x] = far; m.top[x] = y0; m.bot[x] = y1;
      if (S == 2) { m.far[x + 1] = far; m.top[x + 1] = y0; m.bot[x + 1] = y1; }
      if (y1 < _lowest) _lowest = y1;
      if (y0 > _highest) _highest = y0;
    }
    if (cave) return;
    const int face = (int)(_a * RIDGE / 6.28319f) + RIDGE;
    for (int x = 0; x < W; x += S) { m.ridge[x] = hor - m.hills[(face + m.turn[x]) & (RIDGE - 1)]; if (S == 2) m.ridge[x + 1] = m.ridge[x]; }
  }
  // ...then rows r0 to r1 of what they met. px: row r0.
  template <int S> void scene(uint16_t* px, int r0, int r1) {
    Mem& m = *_m;
    const int hor = _hor;
    const bool cave = kindOf(_level) == CAVE;
    const float haze = cave ? 1.9f : 1.45f;
    for (int x = 0; x < W; x += S) {
      const int y0 = max<int>(m.top[x], r0), y1 = min<int>(m.bot[x], r1);
      if (y0 >= y1) continue;
      const Col& c = m.col[x];
      const uint8_t* const tex = c.tex;
      const uint16_t* const ink = c.ink;
      const uint32_t step = c.step;
      uint32_t v = c.v + (uint32_t)(y0 - m.top[x]) * step;
      uint16_t* p = px + (y0 - r0) * W + x;
      for (int y = y0; y < y1; y++, p += W, v += step) {
        const uint16_t i = ink[tex[(v >> 16) & (N - 1)]];
        p[0] = i; if (S == 2) p[1] = i;
      }
    }
    for (int y = max(max(_lowest, hor + 1), r0); y < r1; y++) flat<S, true>(px + (y - r0) * W, y, 0.5f * SCALE / (y - hor + 0.5f), m.wall[W_FLOOR], m.bot, haze, 0);
    if (cave) { for (int y = r0; y < min(min(_highest, hor), r1); y++) flat<S, false>(px + (y - r0) * W, y, 0.5f * SCALE / (hor - y - 0.5f), m.wall[W_CEIL], m.top, haze, 2); return; }
    // The night sky, with treetops along its foot.
    if (r0 >= _highest) return;
    for (int y = r0; y < min(_highest, r1); y++) {
      const uint16_t air = m.sky[max(0, min(VH - 1, y + VH / 2 - hor))], hills = _hills;
      uint16_t* p = px + (y - r0) * W;
      for (int x = 0; x < W; x++) if (y < m.top[x]) p[x] = y >= m.ridge[x] ? hills : air;
    }
    const int face = (int)(_a * RIDGE / 6.28319f) + RIDGE;
    auto up = [&](int x, int y) { return x >= 0 && x < W && y >= r0 && y < r1 && y < m.top[x] && y < m.ridge[x]; };
    for (int i = 0; i < 46; i++) {
      const int y = hor - VH / 2 + hash(i, 2, 7) % (VH * 2 / 5);
      if (y < r0 || y >= r1) continue;
      const int x = across(hash(i, 1, 7) % RIDGE, face);
      if (up(x, y)) px[(y - r0) * W + x] = _star;
      if (i % 7 == 0 && up(x + 1, y)) px[(y - r0) * W + x + 1] = _star;
    }
    const int my = hor - VH * 3 / 8, r = VH / 17;
    if (my + r < r0 || my - r >= r1) return;
    const int mx = across(700, face);
    if (mx > -r) for (int y = -r; y <= r; y++) for (int x = -r; x <= r; x++)
      if (x * x + y * y <= r * r && (x - r / 2) * (x - r / 2) + (y + r / 3) * (y + r / 3) > r * r * 3 / 4 && up(mx + x, my + y)) px[(my + y - r0) * W + mx + x] = _moon;
  }
  // Where a direction in the sky is on the screen, or far off it.
  static int across(int dir, int face) {
    const int d = ((dir - face) & (RIDGE - 1)) > RIDGE / 2 ? ((dir - face) & (RIDGE - 1)) - RIDGE : (dir - face) & (RIDGE - 1);
    return abs(d) > RIDGE / 6 ? -1000 : W / 2 + (int)(tanf(d * 6.28319f / RIDGE) * SCALE);
  }

  // Where a figure standing at x, y comes to be on the screen: `tall` squares high, its feet
  // `lift` above the ground. False: nowhere.
  bool place(One& o) const {
    const int hor = _hor;
    const float c = cosf(_a), n = sinf(_a), dx = o.x - _x, dy = o.y - _y;
    const float deep = dx * c + dy * n, off = dy * c - dx * n;
    if (deep < 0.22f || fabsf(off) > deep * PLANE + 1) return false;
    const float size = SCALE * o.tall / deep;
    if (size < 2) return false;
    const float left = W / 2 + off / deep * SCALE - size / 2, foot = hor + SCALE * (0.5f - o.lift) / deep, head = foot - size;
    o.deep = deep; o.left = left; o.size = size; o.head = head;
    o.x0 = max(0, (int)ceilf(left)); o.x1 = min(W, (int)ceilf(left + size));
    o.y0 = max(0, (int)ceilf(head)); o.y1 = min(VH, (int)ceilf(foot));
    if (_half) o.x0 = (o.x0 + 1) & ~1;
    o.ink = _m->shade[min(SHADES - 1, (int)(deep * (kindOf(_level) == CAVE ? 1.9f : 1.45f)))];
    return o.x0 < o.x1 && o.y0 < o.y1;
  }
  template <int S> void figure(const One& o, uint16_t* px, int r0, int r1) {
    const int y0 = max<int>(o.y0, r0), y1 = min<int>(o.y1, r1);
    if (y0 >= y1) return;
    const uint16_t* const ink = o.ink;
    const uint32_t step = (uint32_t)(N * 65536.0f / o.size), v0 = (uint32_t)((o.y0 - o.head) * step) + (uint32_t)(y0 - o.y0) * step;
    for (int col = o.x0; col < o.x1; col += S) {
      if (_m->far[col] < o.deep) continue;
      const uint8_t* t = o.pic + min(N - 1, (int)((col - o.left) * N / o.size)) * N;
      uint16_t* p = px + (y0 - r0) * W + col;
      uint32_t v = v0;
      for (int r = y0; r < y1; r++, p += W, v += step) {
        const uint8_t i = t[(v >> 16) & (N - 1)];
        if (i) { p[0] = ink[i]; if (S == 2) p[1] = ink[i]; }
      }
    }
  }
  // Everyone and everything, the furthest first.
  void figures() {
    One* list = _m->list;
    int n = 0;
    auto add = [&](int pic, float x, float y, float tall, float lift) {
      const float dx = x - _x, dy = y - _y, d = dx * dx + dy * dy;
      if (d < 200) { One& o = list[n++]; o.d = d; o.pic = _m->pic[pic]; o.x = x; o.y = y; o.tall = tall; o.lift = lift; }
    };
    const uint32_t now = playing() ? millis() : 0;
    const bool snow = kindOf(_level) == SNOW;
    for (int i = 0; i < _plants; i++) {
      const Thing& t = _m->plant[i];
      add(t.what == 'm' ? (int)MUSHROOM : t.what == 'F' ? (int)(FIRE_1 + (now / 130 % 2)) : FERN, t.x + 0.5f + (int)(hash(t.x, t.y, 5) % 40 - 20) / 100.0f, t.y + 0.5f, t.what == 'm' ? 0.3f : 0.5f, 0);
    }
    for (int i = 0; i < _things; i++) {
      if ((_taken >> i) & 1) continue;
      const Thing& t = _m->thing[i];
      const float hop = 0.03f * sinf(now * 0.004f + i);
      add(t.what == 'c' ? (snow ? BALLS : PILE) : t.what == 'b' ? BERRIES : t.what == 'k' ? KEY : PHOTO, t.x + 0.5f, t.y + 0.5f, t.what == 'k' ? 0.34f : 0.38f, t.what == 'k' || t.what == 'p' ? 0.12f + hop : 0);
    }
    for (int i = 0; i < _drops; i++) add(snow ? BALL : CONE, _drop[i].x, _drop[i].y, 0.17f, 0);
    for (const auto& f : _fly) if (f.on) add(snow ? BALL : CONE, f.x, f.y, 0.15f, height(f.t) - 0.07f);
    for (int i = 0; i < _foes; i++) {
      const Foe& e = _m->foe[i];
      const int leg = e.step / 190 % 2;
      if (e.state == GONE) continue;
      if (e.kind <= YOUNGSTER) {
        const int k = e.kind == TOURIST ? 0 : KID_1 - MAN_1;
        add((e.state == OFF ? MAN_OFF1 + e.step / 110 % 2 : e.state == AIM ? (int)MAN_AIM : MAN_1 + leg) + k, e.x, e.y, 0.82f, 0);
        if (e.state == OFF && e.t < 260) add(PUFF, e.x, e.y, 0.8f, 0);
        if (e.state == AIM && e.t < 420 && (e.t / 90) % 2) add(FLARE, e.x, e.y, 0.3f, e.kind == TOURIST ? 0.56f : 0.44f);
      } else if (e.kind == DRONE) {
        add(e.state == OUT ? (int)DRONE_OUT : (int)(DRONE_1 + now / 60 % 2), e.x, e.y, 0.62f, e.state == OUT ? 0 : 0.26f + 0.04f * sinf(now * 0.005f + i));
        if (e.state == AIM && e.t < 420 && (e.t / 90) % 2) add(FLARE, e.x, e.y, 0.26f, 0.4f);
      } else add(e.state == OUT ? BEAR_OUT : BEAR_1 + e.step / 260 % 2, e.x, e.y, 0.95f, 0);
      if (e.state == OUT) { const float z = now % 2200 / 2200.0f; add(ZED, e.x + 0.1f, e.y, 0.1f + 0.08f * z, 0.32f + 0.35f * z); }
    }
    for (int i = 1; i < n; i++) { const One o = list[i]; int k = i; for (; k && list[k - 1].d < o.d; k--) list[k] = list[k - 1]; list[k] = o; }
    _ones = 0;
    for (int i = 0; i < n; i++) { One o = list[i]; if (place(o)) list[_ones++] = o; }
  }
  void stamp(uint16_t* px, int r0, int r1, const uint8_t* pic, int x, int y, int size) {      // one of the pictures, flat on the screen
    if (y >= r1 || y + size <= r0) return;
    const uint32_t step = N * 65536 / size;
    const uint16_t* ink = _m->shade[0];
    const int k0 = max(0, r0 - y), k1 = min(size, r1 - y);
    for (int i = max(0, -x); i < size && x + i < W; i++) {
      const uint8_t* t = pic + (i * step >> 16) * N;
      for (int k = k0; k < k1; k++) if (const uint8_t c = t[k * step >> 16]) px[(y + k - r0) * W + x + i] = ink[c];
    }
  }

  void paint(Canvas& g) override {
    const Theme& t = nav.theme();
    if (!_m) { g.setFont(&fonts::Font2); g.setTextColor(t.txt, t.bg); g.drawString("not enough memory just now", 12, TOP + 12); return; }
    uint16_t* px = (uint16_t*)g.getBuffer();
    if (!px || g.width() != W) return;
    if (!sees(g, 0, TOP, W, H)) return;                    // only the title
    if (!painted()) { g.fillRect(0, TOP, W, VH, 0); words(g, t, 0, H, 0); return; }
    const uint32_t t0 = micros();
    look();
    rowsOf(g, px + TOP * W, 0, VH, 0);
    if (!STREAMING) paced(micros() - t0);
#if BOARD_HAS_TOUCH
    if (playing()) for (const auto& q : _thumb) if (q.on && q.walks && q.moved) {
      g.drawCircle(q.x0, q.y0, 32, mixColor(t.dim, t.bg, 0.4f)); g.fillCircle(constrain(q.x, q.x0 - 32, q.x0 + 32), constrain(q.y, q.y0 - 32, q.y0 + 32), 11, mixColor(t.txt, t.bg, 0.45f));
    }
#endif
  }
  // All that the rows of this picture have in common.
  void look() {
    mix();
    _stride = min(1.0f, sqrtf(_vx * _vx + _vy * _vy) / 2);
    _hor = VH / 2 + (int)lroundf(sinf(_bob) * 2.4f * _stride);
    if (_half) rays<2>(); else rays<1>();
    figures();
    if (playing() && _msg && !_map && sinceNoted(millis(), _msgAt) > _msgMs) _msg = nullptr;
  }
  // Rows r0 to r1 of it. px: row r0; g: what they are in, its first row being row `up` of the screen.
  void rowsOf(Canvas& g, uint16_t* px, int r0, int r1, int up) {
    const Theme& t = nav.theme();
    if (_half) scene<2>(px, r0, r1); else scene<1>(px, r0, r1);
    for (int i = 0; i < _ones; i++) if (_half) figure<2>(_m->list[i], px, r0, r1); else figure<1>(_m->list[i], px, r0, r1);
    // His arm, swinging as he walks and when he throws.
    if (!ended()) {
      const bool snow = kindOf(_level) == SNOW;
      const int size = VH * 9 / 20;
      const float th = _toss / 360.0f, fling = _toss ? sinf(min(1.0f, th * 1.6f) * 3.1416f) : 0, back = _toss && th > 0.6f ? (th - 0.6f) / 0.4f : 0;
      const int ax = W * 5 / 8 + (int)(cosf(_bob * 0.5f) * 5 * _stride) - (int)(fling * size * 0.3f), ay = VH - size * 7 / 8 + (int)(fabsf(sinf(_bob * 0.5f)) * 6 * _stride) - (int)(fling * size * 0.12f);
      stamp(px, r0, r1, _m->pic[ARM], ax, ay, size);
      if (_cones && (!_toss || back)) stamp(px, r0, r1, _m->pic[snow ? BALL : CONE], ax + size * 9 / 64, ay + size * 2 / 64 + (int)((_toss ? 1 - back : 0) * size / 2), size * 34 / 64);
      stamp(px, r0, r1, _m->pic[GRIP], ax, ay, size);
    }
    const int s0 = TOP + r0, s1 = TOP + r1;                // the same rows, as the screen counts them
    warn(g, t, s0, s1, up);
    status(g, t, px, r0, r1, up);
    chart(g, t, s0, s1, up);
    words(g, t, s0, s1, up);
  }
  // A slower board: it stays smooth, a little coarser. Sent in bands, the drawing has the time
  // the sending takes for itself.
  static constexpr bool STREAMING = GAME_WHEEL;
  void paced(uint32_t us) {
    _took += ((int32_t)us - (int32_t)_took) / 8;
    if (playing() && !_half && _took > (STREAMING ? 30000 : 23000)) { _half = true; _took = 0; }
  }
  // Someone is taking aim where he can't see it: that edge of the picture lights up.
  void warn(Canvas& g, const Theme& t, int s0, int s1, int up) {
    if (!playing() || s0 >= TOP + VH / 4 + VH / 2 || s1 <= TOP + VH / 4) return;
    for (int i = 0; i < _foes; i++) {
      const Foe& e = _m->foe[i];
      if (e.state != AIM) continue;
      const float dx = e.x - _x, dy = e.y - _y, deep = dx * cosf(_a) + dy * sinf(_a), off = dy * cosf(_a) - dx * sinf(_a);
      if (deep > 0 && fabsf(off) < deep * PLANE) continue;
      const uint16_t c = e.t % 240 < 120 ? t.red : t.amber;
      g.fillRect(off < 0 ? 0 : W - 4, TOP + VH / 4 - up, 4, VH / 2, c);
    }
  }
  static void text(Canvas& g, const char* s, int x, int y, uint16_t c, uint16_t under) {      // readable on anything
    g.setTextColor(under); g.drawString(s, x + 1, y + 1); g.drawString(s, x - 1, y + 1); g.drawString(s, x + 1, y - 1);
    g.setTextColor(c); g.drawString(s, x, y);
  }
  void status(Canvas& g, const Theme& t, uint16_t* px, int r0, int r1, int up) {
    if (TOP + r1 <= H - 26) return;                        // all of it is at the foot
    const uint16_t ink = mixColor(t.bg, 0, 0.5f);
    for (int i = 0; i < max(_hearts, 3); i++) {
      const int x = 12 + i * 17, y = H - 13 - up;
      const uint16_t c = i < _hearts ? t.red : mixColor(t.dim, t.bg, 0.6f);
      for (int k = 0; k < 2; k++) {                        // a dark one behind it
        const int d = k ? 0 : 2; const uint16_t v = k ? c : ink;
        g.fillCircle(x - 3, y - 2, 3 + d / 2, v); g.fillCircle(x + 3, y - 2, 3 + d / 2, v); g.fillTriangle(x - 7 - d, y - 1, x + 7 + d, y - 1, x, y + 7 + d, v);
      }
    }
    const int right = W - 8;
    char s[8]; snprintf(s, sizeof(s), "%d", _cones);
    g.setFont(&fonts::Font2); g.setTextDatum(textdatum_t::top_right);
    text(g, s, right, H - 19 - up, _cones ? t.txt : t.red, ink);
    g.setTextDatum(textdatum_t::top_left);
    stamp(px, r0, r1, _m->pic[kindOf(_level) == SNOW ? BALL : CONE], right - 38, VH - 22, 20);
    if (_hasKey) stamp(px, r0, r1, _m->pic[KEY], right - 62, VH - 24, 24);
  }
  static int mapSide() { return W >= 480 ? 72 : 48; }
  // The map: a small one in the corner, or the whole of it.
  void chart(Canvas& g, const Theme& t, int s0, int s1, int up) {
    if (!playing()) return;
    const int s = _map ? min((VH - 8) / _h, (W - 16) / _w) : mapSide() / MAPW;
    const int x0 = _map ? (W - s * _w) / 2 : W - 6 - s * _w, at0 = _map ? TOP + (VH - s * _h) / 2 : TOP + 6, y0 = at0 - up;
    if (s1 <= at0 - 6 || s0 >= at0 + s * _h + 6) return;
    if (_map) { g.fillRoundRect(x0 - 5, y0 - 5, s * _w + 10, s * _h + 10, 6, t.panel); g.drawRoundRect(x0 - 5, y0 - 5, s * _w + 10, s * _h + 10, 6, t.green); }
    const uint16_t rockC = mixColor(t.dim, t.line, _map ? 0.35f : 0), path = mixColor(t.bg, t.line, 0.6f);
    for (int y = max(0, (s0 - at0) / s); y < _h && at0 + y * s < s1; y++) for (int x = 0; x < _w; x++) {
      if (!_m->seen[y * MAPW + x]) continue;
      const char c = at(x, y);
      const uint16_t v = c == 'X' ? t.green : gateish(c) ? (c == 'L' ? t.red : t.amber) : wallish(c) ? rockC : path;
      if (!_map && v == path) continue;                    // the small one lets the picture through
      g.fillRect(x0 + x * s, y0 + y * s, s, s, v);
    }
    if (_map) for (int i = 0; i < _things; i++) {
      const Thing& q = _m->thing[i];
      if (((_taken >> i) & 1) || !_m->seen[q.y * MAPW + q.x]) continue;
      g.fillCircle(x0 + q.x * s + s / 2, y0 + q.y * s + s / 2, max(1, s / 4), q.what == 'k' ? t.white : q.what == 'b' ? t.red : t.amber);
    }
    const float hx = x0 + _x * s, hy = at0 + _y * s, c = cosf(_a), n = sinf(_a), r = _map ? s * 0.75f : 3.5f;
    g.fillTriangle((int)(hx + c * r), (int)(hy + n * r) - up, (int)(hx - c * r * 0.7f - n * r * 0.7f), (int)(hy - n * r * 0.7f + c * r * 0.7f) - up,
                   (int)(hx - c * r * 0.7f + n * r * 0.7f), (int)(hy - n * r * 0.7f - c * r * 0.7f) - up, _map ? t.green : t.white);
  }
  void words(Canvas& g, const Theme& t, int s0, int s1, int up) {
    if (!playing() || !_msg || _map || s1 <= TOP + 14 || s0 >= TOP + 62) return;
    const uint16_t ink = mixColor(t.bg, 0, 0.5f);
    g.setTextDatum(textdatum_t::top_center);
    g.setFont(&fonts::Font4); if (s0 < TOP + 44) text(g, _msg, W / 2, TOP + 16 - up, t.txt, ink);
    if (_msg2) { g.setFont(&fonts::Font2); if (s1 > TOP + 40) text(g, _msg2, W / 2, TOP + 42 - up, t.amber, ink); }
    g.setTextDatum(textdatum_t::top_left);
  }

private:
  // Where he is and how he fares, and all that has changed in the place since he came in: the
  // rest of it comes from its number and seed.
  struct Kept {
    uint16_t level; uint8_t foes, gates, hearts, cones, key, drops; uint32_t seed; uint64_t taken;
    float x, y, a; uint16_t safe, since, nextDrop, spare;
    Foe foe[MOST_FOES]; uint16_t open[MOST_GATES]; Spot drop[MOST_DROPS]; Flying fly[MOST_THROWN];
    uint8_t seen[MAPW * MAPW / 8];
  };
  static_assert(sizeof(Kept) <= SAVE_MAX, "a whole place must fit");
  size_t save(uint8_t* out) override {
    if (!_m) return 0;
    Kept k;
    memset(&k, 0, sizeof(k));
    k.level = _level; k.foes = _foes; k.gates = _gates; k.hearts = _hearts; k.cones = _cones; k.key = _hasKey; k.drops = _drops; k.seed = _seed; k.taken = _taken;
    k.x = _x; k.y = _y; k.a = _a; k.safe = _safe; k.since = _since; k.nextDrop = _nextDrop;
    memcpy(k.foe, _m->foe, sizeof(Foe) * _foes);
    for (int i = 0; i < _gates; i++) k.open[i] = _m->gate[i].open;
    memcpy(k.drop, _drop, sizeof(Spot) * _drops);
    memcpy(k.fly, _fly, sizeof(_fly));
    for (int i = 0; i < MAPW * MAPW; i++) if (_m->seen[i]) k.seen[i / 8] |= 1 << (i % 8);
    memcpy(out, &k, sizeof(k));
    return sizeof(k);
  }
  bool load(const uint8_t* in, size_t n) override {
    Kept k;
    if (!_m || n != sizeof(k)) return false;
    memcpy(&k, in, n);
    if (k.level < 1 || k.level > 9999 || k.hearts < 1 || k.hearts > HEARTS || k.cones > 30 || k.key > 1 || k.drops > MOST_DROPS || k.nextDrop >= MOST_DROPS || k.safe > 1500 || k.since > 60000) return false;
    enter(k.level, k.seed);
    if (k.foes != _foes || k.gates != _gates || (_things < 64 && k.taken >> _things)) return false;
    for (int i = 0; i < _gates; i++) { if (k.open[i] > GATE_MS) return false; _m->gate[i].open = k.open[i]; }
    auto in01 = [&](float x, float y) { return x > 0 && y > 0 && x < _w && y < _h; };       // no to what is no number, too
    if (!in01(k.x, k.y) || !(k.a >= 0 && k.a < 6.3f) || !room(k.x, k.y, BODY)) return false;
    for (int i = 0; i < _foes; i++) {
      const Foe& e = k.foe[i];
      if (e.kind != _m->foe[i].kind || e.state > GONE || e.hp > full(e.kind) || (!e.hp && e.state < OFF) || e.off > 1 || !in01(e.x, e.y) || !in01(e.hx, e.hy) || shut((int)e.x, (int)e.y)) return false;
    }
    for (int i = 0; i < k.drops; i++) if (!in01(k.drop[i].x, k.drop[i].y)) return false;
    for (const auto& f : k.fly) if (f.on > 1 || (f.on && (!in01(f.x, f.y) || !(fabsf(f.dx) <= 1.01f && fabsf(f.dy) <= 1.01f)))) return false;
    _msg = nullptr;
    air();
    _x = k.x; _y = k.y; _a = k.a; _hearts = k.hearts; _cones = k.cones; _hasKey = k.key; _drops = k.drops; _nextDrop = k.nextDrop; _taken = k.taken; _safe = k.safe; _since = k.since;
    memcpy(_m->foe, k.foe, sizeof(Foe) * _foes);
    memcpy(_drop, k.drop, sizeof(_drop));
    memcpy(_fly, k.fly, sizeof(_fly));
    for (int i = 0; i < MAPW * MAPW; i++) _m->seen[i] = (k.seen[i / 8] >> (i % 8)) & 1;
    return true;
  }

  Mem* _m = nullptr;
  int _level = 1, _w = 0, _h = 0, _foes = 0, _things = 0, _plants = 0, _gates = 0, _drops = 0, _nextDrop = 0;
  int _walls = 0, _pics = 0, _hearts = 3, _cones = 10, _safe = 0, _toss = 0, _dressed = -1, _push[4] = {};
  uint32_t _seed = 1, _since = 0, _flashAt = 0, _mixed = 0xFFFFFFFF, _msgAt = 0, _lastW = 0, _took = 0;
  uint64_t _taken = 0;
  float _x = 1.5f, _y = 1.5f, _a = 0, _vx = 0, _vy = 0, _va = 0, _owed = 0, _bob = 0, _stickX = 0, _stickY = 0;
  bool _hasKey = false, _map = false, _runOn = false, _leave = false, _half = false, _fresh = false;
  int _hor = VH / 2, _lowest = VH, _highest = 0, _ones = 0;      // of the picture being drawn (look)
  float _stride = 0;
  uint32_t _cost = 0, _shownScore = 0xFFFFFFFF;
  int _bed = -1, _hum = -1, _next = 2500, _snuffle = 0, _snore = 0;      // the wind and a drone as they play; ms until the next small noise
  uint32_t _ears = 0, _dice = 0x9E37;
  bool _left = false;
  uint16_t _hills = 0, _star = 0, _moon = 0, _msgMs = 0;
  const char *_msg = nullptr, *_msg2 = nullptr;
  char _line[40] = "";
  Spot _drop[MOST_DROPS] = {};
  Flying _fly[MOST_THROWN] = {};
};

}  // namespace

void openCameraShy() { nav.push(new ShyGame()); }
