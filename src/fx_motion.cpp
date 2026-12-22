#include "fx_motion.h"
#include <math.h>
#include <string.h>
#include "app.h"
#include "power.h"

namespace motion {

static bool s_keep = false, s_finger = false, s_atEnd = false;

bool on() { return app::animationsOk() && app::screenChangesAnimate() && !power::saver(); }
void keep() { s_keep = true; }
bool wanted() { const bool k = s_keep; s_keep = false; return k; }
void fingerDown(bool down) { s_finger = down; }
bool fingerIsDown() { return s_finger; }
bool hitEnd() { const bool h = s_atEnd; s_atEnd = false; return h; }

// The part of the way covered in the time since `at`. The first frame of a move has no
// time behind it yet: it gets a 60th of a second, so a press shows at once. A long stall
// counts as 50 ms, so the move is still seen.
static float share(bool moving, uint32_t& at, float tau) {
  const uint32_t now = millis();
  const uint32_t dt = !moving ? 16 : now - at > 50 ? 50 : now - at;
  at = now;
  return 1 - expf(-(float)dt / tau);
}

float Glide::to(float target, float tau, float rest) {
  if (!_has || !on()) { set(target); return _v; }
  if (_v == target) { _moving = false; return _v; }
  _v += (target - _v) * share(_moving, _at, tau);
  _moving = true;
  if (fabsf(target - _v) <= rest) { _v = target; _moving = false; }
  else keep();
  return _v;
}

float phase(uint32_t at, uint16_t ms) {
  if (!at || !on()) return 1;
  const int32_t e = (int32_t)(millis() - at);     // signed: `at` may be a millisecond ahead
  // Further back than that is not ahead but 25 days ago: the home screen keeps its last
  // tap, and after that long it would have stayed lit and been drawn without end.
  if (e >= ms || e < -1000) return 1;
  keep();
  return e <= 0 ? 0 : (float)e / ms;
}

int List::page(int target, int viewH) {
  if (_follow) { _page.set(target); _mark.forget(); _follow = false; }
  else {
    if (_page.has() && fabsf(_page.value() - target) > viewH) _page.set(_page.value() < target ? target - viewH : target + viewH);
    _page.to(target);
  }
  // The give: the further it is pulled the harder it goes, 40 px at the very most.
  if (_pull != 0 && !on()) _pull = 0;
  if (_pull != 0 && !s_finger) {
    _pull -= _pull * share(_pullAt != 0, _pullAt, 55.0f);
    if (!_pullAt) _pullAt = 1;
    if (fabsf(_pull) < 1.0f) _pull = 0; else keep();
  }
  const float give = _pull * 40.0f / (fabsf(_pull) + 80.0f);
  return (int)lroundf(_page.value() - give);
}

int List::mark(int target, int viewH) {
  if (_mark.has() && fabsf(_mark.value() - target) > viewH) _mark.set(_mark.value() < target ? target - viewH : target + viewH);
  return (int)lroundf(_mark.to(target));
}

int List::drag(int dy) {
  _follow = true;
  if (_pull == 0 || (_pull > 0) == (dy > 0)) return dy;
  const float was = _pull;
  _pull += dy;
  if ((_pull > 0) == (was > 0) && _pull != 0) return 0;
  const int left = (int)_pull;
  _pull = 0;
  return left;
}

void List::pull(int dy) {
  if (dy && !s_finger) s_atEnd = true;
  if (!dy || !on()) return;
  _pull = constrain(_pull + dy, -240.0f, 240.0f);
  _pullAt = 0;
}

float pop(uint32_t id, uint32_t count) {
  struct Badge { uint32_t id, count, at; };
  static Badge s[12] = {};
  static uint8_t next = 0;
  Badge* b = nullptr;
  for (auto& q : s) if (q.id == id) b = &q;
  if (!b) { b = &s[next]; next = (uint8_t)((next + 1) % 12); *b = {id, count, 0}; }
  if (count > b->count) b->at = stamp();
  b->count = count;
  const float p = phase(b->at, 220);
  if (p >= 1) { b->at = 0; return 0; }
  return sinf(p * 3.14159f);
}

void rollText(lgfx::LovyanGFX& g, const char* now, const char* was, float p, int dir, int xRight, int y, int cy0, int cy1) {
  const int n = strlen(now), m = strlen(was), h = 16;
  const int x0 = xRight - g.textWidth(now);
  if (p >= 1 || y < cy0 || y + h > cy1) { g.drawString(now, x0, y); return; }
  const int slide = (int)lroundf(h * easeOut(p)) * (dir >= 0 ? 1 : -1);      // up for a bigger number
  int32_t cx, cy, cw0, ch0;                         // the clip as it was, back after each of them: left behind, it cut
  g.getClipRect(&cx, &cy, &cw0, &ch0);              // the bar and a banner off every picture from there on
  char one[2] = {0, 0};
  int x = xRight;
  for (int k = 1; k <= n; k++) {                    // from the right, where the digits line up
    one[0] = now[n - k];
    const int cw = g.textWidth(one);
    x -= cw;
    const char old = k <= m ? was[m - k] : ' ';
    if (old == one[0]) { g.drawString(one, x, y); continue; }
    g.setClipRect(x - 1, y, cw + 2, h);
    g.drawString(one, x, y + (dir >= 0 ? h : -h) - slide);
    one[0] = old;
    g.drawString(one, x + (cw - (int)g.textWidth(one)) / 2, y - slide);
    g.setClipRect(cx, cy, cw0, ch0);
  }
}

bool changedRows(const uint16_t* a, const uint16_t* b, int w, int h, int& y0, int& y1) {
  const size_t row = (size_t)w * 2;
  y0 = 0; y1 = h;
  while (y0 < h && !memcmp(a + y0 * w, b + y0 * w, row)) y0++;
  if (y0 == h) { y1 = y0 = 0; return false; }
  while (y1 > y0 + 1 && !memcmp(a + (y1 - 1) * w, b + (y1 - 1) * w, row)) y1--;
  return true;
}

}  // namespace motion
