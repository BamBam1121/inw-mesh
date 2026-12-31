#pragma GCC optimize("O3")                // every pixel of every picture goes through here
#include "flow.h"
#include <math.h>
#include <Preferences.h>
#include "ui.h"
#include "app.h"
#include "power.h"
#include "since.h"

namespace flow {
namespace {

constexpr int MAX_COLS = 480 / CELL + 3;
constexpr int BLOBS = 4, RIPPLES = 4;
// Once round, and how often the panel gets it, by the speed picked in Settings > Display.
const uint16_t LOOP_MS[SPEEDS] = { 16000, 8000, 5000, 3000 };
// Under about 25 a second it is seen to step (it was 80 ms at the normal speed: it jumped).
// The loop itself sends it here, some 25 ms a time: no closer than this.
const uint8_t SWEEP_MS[SPEEDS] = { 45, 40, 40, 40 };
int8_t s_speed = -1;                       // -1: not read yet

struct Rgb { float r, g, b; };
Rgb hex(uint32_t c) { return { (float)(c >> 16 & 255), (float)(c >> 8 & 255), (float)(c & 255) }; }
Rgb from565(uint16_t c) { return { (float)((c >> 11) * 255 / 31), (float)((c >> 5 & 63) * 255 / 63), (float)((c & 31) * 255 / 31) }; }
uint16_t to565(const Rgb& c) { return (uint16_t)(((int)c.r >> 3) << 11 | ((int)c.g >> 2) << 5 | (int)c.b >> 3); }
Rgb mix(const Rgb& a, const Rgb& b, float k) { return { a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k }; }
uint16_t swap16(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }

// Relative luminance and contrast as WCAG has them.
float lum(const Rgb& c) {
  auto f = [](float v) { v /= 255.0f; return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); };
  return 0.2126f * f(c.r) + 0.7152f * f(c.g) + 0.0722f * f(c.b);
}
float contrast(const Rgb& a, const Rgb& b) {
  const float x = lum(a), y = lum(b);
  return (max(x, y) + 0.05f) / (min(x, y) + 0.05f);
}

struct Own { uint8_t id; uint32_t c[BLOBS]; };
// Ids as in themes.h.
const Own OWN[] = {
  { 0, { 0x0f6b47, 0x0a3f3a, 0x2a7a2e, 0x0c5560 } },   // Squatch: forest
  { 1, { 0x2f6f9c, 0x4f8a2e, 0x7a5a34, 0x2a4f8c } },   // Blocks: sky, grass, dirt
  { 2, { 0xa0641e, 0x1f6a48, 0x244f9a, 0x7a3550 } },   // Hero: fire and night
  { 3, { 0x1fa58a, 0x5a35b8, 0x1b4fb0, 0xa02f8c } },   // Aurora: the lights themselves
  { 4, { 0xb0520e, 0x5a1f8c, 0x2f6a1a, 0x7a1440 } },   // Halloween: pumpkin, purple, swamp
  { 5, { 0xa01f28, 0x1a7a3c, 0x8a6a1c, 0x155a5a } },   // Squatchmas: red, pine, gold
};

Rgb s_bg, s_blob[BLOBS], s_focus;
uint16_t s_key = 0, s_focusKey = 0;     // as the sprite keeps them
bool s_ready = false;
float s_gauss[129];                        // e^-x, x 0..8

double s_phase = 0;                        // 0..1, once round
float s_drift = 0;                         // from scrolling, in screen heights
uint32_t s_last = 0, s_touchedAt = 0;
struct Ripple { float x, y, power, speed; uint32_t at; };
Ripple s_rip[RIPPLES];
uint8_t s_ripNext = 0;

void add(float x, float y, float power, float speed) {
  s_rip[s_ripNext] = { x, y, power, speed, millis() | 1 };
  s_ripNext = (s_ripNext + 1) % RIPPLES;
}

float fall(float x) {
  if (x >= 8.0f) return 0;
  const float f = x * 16.0f;
  const int i = (int)f;
  return s_gauss[i] + (s_gauss[i + 1] - s_gauss[i]) * (f - i);
}

// What is on the panel is all of one moment: the time, the drift and the ripples stand
// still until the next frame(), which comes only with a picture sent from top to bottom.
float s_tau = 0, s_shown = 0;
uint32_t s_frameAt = 0;
void advance() {
  const uint32_t now = millis();
  uint32_t dt = now - s_last;
  s_last = now;
  if (dt > 200) dt = 200;                  // back from a dark screen: on from where it was
  s_phase += (double)dt / LOOP_MS[speed()];
  if (s_phase >= 1) s_phase -= 1;
  s_tau = (float)(s_phase * 2 * M_PI); s_shown = s_drift; s_frameAt = now;
}

// One row of cells at height y (pixels): the flow there, 8 bits and 8 of fraction.
struct Cell { int32_t r, g, b; };
struct Blob { float x, y, k; };
constexpr float TOP = 65535 - 2048;

void cells(Cell* out, int first, int cols, int y, int w, int h, const Blob* bl, float tau, const float* bendY) {
  const uint32_t now = s_frameAt;
  const float inv = 1.0f / w, Y = y * inv + s_shown;
  const float bendX = 0.10f * sinf(5.2f * Y + tau) + 0.05f * sinf(9.0f * Y - 2 * tau + 1);
  for (int c = first; c < cols; c++) {
    const float px = (float)(c * CELL), X = px * inv;
    const float u = X + bendX, v = Y + bendY[c];
    Rgb o = s_bg;
    for (int i = 0; i < BLOBS; i++) {
      const float dx = u - bl[i].x, dy = v - bl[i].y;
      const float a = fall((dx * dx + dy * dy) * bl[i].k);
      if (a > 0.004f) o = mix(o, s_blob[i], a);
    }
    float glow = 0;
    for (const Ripple& r : s_rip) {
      if (!r.at) continue;
      const uint32_t age = now - r.at;               // one begun since is far past the end: not yet
      if (age >= REACT_MS) continue;
      const float d = sqrtf((px - r.x) * (px - r.x) + (y - r.y) * (y - r.y)) - age * r.speed;
      const float left = 1.0f - (float)age / REACT_MS;
      glow += r.power * left * fall(d * d * (1.0f / (34.0f * 34.0f)));
    }
    if (glow > 0.004f) {
      const float m = 1 + 0.55f * glow;
      o = { min(255.0f, o.r * m + glow * 0.45f * s_blob[0].r), min(255.0f, o.g * m + glow * 0.45f * s_blob[0].g),
            min(255.0f, o.b * m + glow * 0.45f * s_blob[0].b) };
    }
    // Kept a dither step under full, so the pixel loop has nothing to clip.
    out[c] = { (int32_t)min(o.r * 256, TOP), (int32_t)min(o.g * 256, TOP), (int32_t)min(o.b * 256, TOP) };
  }
}

// 4 x 4 ordered dither: the panel has 32 steps of red and blue, and a slow gradient shows
// every one of them otherwise. In 1/256 of a colour step of 8.
const uint16_t BAYER[4][4] = { { 0, 1024, 256, 1280 }, { 1536, 512, 1792, 768 }, { 384, 1408, 128, 1152 }, { 1920, 896, 1664, 640 } };

// It runs for every pixel of every picture: no branches, and the bytes put the panel's way
// round as the colour is made.
inline __attribute__((always_inline)) uint16_t pack(int32_t r, int32_t g, int32_t b, uint16_t d) {
  const uint32_t v = ((uint32_t)(r + d) & 0xF800) | ((uint32_t)(g + (d >> 1)) >> 5 & 0x07E0) | (uint32_t)(b + d) >> 11;
  return (uint16_t)(v << 8 | v >> 8);
}

} // namespace

void theme(const Theme& t, uint8_t id) {
  if (!s_gauss[0]) for (int i = 0; i <= 128; i++) s_gauss[i] = expf(-i / 16.0f);
  s_bg = from565(t.bg); s_focus = from565(t.focus);
  s_key = swap16(t.bg); s_focusKey = swap16(t.focus);
  const Own* own = nullptr;
  if (!t.own) for (const Own& o : OWN) if (o.id == id) own = &o;
  const uint16_t made[BLOBS] = { t.greenDim, t.blue, t.bubbleOut, t.green };
  // The brightest patch may still not swallow the text: each colour comes down until the
  // lifted grey (readableDim) stands clear of it.
  const Rgb grey = from565(readableDim(t));
  for (int i = 0; i < BLOBS; i++) {
    Rgb c = own ? hex(own->c[i]) : mix(s_bg, from565(made[i]), i == 3 ? 0.35f : 0.6f);
    c = mix(s_bg, c, 0.85f);
    for (int n = 0; n < 24 && contrast(c, grey) < 3.0f; n++) c = mix(c, s_bg, 0.08f);
    s_blob[i] = c;
  }
  s_ready = lum(s_bg) < 0.12f;             // a light theme of the owner's stays plain: this is light on dark
}

bool suits() { return s_ready; }
uint16_t readableDim(const Theme& t) { return to565(mix(from565(t.dim), from565(t.txt), 0.45f)); }

uint8_t speed() {
  if (s_speed < 0) {
    s_speed = 1;
    Preferences p;
    if (p.begin("inw-fx", true)) { s_speed = min<int>(p.getUChar("flowspd", 1), SPEEDS - 1); p.end(); }
  }
  return s_speed;
}
void setSpeed(uint8_t v) {
  s_speed = min<int>(v, SPEEDS - 1);
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putUChar("flowspd", s_speed); p.end(); }
}
// Its own NVS key, beside the other late additions to Settings > Display.
int8_t s_on = -1;                          // -1: not read yet
bool enabled() {
  if (s_on < 0) {
    s_on = 1;
    Preferences p;
    if (p.begin("inw-fx", true)) { s_on = p.getBool("flow", true); p.end(); }
  }
  return s_on;
}
void setEnabled(bool on) {
  s_on = on;
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putBool("flow", on); p.end(); }
}
bool wanted() { return s_ready && enabled() && !power::saver() && app::animationsOk(); }

void ripple(int x, int y) { add(x, y, 1.0f, 0.26f); }
void wave() { add(L::W * 0.7f, L::H + 20.0f, 0.9f, 0.24f); }
void heard() {
  static uint32_t last = 0;
  if (millis() - last < 2500) return;      // a busy mesh is a glimmer, not a strobe
  last = millis();
  add((float)random(L::W), (float)random(L::STATUS_H + 20, L::H), 0.45f, 0.13f);
}
void scrolled(int px) { s_drift += px * 0.18f / L::W; if (fabsf(s_drift) > 40) s_drift = 0; touched(); }
void touched() { s_touchedAt = millis(); }

bool lively() {
  for (const Ripple& r : s_rip) if (r.at && sinceNoted(millis(), r.at) < REACT_MS) return true;
  return false;
}
Pace pace;
void frame() {
  const uint32_t gap = millis() - s_last;
  if (pace.n++) { pace.worst = max(pace.worst, gap); pace.sum += gap; if (gap > 60) pace.late++; }
  advance();
}
uint32_t sweepMs() { return SWEEP_MS[speed()]; }

void band(const uint16_t* src, int w, int h, int y0, int rows, uint16_t* out, int x0, int x1) {
  x1 = min(x1, w);
  const float tau = s_tau;
  const float sn = sinf(tau), cs = cosf(tau), hh = (float)h / w;    // heights are in screen widths, so blobs are round
  // The drift goes round too: the blobs repeat down an endless page.
  auto wrap = [&](float y) { const float span = hh * 1.9f; float d = y * hh / 0.75f; d += span * roundf((s_shown + hh / 2 - d) / span); return d; };
  const Blob bl[BLOBS] = {
    { 0.18f + 0.16f * cs, wrap(0.12f + 0.12f * sn), 1.6f / (0.34f * 0.34f) },
    { 0.85f + 0.12f * sinf(tau + 1), wrap(0.22f + 0.14f * cs), 1.6f / (0.36f * 0.36f) },
    { 0.62f + 0.20f * cosf(tau + 2), wrap(0.68f + 0.08f * sn), 1.6f / (0.36f * 0.36f) },
    { 0.10f + 0.12f * sinf(tau + 3), wrap(0.62f + 0.10f * cosf(tau + 1)), 1.6f / (0.32f * 0.32f) },
  };
  static Cell line[2][MAX_COLS];
  static float bendY[MAX_COLS];
  const int first = x0 / CELL, cols = min((x1 + CELL - 1) / CELL + 1, MAX_COLS);
  for (int c = first; c < cols; c++) {
    const float X = (float)(c * CELL) / w;
    bendY[c] = 0.09f * sinf(4.6f * X - tau) + 0.05f * cosf(8.0f * X + tau + 2);
  }
  Cell *a = line[0], *b = line[1];
  int cy = -1;
  const uint16_t key = s_key, focusKey = s_focusKey;
  const int32_t fr = (int32_t)(s_focus.r * 256), fg = (int32_t)(s_focus.g * 256), fb = (int32_t)(s_focus.b * 256);
  for (int j = 0; j < rows; j++) {
    const int y = y0 + j, c0 = y / CELL, f = y % CELL;
    if (c0 != cy) {
      if (cy >= 0) { Cell* t = a; a = b; b = t; }
      else cells(a, first, cols, c0 * CELL, w, h, bl, tau, bendY);
      cells(b, first, cols, (c0 + 1) * CELL, w, h, bl, tau, bendY);
      cy = c0;
    }
    const uint16_t* s = src + (size_t)y * w;
    uint16_t* d = out + (size_t)j * (x1 - x0) - x0;
    const uint16_t* by = BAYER[y & 3];
    const Cell &a0 = a[first], &b0 = b[first];
    int32_t r1 = a0.r + (b0.r - a0.r) * f / CELL, g1 = a0.g + (b0.g - a0.g) * f / CELL, u1 = a0.b + (b0.b - a0.b) * f / CELL;
    for (int c = first, x = x0; x < x1; c++) {
      int32_t r = r1, g = g1, u = u1;
      const Cell &p = a[c + 1], &q = b[c + 1];
      r1 = p.r + (q.r - p.r) * f / CELL; g1 = p.g + (q.g - p.g) * f / CELL; u1 = p.b + (q.b - p.b) * f / CELL;
      const int32_t dr = (r1 - r) / CELL, dg = (g1 - g) / CELL, du = (u1 - u) / CELL;
      for (const int end = min(x1, x + CELL); x < end; x++, r += dr, g += dg, u += du) {
        const uint16_t v = s[x];
        if (v == key) d[x] = pack(r, g, u, by[x & 3]);
        else if (v == focusKey) d[x] = pack(fr + (r - fr) * 5 / 16, fg + (g - fg) * 5 / 16, fb + (u - fb) * 5 / 16, by[x & 3]);
        else d[x] = v;
      }
    }
  }
}

void bake(uint16_t* px, int w, int h) {
  static uint16_t* part = nullptr;            // a row of cells at a time
  if (!part) part = (uint16_t*)malloc((size_t)w * 2 * CELL);
  if (!part || !px) return;
  for (int y = L::STATUS_H; y < h; y += CELL) {
    const int n = min(CELL, h - y);
    band(px, w, h, y, n, part);
    memcpy(px + (size_t)y * w, part, (size_t)w * 2 * n);
  }
}

}
