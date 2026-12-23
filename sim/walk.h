// The walk's own plumbing, shared by walk.cpp (the crawler) and walk_probe.cpp (what is
// measured on each frame). See walk.py for how to run it.
#pragma once
#include <Arduino.h>
#include <string>
#include <vector>
#include "ui.h"

namespace probe {
struct Issue { std::string kind, detail; };
struct Frame {
  uint64_t hash = 0;           // of the finished picture
  uint32_t calls = 0;          // rectangles, pixels and runs written to the canvas
  uint32_t pixels = 0;         // canvas pixels written (a full screen is W x H)
  uint32_t texts = 0;          // strings drawn
  double us = 0;               // this PC's time for the frame, best of three: relative only
  bool repeatable = true;      // drawn again at the same instant it came out the same
  std::vector<Issue> issues;
};
void begin();
// Draws the screen as it is now and measures it. checkText: look for text that runs off
// the screen or lies over other text.
Frame take(bool checkText = true);
extern std::string* heard;     // set: every string drawn is written down in it, a line each
std::string menuRow();         // what the lit row of the menu on top says; "": no menu
uint64_t quickHash();          // draw and hash only
bool savePng(const char* path);
}
