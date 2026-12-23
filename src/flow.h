// The colours that drift behind the screens (Settings > Display > flowing background).
//
// Nothing draws them into a screen. The picture is drawn as always, on the theme's plain
// background, and on its way to the panel the pixels that are exactly that background
// become the flow (band). So text, bubbles and icons are never covered, a moving background
// needs no screen drawn again, and turning it off is the old picture to the bit.
//
// It goes out in bands a few milliseconds each, each with the colours of its own moment:
// they drift so slowly that no seam shows, and the radio and the card, on the same bus,
// never wait for a whole frame. The status bar stays plain: its icons are drawn straight
// on the panel.
#pragma once
#include <Arduino.h>
#include "theme.h"

namespace flow {

constexpr int BAND = 12;                   // rows sent at a time
constexpr uint32_t REACT_MS = 1600;        // how long a ripple lives

void theme(const Theme& t, uint8_t id);    // the palette: a built-in theme's own, or made from its colours
bool enabled();                            // the switch in Settings > Display
void setEnabled(bool on);
constexpr uint8_t SPEEDS = 4;              // calm, normal, fast, wild
uint8_t speed();
void setSpeed(uint8_t v);
bool wanted();                             // the switch, battery saver, a theme it suits, the screen on
bool suits();                              // dark enough a theme for it
uint16_t readableDim(const Theme& t);      // the grey text, lifted to stay readable on the brightest patch

// What it reacts to. Coordinates are the screen's.
void ripple(int x, int y);                 // a message came in there
void wave();                               // one was sent: up from the typing box
void heard();                              // the radio heard a node: faint, somewhere
void scrolled(int px);                     // a list moved: the colours follow, slower
void touched();                            // someone is using it: full pace again

bool lively();                             // something above is still playing
uint32_t sweepMs();                        // how often the whole screen should have been renewed

// The colours go on to now. Only as a whole picture is about to be sent: rows sent by
// themselves in between are made with the colours the others already have.
void frame();
struct Pace { uint32_t n = 0, late = 0, worst = 0, sum = 0; };
extern Pace pace;                          // how evenly it goes on (the USB "pace" prints it)
// Rows y0.. of a finished picture (RGB565 as the sprite keeps it, high byte first), copied
// to out with the flow behind them. x0, x1 (x0 a multiple of CELL): only that much of each row,
// and out holds no more than that.
constexpr int CELL = 16;                   // worked out every 16 pixels, blended between
void band(const uint16_t* src, int w, int h, int y0, int rows, uint16_t* out, int x0 = 0, int x1 = 0x7FFF);
void bake(uint16_t* px, int w, int h);     // a whole picture in place, for a screen change

}
