// Small movements the screens share: a highlight sliding to the next row, a page easing
// to its place, a switch's knob, a badge's pop, a number rolling over.
//
// Everything here goes by the clock, not by frames, and carries on from wherever it is
// when it is sent somewhere else, so a press in the middle of a movement never jumps and
// never waits. A screen asks for a value while drawing; if it is still on its way another
// frame is asked for (keep) and Nav draws it. Nothing runs while nothing is drawn, so all
// of it stops with the screen.
//
// Off (values are simply where they end) with battery saver, or with "animate screen
// changes" off in Settings > Display.
#pragma once
#include <Arduino.h>
#include "display_config.h"

namespace motion {

bool on();
void keep();                         // from a draw: something is still moving, draw again
bool wanted();                       // Nav, once a loop: was that asked for? (asks once)
void fingerDown(bool down);          // Nav: a pulled list springs back once the finger is off
bool fingerIsDown();
bool hitEnd();                       // main: did a list gliding on its own run into its end? (asks once)

// A value on its way to where it should be: fast at first, then easing in. Settles in
// about 160 ms; sent somewhere new halfway, it goes there from where it is.
class Glide {
public:
  static constexpr float TAU = 38.0f;        // ms to cover 63% of what is left
  float to(float target, float tau = TAU, float rest = 0.5f);
  void set(float v) { _v = v; _has = true; _moving = false; }
  void add(float d) { _v += d; }             // moved by hand, and still on its way
  void forget() { _has = false; }            // the next to() is there at once
  bool has() const { return _has; }
  float value() const { return _v; }
  bool moving() const { return _moving; }
private:
  float _v = 0;
  uint32_t _at = 0;
  bool _has = false, _moving = false;
};

// How far through `ms` something that began at `at` (millis() | 1, 0: never) is, 0..1.
// Below 1 it asks for the next frame.
float phase(uint32_t at, uint16_t ms);
inline uint32_t stamp() { return millis() | 1; }
inline float easeOut(float t) { const float u = 1 - t; return 1 - u * u * u; }

// A list that scrolls: where its page sits and where its highlight is, both in pixels
// from the top of the list, and the give when it is pulled or wheeled past an end.
class List {
public:
  // The page's place this frame. `target`: where it belongs; `viewH`: a page's height
  // (a jump further than that comes in from one page away, not past everything between).
  int page(int target, int viewH);
  int mark(int target, int viewH);           // the highlight's place, the same way
  void follow() { _follow = true; }          // a finger moved it: there now, no easing
  // Pixels a finger moved: what the list should take of them. A list pulled past its
  // end goes back to it first.
  int drag(int dy);
  void pull(int dy);                         // ...and what it had no room for
  void nudge(int dir) { pull(dir > 0 ? -18 : 18); }   // the wheel, at an end: a small give
private:
  Glide _page, _mark;
  float _pull = 0;
  uint32_t _pullAt = 0;
  bool _follow = false;
};

// The highlight of a list of rows of one height, for View::slideRows: it slides to its row,
// and only the rows it touches are drawn and sent. `sel`: the row it is on, `first`: the one
// at the top of the page.
class RowMark {
public:
  RowMark(int top, int rowH, int bottom) : _top(top), _rowH(rowH), _bottom(bottom) {}
  // The wheel moved it. False: that takes a whole picture (another page, or none drawn yet).
  bool go(int sel, int first) {
    if (sel < 0 || _last < 0 || first != _first) return false;
    if (sel != _last) _slide = true;
    return true;
  }
  // From a draw of the whole picture: on another page it is there at once.
  void whole(int sel, int first) {
    const int to = _top + (sel - first) * _rowH;
    if (sel < 0 || first != _first || _last < 0) _mark.set(to);
    _y = (int)lroundf(_mark.to(to));
    _slide = _mark.moving();
    _last = sel; _first = first;
  }
  int rows(int (&y)[4], int sel, int first) {
    if (!_slide) return 0;
    const int was = _y;
    _y = (int)lroundf(_mark.to(_top + (sel - first) * _rowH));
    _slide = _mark.moving();
    if (was == _y && sel == _last) return 0;
    int lo = min(was, _y), hi = max(was, _y);
    if (sel != _last)                                    // their words change colour
      for (int r : {sel, _last}) { lo = min(lo, _top + (r - first) * _rowH); hi = max(hi, _top + (r - first) * _rowH); }
    _last = sel;
    y[0] = max(lo, _top); y[1] = min(hi + _rowH, _bottom);
    return 1;
  }
  int y() const { return _y; }
private:
  Glide _mark;
  const int _top, _rowH, _bottom;
  int _y = 0, _last = -1, _first = -1;
  bool _slide = false;
};

// The pop of a badge whose count went up: 0 at rest, up to 1 mid-pop. `id` names the
// badge (any number that stays the same for it). The first look only notes the count.
float pop(uint32_t id, uint32_t count);
inline uint32_t idOf(const void* p, size_t n) {
  uint32_t h = 2166136261u;
  for (const uint8_t* b = (const uint8_t*)p; n--; b++) h = (h ^ *b) * 16777619u;
  return h;
}

// Text ending at xRight whose characters roll over from `was` (p: 0..1; dir > 0: up).
// Only the ones that changed move. Clipped to its own line; not at all where that would reach
// past `cy0`..`cy1`.
void rollText(lgfx::LovyanGFX& g, const char* now, const char* was, float p, int dir, int xRight, int y, int cy0, int cy1);

// What changed between two frames of W x H, as the rows [y0, y1). False: nothing did.
bool changedRows(const uint16_t* a, const uint16_t* b, int w, int h, int& y0, int& y1);

}  // namespace motion
