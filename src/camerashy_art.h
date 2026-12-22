// Camera Shy's pictures (camerashy.cpp): walls, ground and everyone met there, painted by
// code into squares of 64 x 64 bytes when the game opens. A byte is an ink: eight shades of
// one of the ramps below, which the game mixes from the theme's colours, darker with
// distance. Stored column by column, the way walls and figures are drawn.
#pragma once
#include <Arduino.h>
#include <math.h>
#include "camerashy_levels.h"

namespace shyart {

enum : uint8_t { MISC = 0, BARK = 8, LEAF = 16, ROCK = 24, FUR = 32, ICE = 40, CLOTH = 48, BLUE = 56, SKIN = 64, METAL = 72, EARTH = 80, INKS = 88 };
enum : uint8_t { CLEAR = 0, BLACK = 1, WHITE = 2, DARKRED = 3, RED = 4, GLOW = 5 };      // of MISC; GLOW + 0..2 shine through any distance

constexpr int N = 64;
constexpr size_t PIC = N * N;

enum : uint8_t { W_A = 0, W_B, W_C, W_GATE, W_LOCK, W_OUT, W_FLOOR, W_CEIL, WALLS };
enum : uint8_t { MAN_1 = 0, MAN_2, MAN_AIM, MAN_OFF1, MAN_OFF2, KID_1, KID_2, KID_AIM, KID_OFF1, KID_OFF2,
                 DRONE_1, DRONE_2, DRONE_OUT, BEAR_1, BEAR_2, BEAR_OUT,
                 PILE, BERRIES, KEY, PHOTO, CONE, BALL, BALLS, MUSHROOM, FERN, FIRE_1, FIRE_2, ZED, PUFF, FLARE, ARM, GRIP, PICS };

inline uint32_t hash(int x, int y, int s) {
  uint32_t v = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)s * 2246822519u;
  v = (v ^ (v >> 13)) * 1274126177u;
  return v ^ (v >> 16);
}
// Smooth noise 0..1 on a grid of gx x gy cells that meets itself at the edges.
inline float cloud(int u, int v, int gx, int gy, int s) {
  const float x = u * gx / (float)N, y = v * gy / (float)N;
  const int x0 = (int)x, y0 = (int)y;
  float fx = x - x0, fy = y - y0;
  fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
  auto at = [&](int a, int b) { return (hash(a % gx, b % gy, s) & 1023) / 1023.0f; };
  const float a = at(x0, y0) + (at(x0 + 1, y0) - at(x0, y0)) * fx, b = at(x0, y0 + 1) + (at(x0 + 1, y0 + 1) - at(x0, y0 + 1)) * fx;
  return a + (b - a) * fy;
}
inline float grain(int u, int v, int s) { return (hash(u, v, s) & 255) / 255.0f; }
inline uint8_t ink(uint8_t ramp, float l) { return ramp + (l < 0 ? 0 : l > 7 ? 7 : (int)l); }

// ---- walls ----------------------------------------------------------------------------
inline uint8_t trunks(int u, int v) {
  const int t = u / 16, c = u % 16;
  const float off = fabsf(c - 7.5f) / 8, leaf = cloud(u, v, 8, 8, 3);
  if (v < 9 + 9 * cloud(u, 0, 8, 1, 5)) return ink(LEAF, 1 + 5 * leaf + grain(u, v, 1));
  if (v > 60 - 5 * cloud(u, 0, 16, 1, 6)) return ink(LEAF, 1.5f + 4 * grain(u, v, 2));
  if (off > 0.86f) return ink(LEAF, leaf * 2);
  const float streak = cloud(u, v, 32, 5, 7 + t);
  return ink(BARK, 6.6f - off * 5 - (c > 8 ? 1 : 0) - streak * 2.2f + grain(u, v, 4) * 0.8f);
}
inline uint8_t hedge(int u, int v) {
  const float a = cloud(u, v, 9, 9, 11), b = cloud(u, v, 21, 21, 12);
  if (hash(u / 2, v / 2, 13) % 97 == 0 && v > 8 && v < 56) return RED;
  return ink(LEAF, 0.4f + 3.6f * a + 3.2f * b * b + grain(u, v, 14) - v / 40.0f);
}
inline uint8_t boulder(int u, int v, bool snow) {
  const float a = cloud(u, v, 4, 4, 21), b = cloud(u, v, 13, 13, 22), crack = fabsf(cloud(u, v, 5, 3, 23) - 0.5f);
  const float moss = 7 + 10 * cloud(u, 0, 8, 1, 24);
  if (v < moss) return snow ? ink(ICE, 5 + 2.9f * b) : ink(LEAF, 1 + 4 * b + grain(u, v, 25));
  if (crack < 0.022f) return ROCK;
  return ink(ROCK, 1.3f + 3.6f * a + 1.8f * b + (crack < 0.05f ? -1 : 0) + 0.6f * grain(u, v, 26));
}
inline uint8_t rock(int u, int v) {
  const float a = cloud(u, v, 3, 6, 31), b = cloud(u, v, 16, 11, 32), crack = fabsf(cloud(u, v, 7, 4, 33) - 0.5f);
  return crack < 0.018f ? (uint8_t)ROCK : ink(ROCK, 1 + 3.4f * a + 2 * b + 0.5f * grain(u, v, 34) - fabsf(v - 32.0f) / 40);
}
inline uint8_t crystal(int u, int v) {
  static const int8_t C[5][3] = {{14, 44, 13}, {25, 50, 9}, {45, 24, 14}, {37, 16, 8}, {53, 33, 8}};      // where, and how tall
  for (int i = 0; i < 5; i++) {
    const float dx = u - C[i][0] - (v - C[i][1]) * (i & 1 ? 0.35f : -0.3f), dy = v - C[i][1];
    const float w = C[i][2] * 0.38f;
    if (fabsf(dy) > C[i][2] || fabsf(dx) > w * min(1.0f, (C[i][2] - fabsf(dy)) / 5)) continue;
    return dx < -w * 0.2f ? ink(BLUE, 6.9f - fabsf(dy) / 9) : dx < w * 0.35f ? ink(BLUE, 5) : ink(BLUE, 3);
  }
  return rock(u, v);
}
inline uint8_t beams(int u, int v) {
  const bool post = u < 9 || u > 54, top = v < 10;
  if (abs(u - 32) < 4 && v >= 12 && v < 22) return v < 14 || v > 19 ? METAL + 2 : GLOW + (abs(u - 32) < 2 ? 2 : 1);
  if (u == 32 && v < 13) return METAL + 1;
  if (post || top) {
    const int across = post ? (u < 9 ? u : u - 55) : v;
    return ink(BARK, 5.6f - fabsf(across - 4.0f) * 0.7f - 1.6f * (post ? cloud(u, v, 32, 4, 41) : cloud(u, v, 4, 32, 42)));
  }
  const float d = sqrtf((u - 32.0f) * (u - 32) + (v - 17.0f) * (v - 17));
  const uint8_t r = rock(u, v);
  return d < 20 ? ink(ROCK, min(7.0f, (r - ROCK) + (20 - d) / 8)) : r;
}
inline uint8_t firs(int u, int v) {
  // Two firs, three skirts each, with snow along the slopes; more of them in the dark behind.
  for (int k = 0; k < 2; k++) {
    const int c = (u + (k ? 16 : 0)) % 32 - 16, y = v + (k ? 9 : 0), n = y / 22, t = y % 22;
    const float half = 1.5f + t * 0.58f + n * 1.4f, in = half - abs(c);
    if (in < 0) continue;
    if (k) return ink(LEAF, 1.1f + grain(u, v / 2, 55));
    if (t > 2 && in < 2.6f + 1.6f * grain(u / 2, v / 3, 51)) return ink(ICE, 5.3f + 1.6f * grain(u, v, 52) - (c > 0 ? 1.2f : 0));
    return t < 3 && n ? LEAF + 1 : ink(LEAF, 4.4f - abs(c) * 0.1f - (c > 0 ? 1 : 0) + 1.6f * grain(u, v / 2, 53));
  }
  return ink(LEAF, cloud(u, v, 8, 8, 54) * 1.2f);
}
inline uint8_t ice(int u, int v) {
  const float a = cloud(u, v, 5, 3, 61), crack = fabsf(cloud(u, v, 5, 6, 62) - 0.5f), sheen = ((u + v * 2 / 3) % 32) < 5 ? 1.2f : 0;
  return crack < 0.016f ? BLUE + 5 : ink(ICE, 1.1f + 2.1f * a + sheen * 0.7f + 0.5f * grain(u, v, 63) + (v < 5 ? 3 : 0));
}
inline uint8_t planks(int u, int v, bool window) {
  if (window && u >= 18 && u < 46 && v >= 16 && v < 42) {
    if (u < 21 || u > 42 || v < 19 || v > 38) return ink(BARK, 6 - (u > 42 || v > 38 ? 2 : 0));
    if (abs(u - 32) < 2 || abs(v - 29) < 1) return BARK + 3;
    return GLOW + (cloud(u, v, 6, 6, 71) > 0.55f ? 1 : 0);
  }
  const int row = v / 8, seam = v % 8, end = (row * 23 + 9) % 64;
  if (!seam) return BARK;
  if (u == end) return BARK + 1;
  if (abs(u - end) == 3 && seam == 4) return METAL + 5;
  return ink(BARK, 4.9f - (seam > 5 ? 1 : 0) - 1.9f * cloud(u, v, 6, 32, 72 + row % 3) + (hash(row, 0, 73) % 3) * 0.4f + (seam == 1 ? 0.8f : 0));
}
inline uint8_t gate(int u, int v, bool locked) {
  const int c = u % 11;
  if (locked) {                                   // the padlock
    const float d = sqrtf((u - 32.0f) * (u - 32) + (v - 26.0f) * (v - 26));
    if (v < 28 && d > 5 && d < 8.6f) return METAL + 6;
    if (abs(u - 32) < 10 && v >= 27 && v < 44) return (abs(u - 32) < 2 && v > 31 && v < 39) || (d > 5 && d < 9 && v < 34 && v > 30 && abs(u - 32) < 3) ? (uint8_t)BLACK : ink(MISC, GLOW + (u < 30 ? 1.6f : 0.4f));
  }
  if ((v > 10 && v < 18) || (v > 46 && v < 54)) return (u % 11 == 5 && (v == 14 || v == 50)) ? METAL + 7 : ink(EARTH, 5.6f - (v == 17 || v == 53 ? 3 : 0) + grain(u, v, 81));
  if (c == 0 || v < 3 + (u / 11 % 2) * 2) return BLACK;
  return ink(EARTH, 4.2f + (c < 3 ? 1 : c > 8 ? -1 : 0) - 1.5f * cloud(u, v, 32, 4, 82));
}
inline uint8_t wayOut(int u, int v) {             // a den's mouth with a light inside
  const float x = (u - 32) / 23.0f, y = (v - 66) / 54.0f, d = sqrtf(x * x + y * y);
  if (d < 1) {
    const float in = sqrtf((u - 32.0f) * (u - 32) / 150 + (v - 44.0f) * (v - 44) / 330);
    if (in < 1) return GLOW + (in < 0.45f ? 2 : in < 0.75f ? 1 : 0);
    return ink(BARK, 2.6f - d * 2.2f + (1.6f - min(in, 1.6f)) * 3);
  }
  const uint8_t r = boulder(u, v, false);
  return d < 1.14f && r >= ROCK && r < ROCK + 8 ? ink(ROCK, 5 + 2 * grain(u / 3, v / 3, 91)) : r;
}
inline uint8_t ground(int kind, int u, int v, bool roof) {
  const float a = cloud(u, v, 4, 4, 101), b = cloud(u, v, 16, 16, 102), g = grain(u, v, 103);
  if (roof) return ink(ROCK, 0.6f + 2 * a + 1.8f * b + 0.5f * g);
  if (kind == CAVE) return hash(u / 3, v / 3, 104) % 23 == 0 ? ink(ROCK, 4.6f + g) : ink(EARTH, 1.4f + 2 * a + 1.6f * b + 0.8f * g);
  if (kind == SNOW) return ink(ICE, 3.4f + 1.8f * a + 1.2f * b + (g > 0.97f ? 1.5f : 0));
  if (kind == CAMP) return a > 0.62f ? ink(LEAF, 1.6f + 2 * b + g) : ink(EARTH, 2 + 1.6f * a + 1.4f * b + 0.9f * g);
  return a < 0.3f ? ink(EARTH, 1.6f + 1.6f * b + g) : ink(LEAF, 1 + 1.5f * a + 1.9f * b + 0.9f * g);
}
inline uint8_t wall(int kind, int which, int u, int v) {
  switch (which) {
    case W_GATE: return gate(u, v, false);
    case W_LOCK: return gate(u, v, true);
    case W_OUT: return wayOut(u, v);
    case W_FLOOR: return ground(kind, u, v, false);
    case W_CEIL: return ground(kind, u, v, true);
  }
  static const uint8_t WHAT[KINDS][3] = {{0, 1, 2}, {3, 4, 5}, {6, 7, 8}, {0, 1, 9}};
  switch (WHAT[kind][which]) {
    case 0: return trunks(u, v);
    case 1: return hedge(u, v);
    case 2: return boulder(u, v, false);
    case 3: return rock(u, v);
    case 4: return crystal(u, v);
    case 5: return beams(u, v);
    case 6: return firs(u, v);
    case 7: return ice(u, v);
    case 8: return boulder(u, v, true);
  }
  return planks(u, v, true);
}
// One of its four strips (a whole wall takes the better part of a frame).
inline void paintWall(uint8_t* t, int kind, int which, int strip) {
  for (int u = strip * N / 4; u < (strip + 1) * N / 4; u++) for (int v = 0; v < N; v++) t[u * N + v] = wall(kind, which, u, v);
}

// ---- figures: round things lit from the upper left ---------------------------------------
struct Brush {
  uint8_t* t;
  void dot(int x, int y, uint8_t c) { if (x >= 0 && y >= 0 && x < N && y < N) t[x * N + y] = c; }
  // An egg shape. `flat`: how little it is shaded.
  void ball(float cx, float cy, float rx, float ry, uint8_t ramp, float light = 0, bool hairy = false) {
    for (int x = (int)(cx - rx - 1); x <= cx + rx + 1; x++) for (int y = (int)(cy - ry - 1); y <= cy + ry + 1; y++) {
      const float dx = (x - cx) / rx, dy = (y - cy) / ry;
      float d = dx * dx + dy * dy;
      if (hairy) d += 0.22f * (grain(x, y / 2, 7) - 0.4f);
      if (d > 1) continue;
      const float n = sqrtf(max(0.0f, 1 - dx * dx - dy * dy));
      const float l = 0.45f * n - 0.42f * dx - 0.5f * dy;
      dot(x, y, ink(ramp, 3.4f + 3.6f * l + light + (hairy ? 1.6f * grain(x, y / 3, 8) - 0.8f : 0.7f * grain(x, y, 9) - 0.35f)));
    }
  }
  // An arm or a leg, thick at both ends as given.
  void limb(float x0, float y0, float x1, float y1, float r0, float r1, uint8_t ramp, float light = 0, bool hairy = false) {
    const float lx = x1 - x0, ly = y1 - y0, len2 = lx * lx + ly * ly + 1e-4f;
    const float m = max(r0, r1) + 1;
    for (int x = (int)(min(x0, x1) - m); x <= max(x0, x1) + m; x++) for (int y = (int)(min(y0, y1) - m); y <= max(y0, y1) + m; y++) {
      const float k = constrain(((x - x0) * lx + (y - y0) * ly) / len2, 0.0f, 1.0f);
      const float dx = x - (x0 + lx * k), dy = y - (y0 + ly * k), r = r0 + (r1 - r0) * k;
      float d = (dx * dx + dy * dy) / (r * r);
      if (hairy) d += 0.3f * (grain(x, y / 2, 7) - 0.4f);
      if (d > 1) continue;
      dot(x, y, ink(ramp, 4.4f - 2.1f * dx / r - 1.5f * dy / r + light + (hairy ? 2 * grain(x / 2, y / 3, 8) - 1 : 0)));
    }
  }
  void box(int x, int y, int w, int h, uint8_t c) { for (int i = 0; i < w; i++) for (int j = 0; j < h; j++) dot(x + i, y + j, c); }
};

// Somebody with a camera. step: -1 or 1, a leg in front; aim: it is up at the eye; off: seen
// from behind, both arms in the air.
inline void person(uint8_t* t, bool kid, int step, bool aim, bool off) {
  Brush b{t};
  const uint8_t shirt = kid ? BLUE : CLOTH;
  const float top = kid ? 9 : 0;                  // a youngster is a head shorter
  const float hip = 42 + top * 0.4f, sh = 24 + top * 0.8f;
  for (int s = -1; s <= 1; s += 2) {              // legs, one lifted
    const float up = s == step ? 5 : 0;
    b.limb(32 + s * 4, hip, 32 + s * 5.5f, 57 - up, 4.2f, 3.2f, kid ? METAL : EARTH, off ? -1 : 0);
    b.ball(32 + s * 6.5f, 60 - up, 5, 3, BARK, 1);
  }
  if (off) {
    for (int s = -1; s <= 1; s += 2) {            // arms up, waving about
      b.limb(32 + s * 8, sh + 2, 32 + s * (15 + step * s), sh - 9, 3.4f, 2.8f, shirt);
      b.limb(32 + s * (15 + step * s), sh - 9, 32 + s * (14 + 3 * step * s), sh - 20, 2.8f, 2.3f, SKIN);
    }
  }
  b.ball(32, (sh + hip) / 2, 9.5f, (hip - sh) / 2 + 5, shirt);
  if (off && !kid) { b.ball(32, sh + 9, 8, 10, BARK, 1.5f); b.box(25, (int)sh + 8, 14, 1, BARK + 1); }      // the rucksack
  const float hy = sh - 11;
  b.ball(32, hy, 7, 8, SKIN, 0.6f);
  if (off) b.ball(32, hy - 1, 7.4f, 7.6f, BARK, -0.5f);
  else {
    b.box(28, (int)hy, 2, 2, BLACK); b.box(35, (int)hy, 2, 2, BLACK);
    b.box(30, (int)hy + 4, 5, 1, DARKRED);
  }
  if (kid) {                                      // a cap, the wrong way round
    b.ball(32, hy - 4, 7.8f, 5, CLOTH, 1);
    b.box(off ? 26 : 25, (int)hy - 3, off ? 12 : 14, 2, CLOTH + 1);
  } else {                                        // a sun hat
    b.ball(32, hy - 7, 6.5f, 4.6f, SKIN, -1.2f);
    b.ball(32, hy - 4, 12.5f, 2.8f, SKIN, 0.4f);
    b.box(26, (int)hy - 7, 13, 1, DARKRED);
  }
  if (off) return;
  if (aim) {
    for (int s = -1; s <= 1; s += 2) { b.limb(32 + s * 9, sh + 3, 32 + s * 13, sh + 8, 3.4f, 3, shirt); b.limb(32 + s * 13, sh + 8, 32 + s * 7, hy + 2, 2.8f, 2.4f, SKIN); }
    if (kid) { b.box(27, (int)hy - 7, 10, 15, BLACK); b.box(28, (int)hy - 6, 8, 12, METAL + 3); b.box(29, (int)hy - 5, 2, 2, GLOW + 2); }
    else {
      b.box(23, (int)hy - 5, 18, 11, METAL + 2); b.box(23, (int)hy - 5, 18, 2, METAL + 5); b.box(27, (int)hy - 8, 8, 3, METAL + 4);
      b.ball(32, hy + 1, 5.2f, 5.2f, METAL, 0); b.ball(32, hy + 1, 3.6f, 3.6f, BLUE, -1.5f); b.dot(31, (int)hy, WHITE); b.box(37, (int)hy - 4, 3, 2, GLOW + 2);
    }
  } else {
    b.limb(23, sh + 3, 20, sh + 13, 3.4f, 3, shirt); b.limb(20, sh + 13, 26, sh + 17, 2.6f, 2.4f, SKIN);
    b.limb(41, sh + 3, 44, sh + 13, 3.4f, 3, shirt); b.limb(44, sh + 13, 38, sh + 17, 2.6f, 2.4f, SKIN);
    if (kid) { b.box(28, (int)sh + 11, 8, 11, BLACK); b.box(29, (int)sh + 12, 6, 8, BLUE + 6); }
    else {
      for (int i = 0; i < 12; i++) { b.dot(26 + i / 3, (int)sh + 1 + i, BLACK); b.dot(38 - i / 3, (int)sh + 1 + i, BLACK); }    // its strap
      b.box(26, (int)sh + 12, 13, 9, METAL + 2); b.box(26, (int)sh + 12, 13, 2, METAL + 5); b.ball(32, sh + 17, 3.2f, 3.2f, BLUE, 0);
    }
  }
}
inline void drone(uint8_t* t, int blade, bool out) {
  Brush b{t};
  const float y = out ? 52 : 34, lean = out ? 4 : 0;
  for (int s = -1; s <= 1; s += 2) {
    const float ay = y - 5 + s * lean;
    b.limb(32, y, 32 + s * 21, ay, 2.2f, 1.8f, METAL);
    b.limb(32 + s * 21, ay + 4, 32 + s * 21, ay - 4, 1.8f, 1.6f, METAL, 1);
    const int half = out ? 9 : blade ? 10 : 5;
    b.box(32 + s * 21 - half, (int)ay - 6, half * 2 + 1, 1, METAL + (blade ? 5 : 7));
    b.limb(32 + s * 8, y + 4, 32 + s * 12, y + 11, 1.4f, 1.2f, METAL, -1);
  }
  b.ball(32, y, 11, 7, METAL, 1);
  b.ball(32, y + 5, 5, 5, METAL, -2); b.ball(32, y + 5, 3.4f, 3.4f, BLUE, out ? -3 : 1);
  if (!out) { b.dot(31, (int)y + 4, WHITE); b.box(24, (int)y - 2, 2, 2, blade ? RED : GLOW + 2); }
}
inline void bear(uint8_t* t, int step, bool out) {
  Brush b{t};
  if (out) {                                      // curled up, sound asleep
    b.ball(36, 48, 25, 15, BARK, 1, true);
    b.ball(16, 51, 12, 10, BARK, 1.4f, true);
    b.ball(9, 42, 4, 4, BARK, 0); b.ball(21, 41, 4, 4, BARK, 0);
    b.ball(11, 54, 6, 4.5f, SKIN, -0.6f); b.ball(8, 52, 2, 1.6f, MISC, -2.6f);
    b.box(13, 48, 5, 1, BLACK); b.box(6, 47, 3, 1, BLACK);
    b.limb(28, 58, 14, 60, 5, 4, BARK, 1, true);
    return;
  }
  for (int s = -1; s <= 1; s += 2) b.limb(32 + s * 10, 48, 32 + s * 11, 58 - (s == step ? 4 : 0), 8, 6.5f, BARK, 0, true);
  b.ball(32, 37, 21, 20, BARK, 1, true);
  b.ball(32, 41, 12, 13, SKIN, -1.4f, true);
  for (int s = -1; s <= 1; s += 2) {
    b.limb(32 + s * 18, 28, 32 + s * (22 + s * step), 42 - (s == step ? 0 : 7), 7, 6, BARK, 1.4f, true);      // open arms
    b.ball(32 + s * 11, 7, 5, 5, BARK, 0.6f); b.ball(32 + s * 11, 7.5f, 2.6f, 2.6f, SKIN, -1);
  }
  b.ball(32, 16, 14, 12, BARK, 1.6f, true);
  b.ball(32, 21, 7.5f, 5.5f, SKIN, -0.4f);
  b.box(30, 17, 5, 3, BLACK); b.box(32, 20, 1, 3, BLACK); b.box(29, 23, 7, 1, BLACK);
  b.box(25, 13, 3, 3, BLACK); b.box(37, 13, 3, 3, BLACK); b.dot(25, 13, WHITE); b.dot(37, 13, WHITE);
}
inline void cone(Brush& b, float cx, float cy, float rx, float ry) {
  for (int x = (int)(cx - rx); x <= cx + rx; x++) for (int y = (int)(cy - ry); y <= cy + ry; y++) {
    const float dy = (y - cy) / ry, w = sqrtf(max(0.0f, 1 - dy * dy)) * (dy < 0 ? 1 : 0.86f), dx = (x - cx) / rx;
    if (fabsf(dx) > w) continue;
    // Scales: rows of little shields, each lit along its upper edge.
    const float sz = max(2.0f, ry / 4.2f);
    // Each row's shields hang down over the next: round at the foot, dark where they part.
    float deep = 9;
    for (int row = (int)((y - cy + ry) / sz) - 1; row <= (int)((y - cy + ry) / sz); row++) {
      const float side = fabsf(fmodf((x - cx + 99) / (sz * 1.5f) + (row & 1) * 0.5f, 1) - 0.5f) * 2, in = (y - cy + ry) / sz - row + side * side * 0.75f;
      if (in < 1.35f) { deep = in; break; }
    }
    b.dot(x, y, deep > 1.12f ? BARK + 1 : ink(BARK, 6.6f - 3.2f * deep - 2.2f * dx * dx - 1.3f * dx));
  }
}

inline void paint(uint8_t* t, int which) {
  memset(t, CLEAR, PIC);
  Brush b{t};
  switch (which) {
    case MAN_1: case MAN_2: person(t, false, which == MAN_1 ? 1 : -1, false, false); break;
    case MAN_AIM: person(t, false, 0, true, false); break;
    case MAN_OFF1: case MAN_OFF2: person(t, false, which == MAN_OFF1 ? 1 : -1, false, true); break;
    case KID_1: case KID_2: person(t, true, which == KID_1 ? 1 : -1, false, false); break;
    case KID_AIM: person(t, true, 0, true, false); break;
    case KID_OFF1: case KID_OFF2: person(t, true, which == KID_OFF1 ? 1 : -1, false, true); break;
    case DRONE_1: case DRONE_2: case DRONE_OUT: drone(t, which == DRONE_2, which == DRONE_OUT); break;
    case BEAR_1: case BEAR_2: bear(t, which == BEAR_1 ? 1 : -1, false); break;
    case BEAR_OUT: bear(t, 0, true); break;
    case PILE: cone(b, 20, 48, 9, 14); cone(b, 45, 49, 9, 13); cone(b, 32, 41, 10, 17); break;
    case BERRIES:
      for (int i = 0; i < 9; i++) b.ball(20 + (i * 11) % 27, 40 + (i * 7) % 18, 5.5f, 5.5f, i % 4 == 3 ? BLUE : CLOTH, 1.5f);
      for (int i = 0; i < 9; i++) b.dot(18 + (i * 11) % 27, 38 + (i * 7) % 18, WHITE);
      b.ball(24, 34, 8, 3.4f, LEAF, 2); b.ball(40, 33, 8, 3.4f, LEAF, 1.4f);
      break;
    case KEY:
      for (int x = 0; x < N; x++) for (int y = 0; y < N; y++) {
        const float d = sqrtf((x - 32.0f) * (x - 32) + (y - 24.0f) * (y - 24));
        const bool shaft = abs(x - 32) < 3 && y > 32 && y < 58, bit = x >= 32 && x < 42 && ((y > 45 && y < 49) || (y > 52 && y < 57));
        if ((d > 6 && d < 12) || shaft || bit) t[x * N + y] = GLOW + (x + y / 2 < 44 ? 2 : 1);
      }
      break;
    case PHOTO:
      for (int x = 14; x < 50; x++) for (int y = 20; y < 60; y++) {
        const bool in = x > 17 && x < 46 && y > 23 && y < 49;
        t[x * N + y] = !in ? (uint8_t)WHITE : ink(LEAF, 1 + 3 * cloud(x, y, 8, 8, 3));
      }
      b.ball(32, 40, 6, 9, FUR, 1, true); b.ball(32, 30, 4.5f, 4.5f, FUR, 1.4f, true);      // him, a bit out of focus
      break;
    case BALLS: b.ball(19, 50, 11, 11, ICE, 2); b.ball(46, 50, 11, 11, ICE, 1.6f); b.ball(32, 35, 12, 12, ICE, 2.4f); break;
    case CONE: cone(b, 32, 32, 19, 28); break;
    case BALL: b.ball(32, 32, 24, 24, ICE, 2.2f); break;
    case MUSHROOM:
      b.limb(25, 60, 25, 46, 4, 3.4f, SKIN, 1); b.ball(25, 43, 12, 8, CLOTH, 1); b.limb(43, 61, 43, 53, 2.6f, 2.2f, SKIN, 1); b.ball(43, 50, 7.5f, 5, CLOTH, 1);
      for (int i = 0; i < 6; i++) b.box(16 + (i * 7) % 18, 38 + (i * 5) % 8, 2, 2, WHITE);
      break;
    case FERN:
      for (int k = -3; k <= 3; k++) for (float s = 0; s < 1; s += 0.03f) {
        const float x = 32 + k * 9 * s, y = 62 - (34 - abs(k) * 5) * s + 9 * s * s * abs(k) * 0.6f, w = 5.5f * (1 - s) * s * 3.4f;
        b.limb(x - w * 0.6f, y - w * 0.5f, x + w * 0.6f, y - w * 0.5f, 0.9f, 0.9f, LEAF, (k & 1) ? 1.6f : 0);
        b.dot((int)x, (int)y, LEAF + 1);
      }
      break;
    case FIRE_1: case FIRE_2:
      for (int x = 12; x < 52; x++) for (int y = 14; y < 56; y++) {
        const float w = 15 * sqrtf((y - 12) / 44.0f) * (0.75f + 0.5f * cloud((x + which * 17) % N, y, 7, 5, which)), d = fabsf(x - 32 + 3 * sinf(y * 0.2f + which * 3)) / w;
        if (d < 1) t[x * N + y] = d < 0.35f && y > 34 ? GLOW + 2 : d < 0.68f ? GLOW + 1 : y > 26 ? RED : GLOW;
      }
      b.limb(14, 59, 50, 55, 3.4f, 3.4f, BARK); b.limb(14, 55, 50, 60, 3.4f, 3.4f, BARK, 1);
      break;
    case ZED: b.box(18, 14, 28, 6, WHITE); b.box(18, 44, 28, 6, WHITE); for (int i = 0; i < 26; i++) b.box(38 - i * 18 / 26, 19 + i, 7, 2, WHITE); break;
    case PUFF: for (int i = 0; i < 8; i++) b.ball(32 + 15 * cosf(i * 0.785f), 38 + 11 * sinf(i * 0.785f), 9, 9, ICE, -0.5f); b.ball(32, 38, 12, 12, ICE, 0.5f); break;
    case FLARE:                                     // a light on the lens
      for (int x = 0; x < N; x++) for (int y = 0; y < N; y++) {
        const float ax = fabsf(x - 31.5f), ay = fabsf(y - 31.5f);
        if (ax * ay < 34 && ax + ay < 30) t[x * N + y] = ax * ay < 12 ? GLOW + 2 : GLOW + 1;
      }
      break;
    case ARM:                                       // his own, reaching in from the corner
      b.limb(62, 80, 36, 38, 18, 12, FUR, 0.2f, true);
      b.ball(32, 32, 12, 11, FUR, 0.4f, true);
      break;
    case GRIP:                                      // his fingers, round what he holds
      b.limb(43, 34, 38, 22, 4.4f, 3.4f, FUR, 0.4f, true);
      for (int i = 0; i < 4; i++) { b.limb(19 + i, 23 + i * 6, 29 + i * 1.5f, 25 + i * 5.6f, 3.5f, 3.3f, FUR, 0.9f, true); b.ball(30 + i * 1.5f, 25 + i * 5.6f, 2.6f, 2.4f, SKIN, -1); }
      break;
  }
}

}  // namespace shyart
