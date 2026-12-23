// The simulator's "display": a panel that draws nowhere but has the board's size,
// as the real one does after setRotation (the carousel sizes itself from it).
// Every screen is rendered into a sprite (the firmware's own canvas) and saved.
#pragma once
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include "board_pins.h"
#if defined(INW_M9) && !defined(TFT_ROTATION)
#define TFT_ROTATION 3   // as src/m9/display_config.h
#endif
#ifndef TFT_ROTATION
#define TFT_ROTATION 0
#endif

// Panel_NULL ignores rotation, so its size would stay 0x0. What is sent to it is kept (px, in the
// panel's byte order) so that a test can look at the panel itself and not only at the canvas.
struct SimPanel : public lgfx::Panel_NULL {
  uint16_t px[SCREEN_W * SCREEN_H] = {0};
  long sent = 0;                       // pixels sent since someone last set this to 0
  SimPanel() { _width = SCREEN_W; _height = SCREEN_H; }
  void setRotation(uint_fast8_t) override { _width = SCREEN_W; _height = SCREEN_H; }
  void setWindow(uint_fast16_t xs, uint_fast16_t ys, uint_fast16_t xe, uint_fast16_t ye) override { _xs = _x = xs; _y = ys; _xe = xe; }
  void drawPixelPreclipped(uint_fast16_t x, uint_fast16_t y, uint32_t c) override { px[y * SCREEN_W + x] = c; sent++; }
  void writeFillRectPreclipped(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, uint32_t c) override {
    for (uint_fast16_t j = y; j < y + h; j++) for (uint_fast16_t i = x; i < x + w; i++) px[j * SCREEN_W + i] = c;
    sent += (long)w * h;
  }
  void writeBlock(uint32_t c, uint32_t n) override { while (n--) { px[_y * SCREEN_W + _x] = c; if (++_x > _xe) { _x = _xs; _y++; } } }
  void writeImage(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, lgfx::pixelcopy_t* p, bool) override {
    const uint32_t sx = p->src_x32;
    sent += (long)w * h;
    for (uint_fast16_t j = 0; j < h; j++) {
      if (p->no_convert && p->transp == lgfx::pixelcopy_t::NON_TRANSP)
        memcpy(&px[(y + j) * SCREEN_W + x], (const uint16_t*)p->src_data + p->src_y * p->src_bitwidth + p->src_x, w * 2);
      else {
        int32_t pos = x; const int32_t end = x + w;
        while (end != (pos = p->fp_copy(&px[(y + j) * SCREEN_W], pos, end, p)) && end != (pos = p->fp_skip(pos, end, p)));
      }
      p->src_x32 = sx; p->src_y++;
    }
  }
private:
  uint_fast16_t _xs = 0, _xe = 0, _x = 0, _y = 0;
};

class LGFX : public lgfx::LGFX_Device {
public:
  SimPanel sim;
  LGFX() { setPanel(&sim); }
};
