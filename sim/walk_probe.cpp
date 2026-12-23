// What the walk measures on every frame: a checksum, how much was drawn, and text that
// runs off the screen or lies over other text.
//
// Two hooks, neither of them in the firmware: every string passes through draw_string
// (the linker's --wrap, see build.py), and while a frame is being measured the canvas's
// pixel writer is swapped for one that counts and remembers which string each pixel
// belongs to.
#include <Arduino.h>
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#define private public
#define protected public
#include <LovyanGFX.hpp>
#include "ui.h"
#include "fx.h"
#undef private
#undef protected
#include "walk.h"
#include "walk_host.h"

extern "C" void* tdefl_write_image_to_png_file_in_memory_ex(const void* img, int w, int h, int chans, size_t* len, unsigned int level, int flip);

namespace {
struct Text {
  std::string s;
  int x, y, w, h;
  bool clipped;                // drawn inside a scrolling area
  bool box;                    // ... narrower than the screen: a text box, which scrolls sideways
  uint32_t fg = 0, lost = 0;   // its own pixels; those painted over by something else
};
std::vector<Text> s_texts;
std::vector<int16_t> s_owner;  // per pixel: the string it belongs to, -1 none
std::map<std::pair<int, int>, int> s_hits;   // (lower, upper): pixels of one string drawn over the other
bool s_on = false, s_owning = false;
int s_cur = -1;
uint32_t s_curFg = 0;
uint32_t s_calls = 0, s_pixels = 0;

void mark(int x, int y, int w, int h, uint32_t raw) {
  if (!s_owning) return;
  const bool fg = s_cur >= 0 && (raw & 0xFFFF) == (s_curFg & 0xFFFF);
  for (int j = y; j < y + h && j < L::H; j++)
    for (int i = x; i < x + w && i < L::W; i++) {
      int16_t& o = s_owner[(size_t)j * L::W + i];
      if (o >= 0 && o != s_cur) { s_texts[o].lost++; if (s_cur >= 0) s_hits[{o, s_cur}]++; }
      if (fg) { if (o != s_cur) s_texts[s_cur].fg++; o = s_cur; }
      else o = -1;
    }
}

struct CountingPanel : public lgfx::Panel_Sprite {
  using Base = lgfx::Panel_Sprite;
  void run(uint32_t len, uint32_t raw) {
    if (!s_owning) return;
    int x = _xpos, y = _ypos;
    while (len--) { mark(x, y, 1, 1, raw); if (++x > (int)_xe) { x = _xs; if (++y > (int)_ye) y = _ys; } }
  }
  void drawPixelPreclipped(uint_fast16_t x, uint_fast16_t y, uint32_t c) override { s_calls++; s_pixels++; mark(x, y, 1, 1, c); Base::drawPixelPreclipped(x, y, c); }
  void writeFillRectPreclipped(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, uint32_t c) override {
    s_calls++; s_pixels += w * h; mark(x, y, w, h, c); Base::writeFillRectPreclipped(x, y, w, h, c);
  }
  void writeBlock(uint32_t c, uint32_t n) override { s_calls++; s_pixels += n; run(n, c); Base::writeBlock(c, n); }
  void writePixels(lgfx::pixelcopy_t* p, uint32_t n, bool d) override { s_calls++; s_pixels += n; Base::writePixels(p, n, d); }
  void writeImage(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, lgfx::pixelcopy_t* p, bool d) override {
    s_calls++; s_pixels += w * h; Base::writeImage(x, y, w, h, p, d);
  }
  void writeImageARGB(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, lgfx::pixelcopy_t* p) override {
    s_calls++; s_pixels += w * h; Base::writeImageARGB(x, y, w, h, p);
  }
};
CountingPanel* s_counting = nullptr;

// Same layout, other methods: the canvas's panel object takes the counting one's vtable.
struct Swap {
  void** at; void* was;
  Swap() : at((void**)(void*)&nav.canvas()._panel_sprite), was(*at) { *at = *(void**)(void*)s_counting; }
  ~Swap() { *at = was; }
};

uint64_t hashCanvas() {
  Canvas& g = nav.canvas();
  const uint8_t* p = (const uint8_t*)g.getBuffer();
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0, n = (size_t)L::W * L::H * 2; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
  return h;
}

std::string printable(const std::string& s) {
  std::string o;
  for (unsigned char c : s) o += c < 0x20 || c >= 0x7F ? '~' : (char)c;
  if (o.size() > 60) o = o.substr(0, 57) + "...";
  return o;
}
}  // namespace

using DrawString = size_t __attribute__((thiscall)) (lgfx::LGFXBase*, const char*, int32_t, int32_t, lgfx::textdatum_t, const lgfx::IFont*);
extern DrawString realDrawString asm("___real__ZN4lgfx2v18LGFXBase11draw_stringEPKciiNS0_9textdatum11textdatum_tEPKNS0_5IFontE");
extern DrawString wrapDrawString asm("___wrap__ZN4lgfx2v18LGFXBase11draw_stringEPKciiNS0_9textdatum11textdatum_tEPKNS0_5IFontE");
size_t __attribute__((thiscall)) wrapDrawString(lgfx::LGFXBase* g, const char* s, int32_t x, int32_t y, lgfx::textdatum_t datum, const lgfx::IFont* font) {
  if (probe::heard && g == (lgfx::LGFXBase*)&nav.canvas() && s) { *probe::heard += s; *probe::heard += '\n'; }
  if (!s_on || g != (lgfx::LGFXBase*)&nav.canvas() || !s || !*s) return realDrawString(g, s, x, y, datum, font);
  Text t;
  t.s = s;
  t.w = font ? g->textWidth(s, font) : g->textWidth(s);
  t.h = g->fontHeight();
  t.x = datum & 1 ? x - t.w / 2 : datum & 2 ? x - t.w : x;
  t.y = datum & 4 ? y - t.h / 2 : datum & 8 ? y - t.h : y;
  int32_t cx, cy, cw, ch;
  g->getClipRect(&cx, &cy, &cw, &ch);
  t.clipped = cx > 0 || cy > 0 || cw < L::W || ch < L::H;
  t.box = cx > 0 || cw < L::W;
  s_texts.push_back(t);
  s_cur = (int)s_texts.size() - 1;
  s_curFg = g->getColorConverter()->convert(g->_text_style.fore_rgb888);
  const size_t r = realDrawString(g, s, x, y, datum, font);
  s_cur = -1;
  return r;
}

namespace probe {
std::string* heard = nullptr;
std::string menuRow() {
  auto* m = dynamic_cast<MenuView*>(nav.top());
  return m && m->_focus < (int)m->_rows.size() ? m->_rows[m->_focus].label.c_str() : "";
}

void begin() { s_counting = new CountingPanel(); s_owner.resize((size_t)L::W * L::H); }

uint64_t quickHash() { nav.compose(); return hashCanvas(); }

Frame take(bool checkText) {
  Frame f;
  {
    Swap sw;
    s_calls = s_pixels = 0;
    s_texts.clear(); s_hits.clear();
    std::fill(s_owner.begin(), s_owner.end(), (int16_t)-1);
    s_on = s_owning = true;
    nav.compose();
    s_on = s_owning = false;
    f.calls = s_calls; f.pixels = s_pixels; f.texts = s_texts.size();
  }
  f.hash = hashCanvas();
  f.us = 1e12;
  for (int k = 0; k < 3; k++) {
    const double t0 = host_us();
    nav.compose();
    f.us = std::min(f.us, host_us() - t0);
    if (hashCanvas() != f.hash) f.repeatable = false;
  }
  if (!checkText) return f;
  auto add = [&](const char* k, const std::string& d) { f.issues.push_back({k, d}); };
  char b[96];
  for (const Text& t : s_texts) {
    if (t.y >= L::H || t.y + t.h <= 0) continue;
    if (!t.box && (t.x < -1 || t.x + t.w > L::W + 1)) {
      snprintf(b, sizeof(b), " x %d..%d of %d, y %d", t.x, t.x + t.w, L::W, t.y);
      add("off-screen", "\"" + printable(t.s) + "\"" + b);
    }
    if (!t.clipped && t.y + t.h - 4 > L::H) {
      snprintf(b, sizeof(b), " y %d..%d of %d", t.y, t.y + t.h, L::H);
      add("cut-at-bottom", "\"" + printable(t.s) + "\"" + b);
    }
  }
  for (const auto& h : s_hits) {
    if (h.second < 6) continue;
    const Text &a = s_texts[h.first.first], &c = s_texts[h.first.second];
    if (a.s == c.s && a.x == c.x && a.y == c.y) continue;       // the same words drawn again
    snprintf(b, sizeof(b), " (%d px at %d,%d)", h.second, c.x, c.y);
    add("overlap", "\"" + printable(c.s) + "\" over \"" + printable(a.s) + "\"" + b);
  }
  // Partly painted over by something that isn't text. Toasts, banners and effects do that on purpose.
  if (!nav.overlayActive())
    for (const Text& t : s_texts)
      if (t.fg > 20 && t.lost * 100 > t.fg * 12 && t.lost * 100 < t.fg * 90) {
        snprintf(b, sizeof(b), " %u of %u px at %d,%d", (unsigned)t.lost, (unsigned)t.fg, t.x, t.y);
        add("covered", "\"" + printable(t.s) + "\"" + b);
      }
  return f;
}

bool savePng(const char* path) {
  Canvas& g = nav.canvas();
  static std::vector<uint8_t> rgb;
  rgb.resize((size_t)L::W * L::H * 3);
  uint8_t* o = rgb.data();
  for (int y = 0; y < L::H; y++)
    for (int x = 0; x < L::W; x++) {
      const uint16_t c = g.readPixel(x, y);
      *o++ = ((c >> 11) & 31) * 255 / 31; *o++ = ((c >> 5) & 63) * 255 / 63; *o++ = (c & 31) * 255 / 31;
    }
  size_t len = 0;
  void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), L::W, L::H, 3, &len, 3, 0);
  if (!png) return false;
  FILE* f = fopen(path, "wb");
  if (f) { fwrite(png, 1, len, f); fclose(f); }
  free(png);
  return f != nullptr;
}

}  // namespace probe
