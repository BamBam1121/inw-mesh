#include "ui.h"
#include "clip.h"
#include "fx.h"
#include "flow.h"
#include "app.h"
#include "statusbar.h"
#include "node.h"
#include "gps.h"
#include "logstore.h"
#include "netwifi.h"
#include "power.h"
#include "eco_power.h"
#include <time.h>
#include "emoji_data.h"
#include "regional.h"

Nav nav;
static std::vector<View*> s_graveyard;   // popped views die on the next tick, never mid-call

// ---- status bar ----------------------------------------------------------------
static uint16_t mix565(uint16_t a, uint16_t b, float f) {
  const int r = ((a >> 11) & 31) + (int)((((b >> 11) & 31) - ((a >> 11) & 31)) * f);
  const int g = ((a >> 5) & 63) + (int)((((b >> 5) & 63) - ((a >> 5) & 63)) * f);
  const int bl = (a & 31) + (int)(((b & 31) - (a & 31)) * f);
  return (uint16_t)((r << 11) | (g << 5) | bl);
}
uint16_t mixColor(uint16_t a, uint16_t b, float f) { return f <= 0 ? a : f >= 1 ? b : mix565(a, b, f); }

static constexpr int BATT_W = 20, BATT_H = 10, BATT_Y = 4;

// The battery glyph at (x, y), 22 x 10. While plugged in it shows a charge mark
// in the theme's own shape; while actually charging the fill breathes.
static void drawBatteryIcon(lgfx::LovyanGFX& d, const Theme& t, int x, int y) {
  const uint8_t pct = app::batteryPct();
  const bool plugged = app::pluggedIn(), charging = app::charging();
  d.fillRect(x - 1, y - 2, BATT_W + 5, BATT_H + 4, t.panel);
  d.drawRect(x, y, BATT_W, BATT_H, t.dim);
  d.fillRect(x + BATT_W, y + 3, 2, 4, t.dim);
  const float breath = charging ? 0.5f + 0.5f * sinf(millis() * (2.0f * PI / 1800.0f)) : 1.0f;
  uint16_t bc = power::saver() ? t.amber : pct <= 15 ? t.red : pct <= 30 ? t.amber : t.txt;
  if (plugged) {
    switch (t.style) {
      case STYLE_AURORA: {             // drift through the sky's colours
        const float h = fmodf(millis() / 4000.0f, 1.0f);
        const uint16_t a = t.green, b = t.greenDim, c = t.blue;
        bc = h < 0.33f ? mix565(a, c, h * 3) : h < 0.66f ? mix565(c, b, (h - 0.33f) * 3) : mix565(b, a, (h - 0.66f) * 3);
        break;
      }
      case STYLE_HERO:   bc = t.red; break;    // hearts refill red
      default:           bc = t.green; break;
    }
    bc = mix565(t.panel, bc, 0.35f + 0.65f * breath);
  }
  const int fw = (BATT_W - 4) * min<uint8_t>(pct, 100) / 100;
  d.fillRect(x + 2, y + 2, max(fw, plugged ? 2 : 0), BATT_H - 4, bc);
  if (!plugged) return;
  const int cx = x + BATT_W / 2, cy = y + BATT_H / 2;
  const uint16_t mark = t.white, edge = t.panel;
  switch (t.style) {
    case STYLE_BLOCKS:                  // a stepped pixel bolt
      d.fillRect(cx, cy - 4, 3, 3, edge); d.fillRect(cx - 2, cy - 1, 5, 2, edge); d.fillRect(cx - 3, cy + 1, 3, 3, edge);
      d.fillRect(cx + 1, cy - 3, 1, 2, mark); d.fillRect(cx - 1, cy - 1, 3, 1, mark); d.fillRect(cx - 2, cy + 1, 1, 2, mark);
      break;
    case STYLE_HERO:                    // a little heart
      d.fillCircle(cx - 2, cy - 1, 2, edge); d.fillCircle(cx + 2, cy - 1, 2, edge); d.fillTriangle(cx - 4, cy, cx + 4, cy, cx, cy + 4, edge);
      d.fillCircle(cx - 2, cy - 1, 1, mark); d.fillCircle(cx + 2, cy - 1, 1, mark); d.fillTriangle(cx - 3, cy, cx + 3, cy, cx, cy + 3, mark);
      break;
    case STYLE_AURORA:                  // a four-point star
      d.fillTriangle(cx, cy - 5, cx - 2, cy, cx + 2, cy, edge); d.fillTriangle(cx, cy + 5, cx - 2, cy, cx + 2, cy, edge);
      d.fillTriangle(cx - 5, cy, cx, cy - 2, cx, cy + 2, edge); d.fillTriangle(cx + 5, cy, cx, cy - 2, cx, cy + 2, edge);
      d.fillTriangle(cx, cy - 4, cx - 1, cy, cx + 1, cy, mark); d.fillTriangle(cx, cy + 4, cx - 1, cy, cx + 1, cy, mark);
      d.fillTriangle(cx - 4, cy, cx, cy - 1, cx, cy + 1, mark); d.fillTriangle(cx + 4, cy, cx, cy - 1, cx, cy + 1, mark);
      break;
    default:                            // a lightning bolt
      d.fillTriangle(cx + 2, cy - 5, cx - 3, cy + 1, cx + 1, cy + 1, edge);
      d.fillTriangle(cx - 2, cy + 5, cx + 3, cy - 1, cx - 1, cy - 1, edge);
      d.fillTriangle(cx + 1, cy - 4, cx - 2, cy + 1, cx + 1, cy + 1, mark);
      d.fillTriangle(cx - 1, cy + 4, cx + 2, cy - 1, cx - 1, cy - 1, mark);
      break;
  }
}

static int battX() { return L::W - 4 - BATT_W - 2; }

// Animates just the battery corner, straight to the panel, while plugged in.
// A full status-bar repaint every frame would cost a whole-screen push.
void animateBatteryIcon(lgfx::LovyanGFX* panel, const Theme& t) {
  static uint32_t last = 0;
  if (!panel || !app::pluggedIn() || millis() - last < 60) return;
  last = millis();
  static LGFX_Sprite s;
  if (!s.getBuffer()) { s.setColorDepth(16); if (!s.createSprite(BATT_W + 5, BATT_H + 4)) return; }
  // The sprite's (0, 0) sits at the panel's (battX() - 1, BATT_Y - 2).
  drawBatteryIcon(s, t, 1, 2);
  s.pushSprite(panel, battX() - 1, BATT_Y - 2);
}

static int s_sigX = -1;                 // where the status bar last drew the small bars; -1 = it didn't
// Four bars, short to tall, standing on y = base. Unlit ones are filled in `off`, or
// only outlined where there is a picture behind them (the lock face).
static void signalIcon(lgfx::LovyanGFX& d, int x, int base, int w, int gap, int h0, int step, uint16_t lit, uint16_t off, bool outline) {
  const uint8_t m = app::signalMask();
  for (int i = 0; i < 4; i++) {
    const int h = h0 + i * step, bx = x + i * (w + gap);
    if ((m >> i) & 1) d.fillRect(bx, base - h, w, h, lit);
    else if (outline) d.drawRect(bx, base - h, w, h, off);
    else d.fillRect(bx, base - h, w, h, off);
  }
}
// The status bar's: small is 15 px wide, large 19 and the full height of the bar.
static int smallW() { return app::signalSize() == 2 ? 19 : 15; }
static void smallSignal(lgfx::LovyanGFX& d, const Theme& t, int x, int base) {
  if (app::signalSize() == 2) signalIcon(d, x, base, 4, 1, 6, 3, t.green, t.line, false);
  else                        signalIcon(d, x, base, 3, 1, 4, 3, t.green, t.line, false);
}
void animateSignalIcon(lgfx::LovyanGFX* panel, const Theme& t) {
  static uint32_t last = 0;
  static bool was = false;
  const bool on = app::signalSize() && app::signalAnimating();
  if (!panel || s_sigX < 0 || (!on && !was) || millis() - last < 50) return;
  last = millis();
  was = on;                             // one more paint after it ends: the settled level
  static LGFX_Sprite s;
  if (!s.getBuffer()) { s.setColorDepth(16); if (!s.createSprite(20, 15)) return; }
  s.fillSprite(t.panel);
  smallSignal(s, t, 0, 15);
  s.pushSprite(panel, s_sigX, 1);
}

void drawStatusBar(lgfx::LovyanGFX& d, const Theme& t, bool withClock) {
  s_sigX = -1;
  d.setFont(&fonts::Font2);
  d.fillRect(0, 0, L::W, 17, t.panel);
  d.drawFastHLine(0, 17, L::W, t.line);
  d.setTextColor(t.green, t.panel);
  // The name the owner gave this pager; "SQUATCH" until they set one (a new
  // node is named after its key, e.g. "a1b2c3d4"). Capped so the unread badge
  // still clears the clock.
  int x = 6;
  const char* name = g_node ? g_node->prefs().node_name : "";
  char keyName[10] = "";
  if (g_node) mesh::Utils::toHex(keyName, g_node->self_id.pub_key, 4);
  if (name[0] && strcmp(name, keyName) && strcmp(name, "NONAME")) x = drawUtf8(d, name, 6, 1, 140);
  else x += d.drawString("SQUATCH", 6, 1);
  x += 8;
  const uint16_t un = app::unread();
  if (un) {
    char b[12];
    snprintf(b, sizeof(b), "%u new", un);
    const int swell = (int)lroundf(2 * motion::pop(1, un));    // one more: it pops
    d.fillRoundRect(x - swell, 2 - swell, d.textWidth(b) + 8 + 2 * swell, 13 + 2 * swell, 6 + swell, t.amber);
    d.setTextColor(inkOn(t.bg), t.amber);
    d.drawString(b, x + 4, 1);
    x += d.textWidth(b) + 14;
  }
  if (withClock && app::timeValid()) {
    const char* c = clockText(app::now());
    d.setTextColor(t.txt, t.panel);
    d.drawString(c, (L::W - d.textWidth(c)) / 2, 1);
  }
  // right side, laid out right to left
  int rx = battX();
  drawBatteryIcon(d, t, rx, BATT_Y);
  const char* bt = app::batteryText();
  rx -= d.textWidth(bt) + 4;
  d.setTextColor(t.dim, t.panel);
  d.drawString(bt, rx, 1);
  if (app::signalSize() && withClock) { // four bars, short to tall; lit by the last packet's SNR (the lock face draws its own)
    rx -= smallW() + 5;
    s_sigX = rx;
    smallSignal(d, t, rx, 16);
  }
  if (power::eco()) {                    // experimental ECO mode (Settings > Battery)
    rx -= d.textWidth("ECO") + 6;
    d.setTextColor(t.green, t.panel);
    d.drawString("ECO", rx, 1);
  }
  if (power::saver()) {
    rx -= 44;
    d.setTextColor(t.amber, t.panel);
    d.drawString("SAVER", rx, 1);
  } else if (power::holding()) {
    rx -= 30;
    d.setTextColor(t.green, t.panel);
    d.drawString("80%", rx, 1);
  }
  if (bleEnabled()) {
    rx -= 22;
    d.setTextColor(bleConnected() ? t.blue : t.dim, t.panel);
    d.drawString("BT", rx, 1);
  }
  if (wifi::enabled()) {
    rx -= 34;
    d.setTextColor(wifi::connected() ? t.green : t.dim, t.panel);
    d.drawString("WiFi", rx, 1);
  }
  if (ui_settings.gpsOn && !power::saver()) {
    rx -= 30;
    d.setTextColor(gps.hasFix() ? t.green : t.dim, t.panel);
    d.drawString("GPS", rx, 1);
  }
  if (!app::radioOk()) {
    rx -= 50;
    d.setTextColor(t.red, t.panel);
    d.drawString("NO RF", rx, 1);
  }
}

void drawLockSignal(lgfx::LovyanGFX& d, const Theme& t) {
  const uint8_t sz = app::lockSignalSize();
  if (!sz) return;
  const int w = sz == 2 ? 8 : 5, gap = sz == 2 ? 3 : 2, h0 = sz == 2 ? 10 : 6, step = sz == 2 ? 8 : 5;
  const int wide = 4 * w + 3 * gap;
  const int x = app::lockSignalLeft() ? 8 : L::W - 8 - wide;
  signalIcon(d, x, 24 + h0 + 3 * step, w, gap, h0, step, t.green, t.greenDim, true);
}

// ---- helpers ----------------------------------------------------------------------
char g_screenTitle[32] = "home";   // last header drawn: names the screen in the slow log
void drawHeader(Canvas& g, const char* title, const char* right) {
  strlcpy(g_screenTitle, title ? title : "", sizeof(g_screenTitle));
  const Theme& t = nav.theme();
  g.setFont(&fonts::Font2);
  g.setTextColor(t.green, t.bg);
  g.drawString("<", 6, L::HEAD_Y + 4);
  int rw = 0;
  char r[96] = "";
  if (right && *right) { sanitize(right, r, sizeof(r)); rw = richWidth(g, r, -1); }
  drawUtf8(g, title, 18, L::HEAD_Y + 4, L::W - 40 - rw);
  if (rw) {
    g.setTextColor(t.dim, t.bg);
    drawRich(g, r, L::W - 8 - rw, L::HEAD_Y + 4);
  }
  g.drawFastHLine(0, L::BODY_Y - 1, L::W, t.line);
}

void drawScrollbar(Canvas& g, int total, int first, int visible, int y0, int h) {
  if (total <= visible || total <= 0) return;
  const Theme& t = nav.theme();
  const int th = max(10, h * visible / total);
  const int ty = y0 + (h - th) * first / max(1, total - visible);
  g.fillRect(L::W - 3, y0, 2, h, t.line);
  g.fillRect(L::W - 3, ty, 2, th, t.greenDim);
}

void drawPill(Canvas& g, int x, int y, int w, int h, uint16_t bg, uint16_t fg, const char* text) {
  g.fillRoundRect(x, y, w, h, h / 2, bg);
  if (fg == nav.theme().bg) fg = inkOn(fg);      // words, not holes for what is behind the screen
  g.setTextColor(fg, bg);
  const int tw = min(w - 8, widthUtf8(g, text));
  drawUtf8(g, text, x + (w - tw) / 2, y + (h - 16) / 2 + 1, w - 8);
}

void drawToggle(Canvas& g, int x, int y, bool on, float at) {
  const Theme& t = nav.theme();
  if (at >= 0 && at != (on ? 1.0f : 0.0f)) {          // on its way over
    g.fillRoundRect(x, y, 30, 14, 7, mixColor(t.line, t.greenDim, at));
    g.fillCircle(x + 7 + (int)lroundf(16 * at), y + 7, 5, mixColor(t.dim, t.green, at));
    return;
  }
  g.fillRoundRect(x, y, 30, 14, 7, on ? t.greenDim : t.line);
  g.fillCircle(on ? x + 23 : x + 7, y + 7, 5, on ? t.green : t.dim);
}

// ---- emoji -------------------------------------------------------------------------
// In sanitized text an emoji we have a glyph for becomes a two-byte marker:
// 0x01 n  -> glyph n-1   (glyphs 0..253)
// 0x02 n  -> glyph n+253 (glyphs 254..)
// Everything that draws or measures user text goes through the rich* helpers
// below, which treat that pair as one 16 px image.
static int emojiIndex(uint32_t cp) {
  int lo = 0, hi = EMOJI_COUNT - 1;
  while (lo <= hi) {
    const int mid = (lo + hi) >> 1;
    if (EMOJI_CP[mid] == cp) return mid;
    if (EMOJI_CP[mid] < cp) lo = mid + 1; else hi = mid - 1;
  }
  return -1;
}

static inline bool isMarker(char c) { return c == 0x01 || c == 0x02; }
static inline int markerGlyph(const char* p) { return (uint8_t)p[0] == 0x01 ? (uint8_t)p[1] - 1 : (uint8_t)p[1] + 253; }
constexpr int EMOJI_W = 17;   // 16 px glyph + 1 px gap

void sanitize(const char* in, char* out, size_t cap) {
  size_t w = 0;
  const uint8_t* s = (const uint8_t*)in;
  auto put = [&](const char* r) { while (*r && w + 1 < cap) out[w++] = *r++; };
  auto putEmoji = [&](int idx) {
    if (w + 2 >= cap) return;
    if (idx < 254) { out[w++] = 0x01; out[w++] = (char)(idx + 1); }
    else { out[w++] = 0x02; out[w++] = (char)(idx - 253); }
  };
  while (*s && w + 1 < cap) {
    const uint8_t c = *s;
    uint32_t cp;
    int len;
    if (c < 0x80) { cp = c; len = 1; }
    else if ((c & 0xE0) == 0xC0 && s[1]) { cp = ((c & 0x1F) << 6) | (s[1] & 0x3F); len = 2; }
    else if ((c & 0xF0) == 0xE0 && s[1] && s[2]) { cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); len = 3; }
    else if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
      cp = ((uint32_t)(c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); len = 4;
    } else { s++; continue; }
    s += len;
    if (cp < 0x80) {
      if (cp == '\n' || (cp >= 0x20 && cp < 0x7F)) out[w++] = (char)cp;
      else if (cp == '\t') out[w++] = ' ';
      continue;
    }
    // Invisible joiners and modifiers: a ZWJ sequence draws as its parts.
    if (cp == 0x200D || (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0x1F3FB && cp <= 0x1F3FF) || cp == 0x20E3) continue;
    const int ei = emojiIndex(cp);
    if (ei >= 0) { putEmoji(ei); continue; }
    if (cp >= 0xC0 && cp <= 0xFF) {
      static const char* LAT = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiionooooo/ouuuuypy";
      char r[2] = { LAT[cp - 0xC0], 0 }; put(r);
    }
    else if (cp == 0xB0) put("o");
    else if (cp == 0xA0) put(" ");
    else if (cp == 0x2018 || cp == 0x2019) put("'");
    else if (cp == 0x201C || cp == 0x201D) put("\"");
    else if (cp == 0x2013 || cp == 0x2014) put("-");
    else if (cp == 0x2026) put("...");
    else if (cp == 0x2022) put("*");
    else if (cp >= 0x1F1E6 && cp <= 0x1F1FF) { char r[2] = { (char)('A' + (cp - 0x1F1E6)), 0 }; put(r); }
    else put(cp >= 0x2000 ? "*" : "?");
  }
  out[w] = 0;
}

static void blitEmoji(lgfx::LovyanGFX& g, int idx, int x, int y) {
  if (idx < 0 || idx >= EMOJI_COUNT) return;
  const uint8_t* px = EMOJI_PIX[idx];
  for (int j = 0; j < 16; j++) {
    for (int i = 0; i < 16; i++, px += 3) {
      const uint8_t a = px[2];
      if (a < 8) continue;
      const uint16_t fg = px[0] | (px[1] << 8);
      if (a > 247) { g.drawPixel(x + i, y + j, fg); continue; }
      const uint16_t bg = g.readPixel(x + i, y + j);
      const uint32_t r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * (255 - a)) / 255;
      const uint32_t gg = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (255 - a)) / 255;
      const uint32_t b = ((fg & 31) * a + (bg & 31) * (255 - a)) / 255;
      g.drawPixel(x + i, y + j, (uint16_t)((r << 11) | (gg << 5) | b));
    }
  }
}

void drawEmojiGlyph(lgfx::LovyanGFX& g, int idx, int x, int y, int scale) {
  if (scale <= 1) { blitEmoji(g, idx, x, y); return; }
  if (idx < 0 || idx >= EMOJI_COUNT) return;
  const uint8_t* px = EMOJI_PIX[idx];
  for (int j = 0; j < 16; j++)
    for (int i = 0; i < 16; i++, px += 3)
      if (px[2] >= 96) g.fillRect(x + i * scale, y + j * scale, scale, scale, (uint16_t)(px[0] | (px[1] << 8)));
}

uint16_t emojiCount() { return EMOJI_COUNT; }
uint32_t emojiCodepoint(uint16_t i) { return i < EMOJI_COUNT ? EMOJI_CP[i] : 0; }
int emojiFind(uint32_t cp) { return emojiIndex(cp); }

// Width of the first n bytes (n < 0: the whole string) of sanitized text.
int richWidth(lgfx::LovyanGFX& g, const char* s, int n) {
  if (n < 0) n = strlen(s);
  int w = 0, i = 0;
  char run[200];
  int rl = 0;
  auto flush = [&]() { if (rl) { run[rl] = 0; w += g.textWidth(run); rl = 0; } };
  while (i < n) {
    if (isMarker(s[i]) && i + 1 < n) { flush(); w += EMOJI_W; i += 2; continue; }
    if (rl < (int)sizeof(run) - 1) run[rl++] = s[i];
    i++;
  }
  flush();
  return w;
}

// Draw sanitized text; returns the x after the last glyph.
static int s_emojiDrop = 0;
void richEmojiDrop(int px) { s_emojiDrop = px; }

int drawRich(lgfx::LovyanGFX& g, const char* s, int x, int y, int n) {
  if (n < 0) n = strlen(s);
  int i = 0;
  char run[200];
  int rl = 0;
  auto flush = [&]() { if (rl) { run[rl] = 0; x += g.drawString(run, x, y); rl = 0; } };
  while (i < n) {
    if (isMarker(s[i]) && i + 1 < n) { flush(); blitEmoji(g, markerGlyph(s + i), x, y + s_emojiDrop); x += EMOJI_W; i += 2; continue; }
    if (rl < (int)sizeof(run) - 1) run[rl++] = s[i];
    i++;
  }
  flush();
  return x;
}

// Truncate sanitized text in place to fit maxW, ending in "..." when cut.
void richFit(lgfx::LovyanGFX& g, char* s, int maxW) {
  if (richWidth(g, s, -1) <= maxW) return;
  const int dots = g.textWidth("...");
  // The longest beginning that fits, looked for by halves: a letter less each time, each
  // measured from the start, was a millisecond for every long line of a list.
  int n = 0, no = strlen(s);                       // this much fits; this much doesn't
  while (no - n > 1) {
    int at = (n + no) / 2;
    if (isMarker(s[at - 1]) && !(at > 1 && isMarker(s[at - 2]))) { if (at + 1 < no) at++; else if (--at <= n) break; }    // never split a marker pair
    if (richWidth(g, s, at) + dots > maxW) no = at; else n = at;
  }
  s[n] = 0;
  strcat(s, "...");
}

int drawUtf8(lgfx::LovyanGFX& g, const char* utf8, int x, int y, int maxW) {
  char buf[260];
  sanitize(utf8, buf, sizeof(buf) - 4);
  if (maxW > 0) richFit(g, buf, maxW);
  return drawRich(g, buf, x, y);
}

int widthUtf8(lgfx::LovyanGFX& g, const char* utf8) {
  char buf[256];
  sanitize(utf8, buf, sizeof(buf));
  return richWidth(g, buf, -1);
}

int wrapText(Canvas& g, const char* text, int w, uint16_t* starts, uint8_t* lens, int maxLines) {
  int n = 0;
  const int len = strlen(text);
  int i = 0;
  char one[2] = {0, 0};
  while (i < len && n < maxLines) {
    int lineW = 0, lastSpace = -1, j = i;
    while (j < len && text[j] != '\n') {
      const bool emo = isMarker(text[j]) && j + 1 < len;
      int cw;
      if (emo) cw = EMOJI_W;
      else { one[0] = text[j]; cw = g.textWidth(one); }
      if (lineW + cw > w) break;
      lineW += cw;
      if (text[j] == ' ') lastSpace = j;
      j += emo ? 2 : 1;
    }
    int end = j;
    if (j < len && text[j] != '\n' && lastSpace > i) end = lastSpace;
    if (end == i) end = i + (isMarker(text[i]) && i + 1 < len ? 2 : 1);
    starts[n] = i;
    lens[n] = (uint8_t)min(end - i, 255);
    n++;
    i = end;
    if (i < len && (text[i] == ' ' || text[i] == '\n')) i++;
  }
  return n;
}

const char* timeAgo(uint32_t epoch) {
  static char b[12];
  if (!epoch || !app::timeValid()) return "";
  const int32_t d = (int32_t)(app::now() - epoch);
  if (d < 60) return "now";
  if (d < 3600) snprintf(b, sizeof(b), "%ldm", (long)(d / 60));
  else if (d < 86400) snprintf(b, sizeof(b), "%ldh", (long)(d / 3600));
  else if (d < 86400L * 365) snprintf(b, sizeof(b), "%ldd", (long)(d / 86400));
  else return "long ago";
  return b;
}

const char* clockText(uint32_t epoch, bool withDate) {
  static char b[24];
  const time_t t = (time_t)epoch + (time_t)regional::offsetMin(epoch) * 60;
  struct tm tm;
  gmtime_r(&t, &tm);
  char hm[10];
  if (ui_settings.clock24) snprintf(hm, sizeof(hm), "%02d:%02d", tm.tm_hour, tm.tm_min);
  else {
    int h = tm.tm_hour % 12; if (!h) h = 12;
    snprintf(hm, sizeof(hm), "%d:%02d%s", h, tm.tm_min, tm.tm_hour < 12 ? "am" : "pm");
  }
  if (withDate) {
    static const char* MON[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    snprintf(b, sizeof(b), "%s %d %s", MON[tm.tm_mon % 12], tm.tm_mday, hm);
  } else {
    strlcpy(b, hm, sizeof(b));
  }
  return b;
}

// "Mon, Sep 28": the lock face's date line (its big clock has the time).
const char* dateText(uint32_t epoch) {
  static char b[20];
  const time_t t = (time_t)epoch + (time_t)regional::offsetMin(epoch) * 60;
  struct tm tm;
  gmtime_r(&t, &tm);
  static const char* DAY[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
  static const char* MON[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
  snprintf(b, sizeof(b), "%s, %s %d", DAY[tm.tm_wday % 7], MON[tm.tm_mon % 12], tm.tm_mday);
  return b;
}

uint16_t nameColor(const char* name) {
  static const uint32_t PAL[] = { 0x6a4c93, 0x3a6b35, 0x8a5a2b, 0x2b5f8a, 0x8a2b4f, 0x2b8a7a, 0x6b6b2b, 0x4f4f8a };
  uint32_t h = 5381;
  for (const char* p = name; *p; p++) h = h * 33 + (uint8_t)*p;
  const uint32_t c = PAL[h % 8];
  return lgfx::color565((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

// A sender's name in a chat: their colour, lifted so it reads on a dark bubble. The
// built-in themes are all dark. One of the owner's own may be light, so there the
// lift is half way to the colour of the writing beside it: pale on a dark theme as
// before, and dark with the rest of the words on a light one.
uint16_t nameInk(const char* name, uint16_t ink) {
  const uint16_t c = nameColor(name);
  if (!nav.theme().own) return c | 0x8410;
  const uint16_t r = (((c >> 11) & 31) + ((ink >> 11) & 31) + 1) >> 1;
  const uint16_t g = (((c >> 5) & 63) + ((ink >> 5) & 63) + 1) >> 1;
  const uint16_t b = ((c & 31) + (ink & 31) + 1) >> 1;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

void drawAvatar(Canvas& g, int cx, int cy, int r, const char* name, uint8_t kind) {
  const Theme& t = nav.theme();
  char ini[3] = {0, 0, 0};
  const char* p = name;
  while (*p && !isalnum((unsigned char)*p)) p++;
  if (*p) {
    ini[0] = toupper((unsigned char)*p);
    const char* sp = strchr(p, ' ');
    if (sp && isalnum((unsigned char)sp[1])) ini[1] = toupper((unsigned char)sp[1]);
    else if (isalnum((unsigned char)p[1])) ini[1] = toupper((unsigned char)p[1]);
  } else ini[0] = '?';
  if (kind == 10) {                                  // channel
    g.fillCircle(cx, cy, r, t.greenDim);
    g.setTextColor(inkOn(t.bg), t.greenDim);
    g.drawString("#", cx - g.textWidth("#") / 2, cy - 8);
    return;
  }
  const uint16_t c = nameColor(name);
  if (kind == 2) {                                   // repeater: ring
    g.fillCircle(cx, cy, r, t.line);
    g.drawCircle(cx, cy, r, c);
    g.drawCircle(cx, cy, r - 1, c);
    g.setTextColor(t.txt, t.line);
  } else if (kind == 3) {                            // room: square-ish
    g.fillRoundRect(cx - r, cy - r, r * 2, r * 2, 4, c);
    g.setTextColor(t.white, c);
  } else {
    g.fillCircle(cx, cy, r, c);
    g.setTextColor(t.white, c);
  }
  g.drawString(ini, cx - g.textWidth(ini) / 2, cy - 8);
}

// ---- Nav ------------------------------------------------------------------------------
void Nav::begin(LGFX* d, Theme* t) {
  _d = d; _t = t;
  _canvas.setPsram(true);
  _canvas.setColorDepth(16);
  _canvas.createSprite(L::W, L::H);
}

// Rows of the finished picture, with the theme's colours behind them (flow.h).
void Nav::sendBand(int y, int rows, int dx) {
  uint16_t* b = _band + (_bandI ^= 1) * L::W * flow::BAND;
  flow::band((const uint16_t*)_canvas.getBuffer(), L::W, L::H, y, rows, b);
  _d->pushImageDMA(dx, y, L::W, rows, (lgfx::swap565_t*)b);    // waits for the one before
}

// The finished picture to the panel.
void Nav::sendCanvas(int dx) {
  View* v = top();
  if (!_band) _band = (uint16_t*)heap_caps_malloc((size_t)L::W * flow::BAND * 2 * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  _sentFlows = _band && v && v->flows() && flow::wanted();
  forget();
  if (!_sentFlows) { _canvas.pushSprite(_d, dx, 0); return; }
  flow::frame();
  _d->startWrite();
  _d->pushImage(dx, 0, L::W, L::STATUS_H, (lgfx::swap565_t*)_canvas.getBuffer());   // the bar stays plain
  for (int y = L::STATUS_H; y < L::H; y += flow::BAND) sendBand(y, min(flow::BAND, L::H - y), dx);
  _d->endWrite();
  _flowAt = millis();
}

// Nothing new to show: the colours go on a little, all rows at once. (A few rows on each pass
// of the loop left a seam wandering down the screen.)
void Nav::flowTick() {
  View* v = top();
  if (!_sentFlows || !v || v->dirty || _statusDirty || _trans) return;
  if (!v->flows() || !flow::wanted()) { invalidate(); return; }      // switched off: the plain picture again
  if (millis() - _flowAt < flow::sweepMs()) return;
  _flowAt = millis();
  if (!_whole) forget();
  flow::frame();
  _d->startWrite();
  for (int y = L::STATUS_H; y < L::H; y += flow::BAND) sendBand(y, min(flow::BAND, L::H - y), 0);
  _d->endWrite();
  flowRounds++;
}

// Something small on its way (View::slideRows): its rows alone, drawn over the last picture
// and sent. They take the colours behind them from the same moment as the rest has.
int Nav::slideCanvas(int (&y)[4]) {
  View* v = top();
  const int n = v ? v->slideRows(y) : 0;
  return n ? drawSlide(n, y, true) : 0;
}
int Nav::drawSlide(int n, int (&y)[4], bool lies) {
  View* v = top();
  const View::Shift s = v->shifted();
  const int moved = s.y1 - s.y0 - abs(s.dy);
  if (_whole && !lies) {
    for (int i = 0; i < n; i++) learn(0, y[i * 2], L::W, y[i * 2 + 1]);
    if (s.dy) learn(0, s.y0, L::W, s.y1);
  }
  if (s.dy && moved > 0) {
    uint16_t* px = (uint16_t*)_canvas.getBuffer() + s.y0 * L::W;
    memmove(px + max(s.dy, 0) * L::W, px + max(-s.dy, 0) * L::W, (size_t)moved * L::W * 2);
  }
  for (int i = 0; i < n; i++) {
    const int y0 = y[i * 2], y1 = y[i * 2 + 1];
    _canvas.setClipRect(0, y0, L::W, y1 - y0);
    _canvas.fillRect(0, y0, L::W, y1 - y0, _t->bg);
    v->drawRows(_canvas, y0, y1);
    _canvas.clearClipRect();
  }
  if (!s.dy) return n;
  y[0] = min(y[0], s.y0);                        // all of it has changed
  y[1] = max(max(y[1], n > 1 ? y[3] : 0), s.y1);
  return 1;
}
// Rows of the canvas to the panel, as the last whole picture went.
void Nav::sendRows(int y0, int y1) {
  if (y0 < L::STATUS_H) {                        // the bar stays plain, and has icons drawn straight on the panel
    const int to = min(y1, (int)L::STATUS_H);
    _d->pushImage(0, y0, L::W, to - y0, (lgfx::swap565_t*)_canvas.getBuffer() + y0 * L::W);
    y0 = to;
  }
  if (y0 >= y1) return;
  if (_band) sendRect(0, y0, L::W, y1);
  else _d->pushImage(0, y0, L::W, y1 - y0, (lgfx::swap565_t*)_canvas.getBuffer() + y0 * L::W);
}
// A narrow place of it.
void Nav::sendPart(const View::Part& p) {
  if (!_band || _sentFlows || p.y0 < L::STATUS_H) { sendRows(p.y0, p.y1); return; }
  sendRect(p.x0, p.y0, p.x1, p.y1);
}
// The pieces `from` to `to` of a row that are not as the panel has them, a bit each. They are
// about to be, and that is noted.
static uint32_t sumOf(const uint32_t* w) {
  uint32_t h = 0;
  for (int i = 0; i < 16; i++) h = ((h << 5 | h >> 27) ^ w[i]) * 0x9E3779B1u;      // PIECE pixels
  return h;
}
uint32_t Nav::changed(int y, int from, int to) {
  const uint32_t* px = (const uint32_t*)((const uint16_t*)_canvas.getBuffer() + y * L::W) + from * (PIECE / 2);
  uint32_t m = 0;
  uint32_t* s = _sum + y * PIECES + from;
  for (int i = from; i < to; i++, px += PIECE / 2, s++) {
    const uint32_t h = sumOf(px);
    if (*s != h || !(_known[y] >> i & 1)) { m |= 1u << i; *s = h; }
  }
  _known[y] |= m;
  return m;
}
void Nav::learn(int x0, int y0, int x1, int y1) {
  if (!_sum) _sum = (uint32_t*)heap_caps_malloc(sizeof(uint32_t) * PIECES * L::H, MALLOC_CAP_SPIRAM);
  if (!_sum) return;
  const int from = x0 / PIECE, to = (x1 + PIECE - 1) / PIECE;
  const uint32_t all = ((1u << to) - 1) & ~((1u << from) - 1);
  for (int y = max(y0, (int)L::STATUS_H); y < y1; y++) if ((_known[y] & all) != all) changed(y, from, to);
}
// A place of the canvas to the panel: what the panel has already is left out, and what is left
// goes in pieces as wide as it takes, gathered in the fast memory.
void Nav::sendRect(int x0, int y0, int x1, int y1) {
  static_assert(PIECE % flow::CELL == 0, "a piece begins where a cell of the colours does");
  const int from = x0 / PIECE, to = (x1 + PIECE - 1) / PIECE;
  const uint32_t all = ((1u << to) - 1) & ~((1u << from) - 1);
  constexpr int ROOM = PIECES * flow::BAND, WASTE = 12;      // pieces: what a band holds; not worth another trip
  auto look = [&](int y) { return _sum ? changed(y, from, to) : all; };
  auto first = [](uint32_t m) { return __builtin_ctz(m); };
  auto past = [](uint32_t m) { return 32 - __builtin_clz(m); };
  uint32_t m = 0;                                // the row at y, when it has been looked at already
  for (int y = y0; y < y1;) {
    if (!m && !(m = look(y))) { y++; continue; }
    int a = first(m), b = past(m), rows = 1;
    m = 0;
    while (y + rows < y1) {
      const uint32_t n = look(y + rows);
      if (!n) break;
      const int na = min(a, first(n)), nb = max(b, past(n));
      if ((nb - na) * (rows + 1) > ROOM || (nb - na) * (rows + 1) - (b - a) * rows - (past(n) - first(n)) > WASTE) { m = n; break; }
      a = na; b = nb; rows++;
    }
    const int l = a * PIECE, w = (b - a) * PIECE;        // whole ones: another place that changed may have its other half
    uint16_t* out = _band + (_bandI ^= 1) * L::W * flow::BAND;
    const uint16_t* px = (const uint16_t*)_canvas.getBuffer();
    if (_sentFlows) flow::band(px, L::W, L::H, y, rows, out, l, l + w);
    else for (int r = 0; r < rows; r++) memcpy(out + r * w, px + (y + r) * L::W + l, w * 2);
    _d->pushImageDMA(l, y, w, rows, (lgfx::swap565_t*)out);     // waits for the one before
    y += rows;
    if (!m && y < y1) y++;                       // that one is as it was
  }
}
// A picture made in bands on its way out (View::streams). False: not that kind, now.
// The canvas has only the rows above it right after this, and no notice is kept apart in it.
bool Nav::stream() {
  View* v = top();
  if (!_band || _sentFlows || _laid || fx::active()) return false;
  const uint8_t s = v->streams();
  if (!(s & View::STREAMS)) return false;
  const uint8_t ovl = _ovlMoved;
  const bool head = (s & View::HEAD) || _statusDirty || (ovl & 1);
  const uint32_t us = micros();
  _ovlMoved = 0; _statusDirty = false;
  if (!(s & View::FRESH) && !head && !ovl) return true;
  _whole = _kept[0] = _kept[1] = false;
  forget();
  constexpr int TOP = View::STREAM_Y;
  auto laid = [&](int y0, int y1) {              // is a notice in those rows?
    return (_bannerUntil && y0 < OVL_Y1[0] && y1 > OVL_Y0[0]) || (_toastUntil && y0 < OVL_Y1[1] && y1 > OVL_Y0[1]);
  };
  _d->startWrite();
  if (head) {
    _canvas.setClipRect(0, 0, L::W, TOP);
    _canvas.fillRect(0, 0, L::W, TOP, _t->bg);
    drawBar();
    v->draw(_canvas);
    if (laid(0, TOP)) drawOverlays(_canvas);
    _canvas.clearClipRect();
    sendPart({0, 0, (int16_t)L::W, (int16_t)TOP});
  }
  if ((s & View::FRESH) || ovl) {
    v->beforeBands();
    for (int y = TOP; y < L::H; y += flow::BAND) {
      const int rows = min(flow::BAND, L::H - y);
      _bandI ^= 1;
      uint16_t* b = _band + _bandI * L::W * flow::BAND;
      Canvas& c = _bandCv[_bandI];
      if (c.getBuffer() != b) { c.setColorDepth(16); c.setBuffer(b, L::W, flow::BAND, 16); }
      c.setClipRect(0, 0, L::W, rows);
      v->band(c, y, rows);
      if (laid(y, y + rows)) {                   // over it, where it is drawn by the screen's own rows
        uint16_t* px = (uint16_t*)_canvas.getBuffer() + y * L::W;
        memcpy(px, b, (size_t)rows * L::W * 2);
        _canvas.setClipRect(0, y, L::W, rows);
        drawOverlays(_canvas);
        _canvas.clearClipRect();
        memcpy(b, px, (size_t)rows * L::W * 2);
      }
      _d->pushImageDMA(0, y, L::W, rows, (lgfx::swap565_t*)b);   // waits for the one before
    }
  }
  _d->endWrite();
  slideN++; slideUs += micros() - us;
  return true;
}
// The bar at the top, in the canvas.
void Nav::drawBar() {
  if (top()->isLock()) return;
  motion::wanted();
  drawStatusBar(_canvas, *_t);
  _barPops = motion::wanted();
}
// Rows the view says have changed, a notice on its way in or out, the bar.
bool Nav::slideTick(bool bar) {
  View* v = top();
  int y[4];
  View::Part p[View::PARTS];
  if (bar) _statusDirty = false;
  const uint8_t ovl = _ovlMoved;
  _ovlMoved = 0;
  if (!_whole || (ovl && (v->customRender() || _sentFlows != (_band && v->flows() && flow::wanted())))) {
    if (!v->slideRows(y) && !v->parts(p) && !ovl) return false;  // no picture of it to draw over
    invalidate();
    return true;
  }
  const uint32_t us = micros();
  int n = v->slideRows(y);
  const int m = n ? 0 : v->parts(p);
  if (v->dirty) { invalidate(); return false; }  // it wants a whole one after all
  if (!n && !m && !ovl && !bar) return false;
  if (n || m || ovl) drewAt = millis() | 1;
  const bool lies = _kept[0] || _kept[1] || ovl;
  if (lies) liftOverlays();
  if (n) n = drawSlide(n, y, lies);
  if (!lies) for (int i = 0; i < m; i++) learn(p[i].x0, p[i].y0, p[i].x1, p[i].y1);
  for (int i = 0; i < m; i++) {
    _canvas.setClipRect(p[i].x0, p[i].y0, p[i].x1 - p[i].x0, p[i].y1 - p[i].y0);
    _canvas.fillRect(p[i].x0, p[i].y0, p[i].x1 - p[i].x0, p[i].y1 - p[i].y0, _t->bg);
    v->draw(_canvas);
    _canvas.clearClipRect();
  }
  if (bar) {
    ClipIn clip(_canvas, 0, 0, L::W, L::STATUS_H);
    _canvas.fillRect(0, 0, L::W, L::STATUS_H, _t->bg);
    drawBar();
  }
  if (lies) layOverlays();
  _d->startWrite();
  if (bar && !(ovl & 1)) sendRows(0, L::STATUS_H);
  for (int i = 0; i < n; i++) sendRows(y[i * 2], y[i * 2 + 1]);
  for (int i = 0; i < m; i++) sendPart(p[i]);
  for (int i = 0; i < 2; i++) if (ovl >> i & 1) sendRows(OVL_Y0[i], OVL_Y1[i]);
  _d->endWrite();
  slideN++; slideUs += micros() - us;
  return !_sentFlows || millis() - _flowAt < 320;       // a long turn of the wheel: the colours still move
}

// Every change of screen is animated (fx::transition): save what's showing now, and
// the next draw() animates from it to the new screen. Several changes in one frame
// (popToHome, replaceTop) make one transition, from the first picture to the last.
void Nav::beginTransition(uint8_t kind) {
  if (_trans || !_d || !top() || !app::animationsOk()) return;
  // Going forward and back can be set to change at once (Settings > Display); locking
  // and unlocking keep their animation.
  if ((kind == (uint8_t)fx::Trans::Forward || kind == (uint8_t)fx::Trans::Back) && !app::screenChangesAnimate()) return;
  Canvas* old = fx::scratch();
  if (!old) return;
  _oldFlows = _sentFlows && top()->flows();
  compose();                               // exactly what's on the panel now
  memcpy(old->getBuffer(), _canvas.getBuffer(), (size_t)L::W * L::H * 2);
  _trans = kind;
}

void Nav::push(View* v) {
  if (_depth >= 12) { delete v; return; }
  if (_depth) beginTransition((uint8_t)(v->isLock() ? fx::Trans::Lock : fx::Trans::Forward));
  _stack[_depth++] = v;
  v->dirty = true;
  _statusDirty = true;
}

void Nav::pop() {
  if (_depth <= 1) return;                 // the home view is never popped
  beginTransition((uint8_t)(top()->isLock() ? fx::Trans::Unlock : fx::Trans::Back));
  s_graveyard.push_back(_stack[--_depth]);
  _stack[_depth] = nullptr;
  if (top()) top()->resume();
  _statusDirty = true;
}

void Nav::popTo(View* v) { while (_depth > 1 && top() != v) pop(); }
void Nav::popToHome() { while (_depth > 1) pop(); }

void Nav::replaceTop(View* v) {
  if (_depth > 1) {
    beginTransition((uint8_t)fx::Trans::Forward);
    s_graveyard.push_back(_stack[--_depth]);
    _stack[_depth] = nullptr;
  }
  push(v);
}

void Nav::backspace() {
  View* v = top();
  if (!v) return;
  if (!v->backspace()) pop();
}

// Toasts rise from the bottom and banners drop from the top, each with a little
// overshoot, and leave the way they came. `from`: how far in it already was when it was
// started. A new toast while the last one is still leaving comes back from there; it used
// to jump to its place.
static constexpr uint32_t OVL_IN = 240, OVL_OUT = 200;
static float overlayShow(uint32_t at, uint32_t until, float from) {
  const uint32_t now = millis();
  float s = 1;
  if (at && (int32_t)(now - at) < (int32_t)OVL_IN) {
    // Signed: `at` is millis()|1, a millisecond ahead on an even one, and the unsigned
    // difference threw that frame's overlay far off the screen.
    const float t = (int32_t)(now - at) / (float)OVL_IN;   // ease out with a small overshoot
    const float c = 1.9f;
    s = 1 + (c + 1) * powf(t - 1, 3) + c * powf(t - 1, 2);
    s = from + (1 - from) * s;
  }
  const int32_t left = (int32_t)(until - now);
  if (left < (int32_t)OVL_OUT) { const float o = 1 - max(0.0f, left / (float)OVL_OUT); s = min(s, 1 - o * o); }   // gathers speed as it goes
  return s;
}
static bool overlayMoving(uint32_t at, uint32_t until) {
  const uint32_t now = millis();
  return until && ((at && (int32_t)(now - at) < (int32_t)OVL_IN + 40) || (int32_t)(until - now) < (int32_t)OVL_OUT + 40);
}
// (Re)start one: from outside when it isn't up, from where it is when it is on its way out.
static void overlayStart(uint32_t& at, uint32_t until, float& from) {
  const bool up = until && (int32_t)(until - millis()) > 0;
  if (up && (int32_t)(until - millis()) >= (int32_t)OVL_OUT) return;   // up, or still coming in: nothing to do
  from = up ? overlayShow(at, until, from) : 0;
  at = millis() | 1;
}

void Nav::toast(const char* msg, uint16_t ms) {
  strlcpy(_toast, msg, sizeof(_toast));
  overlayStart(_toastAt, _toastUntil, _toastFrom);
  _toastUntil = millis() + ms;
  _ovlMoved |= 2;
}

void Nav::banner(const char* title, const char* text, uint16_t ms) {
  strlcpy(_bannerTitle, title, sizeof(_bannerTitle));
  sanitize(text, _bannerText, sizeof(_bannerText) - 4);
  overlayStart(_bannerAt, _bannerUntil, _bannerFrom);
  _bannerUntil = millis() + ms;
  _ovlMoved |= 1;
}

void Nav::tick() {
  for (View* v : s_graveyard) delete v;
  s_graveyard.clear();
  const uint32_t now = millis();
  if (_toastUntil && (int32_t)(now - _toastUntil) >= 0) { _toastUntil = 0; _toastAt = 0; _ovlMoved |= 2; }
  if (_bannerUntil && (int32_t)(now - _bannerUntil) >= 0) { _bannerUntil = 0; _bannerAt = 0; _ovlMoved |= 1; }
  if (overlayMoving(_toastAt, _toastUntil)) _ovlMoved |= 2;
  if (overlayMoving(_bannerAt, _bannerUntil)) _ovlMoved |= 1;
  if (now - _lastStatus > 15000) { _lastStatus = now; _statusDirty = true; }
  if (_barPops) _statusDirty = true;
  if (top()) top()->tick();
  // An effect running: redraw every frame until it's done (and once more after).
  static bool fxWas = false;
  const bool fxNow = fx::active();
  if (fxNow || fxWas) invalidate();
  fxWas = fxNow;
}

void Nav::compose(bool overlays) {
  View* v = top();
  if (!v || !_d) return;
  _whole = false;
  _kept[0] = _kept[1] = false;
  _canvas.clearClipRect();
  _canvas.fillScreen(_t->bg);
  if (!v->isLock()) drawStatusBar(_canvas, *_t);
  v->draw(_canvas);
  if (overlays) drawOverlays(_canvas);
}

// For what plays with the picture on the panel itself (the screen going off or coming on):
// plain, the background jumped to its flat colour as it began.
Canvas& Nav::asShown() {
  if (top() && top()->flows() && flow::wanted()) flow::bake((uint16_t*)_canvas.getBuffer(), L::W, L::H);
  return canvas();
}

// The notices over the finished picture, the rows they can reach kept as they are without them.
constexpr int Nav::OVL_Y0[2], Nav::OVL_Y1[2];
void Nav::layOverlays() {
  const bool up[2] = {_bannerUntil != 0, _toastUntil != 0};
  if (!up[0] && !up[1]) return;
  const size_t top = (size_t)OVL_Y1[0] * L::W;
  if (!_under) _under = (uint16_t*)heap_caps_malloc((top + (size_t)(L::H - OVL_Y0[1]) * L::W) * 2, MALLOC_CAP_SPIRAM);
  for (int i = 0; i < 2; i++) {
    _kept[i] = up[i] && _under;
    if (_kept[i]) memcpy(_under + (i ? top : 0), (uint16_t*)_canvas.getBuffer() + OVL_Y0[i] * L::W, (size_t)(OVL_Y1[i] - OVL_Y0[i]) * L::W * 2);
  }
  drawOverlays(_canvas);
}
void Nav::liftOverlays() {
  const size_t top = (size_t)OVL_Y1[0] * L::W;
  for (int i = 0; i < 2; i++) {
    if (_kept[i]) memcpy((uint16_t*)_canvas.getBuffer() + OVL_Y0[i] * L::W, _under + (i ? top : 0), (size_t)(OVL_Y1[i] - OVL_Y0[i]) * L::W * 2);
    _kept[i] = false;
  }
}

void Nav::drawOverlays(lgfx::LovyanGFX& g) {
  const Theme& t = *_t;
  g.setFont(&fonts::Font2);
  // Corners and edges follow the theme: square for Blocks, a gold double edge for
  // Hero, an aurora edge for Aurora.
  const int rad = t.style == STYLE_BLOCKS ? 0 : 8;
  auto edge = [&](int x, int y, int w, int h, int r) {
    g.drawRoundRect(x, y, w, h, r, t.green);
    if (t.style == STYLE_HERO) g.drawRoundRect(x + 2, y + 2, w - 4, h - 4, r > 2 ? r - 2 : 0, t.amber);
    if (t.style == STYLE_AURORA) { g.drawRoundRect(x - 1, y - 1, w + 2, h + 2, r + 1, t.blue); g.drawRoundRect(x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 0, t.greenDim); }
  };
  if (_bannerUntil) {
    const int h = 42;
    const int y = 20 - (int)((1 - overlayShow(_bannerAt, _bannerUntil, _bannerFrom)) * (h + 26));
    g.fillRoundRect(6, y, L::W - 12, h, rad, t.panel);
    edge(6, y, L::W - 12, h, rad);
    g.setTextColor(t.green, t.panel);
    drawUtf8(g, _bannerTitle, 16, y + 4, L::W - 36);
    g.setTextColor(t.txt, t.panel);
    char line[100];
    strlcpy(line, _bannerText, sizeof(line) - 4);
    richFit(g, line, L::W - 36);
    drawRich(g, line, 16, y + 22);
  }
  if (_toastUntil) {
    // One line if it fits; one too wide for the screen breaks at the space nearest its
    // middle instead of running off both edges.
    char a[sizeof(_toast)], b[sizeof(_toast)] = "";
    strlcpy(a, _toast, sizeof(a));
    if (g.textWidth(_toast) > L::W - 44) {
      const int n = strlen(a);
      int cut = -1;
      for (int i = 0; i < n; i++)
        if (a[i] == ' ' && (cut < 0 || abs(i - n / 2) < abs(cut - n / 2))) cut = i;
      if (cut > 0) { strlcpy(b, a + cut + 1, sizeof(b)); a[cut] = 0; }
    }
    const int h = b[0] ? 40 : 22;
    const int w = min(L::W - 20, max((int)g.textWidth(a), (int)g.textWidth(b)) + 24);
    const int x = (L::W - w) / 2;
    const int y = L::H - 6 - h + (int)((1 - overlayShow(_toastAt, _toastUntil, _toastFrom)) * (h + 12));
    const int r = t.style == STYLE_BLOCKS ? 0 : 11;
    g.fillRoundRect(x, y, w, h, r, t.greenDim);
    if (t.style != STYLE_INW) edge(x, y, w, h, r);
    g.setTextColor(t.white, t.greenDim);
    g.drawString(a, x + (w - g.textWidth(a)) / 2, y + 3);
    if (b[0]) g.drawString(b, x + (w - g.textWidth(b)) / 2, y + 21);
  }
}

void Nav::draw() {
  View* v = top();
  if (!v || !_d) return;
  if (_trans) {                            // a screen change: animate to it
    drewAt = millis() | 1;
    const uint8_t k = _trans;
    _trans = 0;
    Canvas* old = fx::scratch();
    // The screens without the toast or banner: a transition plays one still frame
    // of where it's going, and a toast raised on the way would sit in it half slid
    // in, cut off at the bottom edge, for the whole transition. It slides in after.
    compose(false);
    bool baked = false;
    if (old && flow::wanted()) {                      // both pictures with the colours in them, as the panel has them
      if (_oldFlows) flow::bake((uint16_t*)old->getBuffer(), L::W, L::H);
      if (v->flows()) { flow::bake((uint16_t*)_canvas.getBuffer(), L::W, L::H); baked = true; }
    }
    _sentFlows = false;                               // until the next picture: this one has them baked in
    forget();
    if (old && app::animationsOk()) fx::transition((fx::Trans)k, *old, _canvas);
    else _canvas.pushSprite(_d, 0, 0);
    if (_toastUntil) { _toastAt = millis() | 1; _toastFrom = 0; }
    if (_bannerUntil) { _bannerAt = millis() | 1; _bannerFrom = 0; }
    v->dirty = baked || _toastUntil || _bannerUntil;
    _statusDirty = false;
    return;
  }
  if (!v->dirty && stream()) return;
  // Only the bar: its own rows, when the canvas has the rest.
  const bool bar = _statusDirty && _whole && !v->isLock() && !v->customRender() && _sentFlows == (_band && v->flows() && flow::wanted());
  if (!v->dirty && (!_statusDirty || bar)) {
    if (!slideTick(bar)) flowTick();
    if (!v->dirty) return;                 // (a notice over a picture that isn't there any more: a new one, now)
  }
  drewAt = millis() | 1;
  if (v->customRender()) {
    _sentFlows = _whole = _laid = false;
    forget();
    _ovlMoved = 0;
    v->render(_statusDirty);
    v->dirty = false;
    _statusDirty = false;
    return;
  }
  // Only some rows moving (the cards on the home screen): only they are drawn and sent.
  int y0, y1;
  if (_sentFlows && !_laid && !_statusDirty && !fx::active() && (_whole || !overlayActive()) && flow::wanted() && v->movingRows(y0, y1)) {
    const uint32_t us = micros();
    const uint8_t ovl = _ovlMoved;
    _ovlMoved = 0;
    liftOverlays();
    v->drawMoving(_canvas);
    layOverlays();
    _d->startWrite();
    sendRows(y0, y1);
    for (int i = 0; i < 2; i++) if (ovl >> i & 1) sendRows(OVL_Y0[i], OVL_Y1[i]);
    _d->endWrite();
    slideN++; slideUs += micros() - us;
    v->dirty = false;
    return;
  }
  _canvas.clearClipRect();
  _canvas.fillScreen(_t->bg);
  drawBar();
  v->draw(_canvas);
  _ovlMoved = 0;
  _kept[0] = _kept[1] = false;
  layOverlays();
  const bool sparks = fx::active();
  fx::draw(_canvas);
  const int sx = fx::shakeX();                        // a failed send shakes the screen
  if (sx) _d->fillRect(sx > 0 ? 0 : L::W + sx, 0, abs(sx), L::H, _t->bg);
  _laid = sparks || sx || (_bannerUntil && !_kept[0]) || (_toastUntil && !_kept[1]);
  sendCanvas(sx);
  _whole = !_laid;
  v->dirty = false;
  _statusDirty = false;
}

// ---- MenuView ---------------------------------------------------------------------------
MenuView& MenuView::header(const String& label) {
  _rows.push_back({RowKind::Header, label, nullptr, nullptr, nullptr, nullptr});
  return *this;
}
MenuView& MenuView::action(const String& label, std::function<void()> fn) {
  _rows.push_back({RowKind::Action, label, nullptr, nullptr, fn, nullptr});
  return *this;
}
MenuView& MenuView::submenu(const String& label, std::function<void()> fn, std::function<String()> value) {
  _rows.push_back({RowKind::Submenu, label, value, nullptr, fn, nullptr});
  return *this;
}
MenuView& MenuView::value(const String& label, std::function<String()> v, std::function<void()> fn) {
  _rows.push_back({RowKind::Value, label, v, nullptr, fn, nullptr});
  return *this;
}
MenuView& MenuView::toggle(const String& label, std::function<bool()> get, std::function<void()> flip) {
  _rows.push_back({RowKind::Toggle, label, nullptr, get, flip, nullptr});
  return *this;
}
MenuView& MenuView::adjust(const String& label, std::function<String()> v, std::function<void(int)> step) {
  _rows.push_back({RowKind::Adjust, label, v, nullptr, nullptr, step});
  return *this;
}
MenuView& MenuView::info(const String& label, std::function<String()> v) {
  _rows.push_back({RowKind::Info, label, v, nullptr, nullptr, nullptr});
  return *this;
}

void MenuView::resume() {
  if (rebuild) {
    const int f = _focus, s = _scroll;
    _rows.clear();
    rebuild(*this);
    _focus = min(f, (int)_rows.size() - 1);
    _scroll = s;
  }
  if (_focus < 0) _focus = 0;
  if (!_rows.empty() && !focusable(_focus)) { moveFocus(1); if (!focusable(_focus)) moveFocus(-1); }
  dirty = true;
}

void MenuView::moveFocus(int d) {
  const int n = _rows.size();
  if (!n) return;
  // Stop at the ends instead of wrapping. A flick of the wheel arrives as several
  // detents at once, and wrapping meant an upward flick stepped past the first row
  // and reappeared at the bottom, so the top of a long menu was unreachable.
  const int dir = d >= 0 ? 1 : -1;
  for (int f = _focus + dir; f >= 0 && f < n; f += dir) {
    if (focusable(f)) { _focus = f; return; }
  }
}

void MenuView::rotate(int d) {
  if (_rows.empty()) return;
  if (_editing) {
    MenuRow& r = _rows[_focus];
    // Values go up when the wheel turns up, like a volume knob. (The wheel reports
    // "down" as positive because that is the natural direction for lists.)
    const size_t n = _rows.size();
    if (r.onAdjust) r.onAdjust(-d);
    _rollDir = -d;
    if (n != _rows.size() || _drawnScroll != _scroll) dirty = true;
    else _slide = _again = true;           // its row at once; what depends on it follows with the next refresh
    return;
  }
  if (!focusable(_focus)) { moveFocus(1); if (!focusable(_focus)) moveFocus(-1); }
  // Info rows below the last selectable one (a message's route, hops and signal)
  // could never be reached: the wheel only moved the focus, and the page only
  // scrolled to follow it. Once the focus can't go further, scroll the page.
  const int visible = (L::H - L::BODY_Y) / L::ROW_H;
  const int maxScroll = max(0, (int)_rows.size() - visible);
  const int dir = d >= 0 ? 1 : -1;
  const int focus0 = _focus, scroll0 = _scroll;
  for (int i = 0; i < abs(d); i++) {
    // Scrolled down past the focus (it is above the page): come back up to it
    // before moving it.
    if (dir < 0 && _focus < _scroll) { _scroll--; continue; }
    const int before = _focus;
    moveFocus(dir);
    if (_focus == before) _scroll = constrain(_scroll + dir, 0, maxScroll);
  }
  place();
  if (_scroll != scroll0 || _drawnScroll != _scroll) dirty = true;      // another page
  else if (_focus != focus0) _slide = true;                             // the highlight goes there
}

// Follow the focus only when it has moved. Past the last selectable row the wheel
// scrolls the page on its own (rotate), and snapping back here would undo that.
void MenuView::place() {
  const int visible = (L::H - L::BODY_Y) / L::ROW_H;
  if (_focus != _drawnFocus) {
    if (_focus < _scroll) _scroll = _focus;
    if (_focus >= _scroll + visible) _scroll = _focus - visible + 1;
    // Pull headers and info rows above the focus into view: focus never lands on them,
    // so without this the top of a list scrolls away and cannot be brought back.
    while (_scroll > 0 && !focusable(_scroll - 1) && _focus < _scroll + visible - 1) _scroll--;
    _drawnFocus = _focus;
  }
  _scroll = constrain(_scroll, 0, max(0, (int)_rows.size() - visible));
}

int MenuView::slideRows(int (&y)[4]) {
  if (!_slide) return 0;
  const int n = _rows.size();
  if (_drawnScroll != _scroll || _focus < 0 || _focus >= n || _lastOn >= n) { _slide = false; dirty = true; return 0; }
  const int was = _markY;
  _markY = (int)lroundf(_mark.to(L::BODY_Y + (_focus - _scroll) * L::ROW_H));
  int lo = min(was, _markY), hi = max(was, _markY) + L::ROW_H;
  auto add = [&](int row) {
    const int ry = L::BODY_Y + (row - _scroll) * L::ROW_H;
    lo = min(lo, ry); hi = max(hi, ry + L::ROW_H);
  };
  if (_rollRow != _focus) _rollAt = 0;
  const bool moved = _lastOn != _focus, easing = _knobRow >= 0 || _rollAt;
  if (was == _markY && !moved && !_again && !easing) { _slide = _mark.moving(); return 0; }
  if (moved) { add(_lastOn); add(_focus); }              // their words change colour
  if (_again || _rollAt) add(_focus);
  if (_knobRow >= 0) add(_knobRow);
  _again = false;
  _lastOn = _focus;
  y[0] = max(lo, (int)L::BODY_Y); y[1] = min(hi, (int)L::H);
  if (!moved || n <= (L::H - L::BODY_Y) / L::ROW_H) return 1;
  y[2] = L::HEAD_Y; y[3] = L::BODY_Y;                    // "3/12"
  return 2;
}

void MenuView::press() {
  if (_rows.empty()) return;
  // The focused row scrolled out of sight: bring it back rather than act on
  // something the user can't see.
  const int visible = (L::H - L::BODY_Y) / L::ROW_H;
  if (_focus < _scroll || _focus >= _scroll + visible) { _drawnFocus = -1; dirty = true; return; }
  MenuRow& r = _rows[_focus];
  if (r.kind == RowKind::Adjust) { _editing = !_editing; dirty = true; return; }
  dirty = true;
  const int at = _focus;
  const size_t n = _rows.size();
  const bool sw = r.kind == RowKind::Toggle && r.toggled, was = sw && r.toggled();
  if (r.onPress) { auto fn = r.onPress; fn(); }   // copy: fn may rebuild _rows
  if (sw && _rows.size() == n) { _knob.set(was ? 1 : 0); _knobRow = at; _slide = true; }
}

bool MenuView::backspace() {
  if (_editing) { _editing = false; dirty = true; return true; }
  return false;
}

void MenuView::key(char c) {
  if (c == '\n') { press(); return; }
  if (_editing || _rows.empty()) return;
  const char lc = tolower(c);
  const int n = _rows.size();
  for (int k = 1; k <= n; k++) {
    const int i = (_focus + k) % n;
    if (focusable(i) && _rows[i].label.length() && tolower(_rows[i].label[0]) == lc) {
      _focus = i; dirty = true; return;
    }
  }
}

void MenuView::tick() {
  if (millis() - _lastRefresh > refreshMs) { _lastRefresh = millis(); dirty = true; }
}

void MenuView::draw(Canvas& g) {
  const Theme& t = nav.theme();
  char pos[24] = "";
  const int visible = (L::H - L::BODY_Y) / L::ROW_H;
  if ((int)_rows.size() > visible) snprintf(pos, sizeof(pos), "%d/%d", _focus + 1, (int)_rows.size());
  g.setFont(&fonts::Font2);
  if (_lo < L::BODY_Y) drawHeader(g, _title.c_str(), pos);
  if (_hi <= L::BODY_Y) return;
  if (_rows.empty()) {
    g.setTextColor(t.dim, t.bg);
    g.drawString("nothing here", 18, L::BODY_Y + 10);
    return;
  }
  place();
  const bool all = _lo <= 0;
  if (all) {                                     // a whole picture: on another page the highlight is there at once
    const int to = L::BODY_Y + (_focus - _scroll) * L::ROW_H;
    if (_drawnScroll != _scroll) _mark.set(to);
    _markY = (int)lroundf(_mark.to(to));
    _slide |= _mark.moving();
    if (_knobRow < _scroll || _knobRow >= _scroll + visible) _knobRow = -1;      // out of sight: nothing would end it
    _drawnScroll = _scroll;
    _lastOn = _focus;
  }
  // The highlight lies under the rows: their words are written straight over it.
  if (_focus < (int)_rows.size() && _rows[_focus].kind != RowKind::Header && _markY < L::BODY_Y + visible * L::ROW_H) {
    g.fillRect(0, _markY, L::W, L::ROW_H, t.focus);
    g.fillRect(0, _markY, 3, L::ROW_H, t.green);
  }
  for (int i = _scroll; i < (int)_rows.size() && i < _scroll + visible; i++) {
    const MenuRow& r = _rows[i];
    const int y = L::BODY_Y + (i - _scroll) * L::ROW_H;
    const bool on = i == _focus;
    if (y >= _hi || y + L::ROW_H <= _lo) continue;
    if (r.kind == RowKind::Header) {
      g.setTextColor(t.greenDim);
      g.drawString(r.label, 10, y + 3);
      g.drawFastHLine(14 + g.textWidth(r.label), y + 11, L::W - 30 - g.textWidth(r.label), t.line);
      continue;
    }
    g.setTextColor(r.kind == RowKind::Info ? t.dim : (on ? t.green : t.txt));
    drawUtf8(g, r.label.c_str(), 12, y + 2, L::W - 170);
    const int rx = L::W - 12;
    switch (r.kind) {
      case RowKind::Toggle:
      {
        const bool set = r.toggled && r.toggled();
        const float knob = i == _knobRow ? _knob.to(set ? 1 : 0, 45, 0.03f) : -1;
        if (i == _knobRow && !_knob.moving()) _knobRow = -1;
        drawToggle(g, rx - 30, y + 3, set, knob);
        break;
      }
      case RowKind::Submenu: {
        String v = r.value ? r.value() : String();
        g.setTextColor(t.dim);
        g.drawString(">", rx - 6, y + 2);
        if (v.length()) drawUtf8(g, v.c_str(), rx - 14 - widthUtf8(g, v.c_str()), y + 2);
        break;
      }
      case RowKind::Value: case RowKind::Adjust: case RowKind::Info: {
        String v = r.value ? r.value() : String();
        // A long one (a name, a quick reply, a note) is cut short, never drawn over the label.
        const int room = rx - 12 - min(L::W - 170, widthUtf8(g, r.label.c_str())) - (on && _editing ? 30 : 0) - 12;
        if (g.textWidth(v) > room) {
          char cut[96];
          sanitize(v.c_str(), cut, sizeof(cut));
          richFit(g, cut, max(room, 40));
          v = cut;
        }
        const int vw = g.textWidth(v);
        // The number being stepped rolls over to the new one.
        float roll = 1;
        if (on && r.kind == RowKind::Adjust) {
          const bool fits = v.length() < sizeof(_rollNow);
          if (_rollRow != i || !fits) { _rollRow = fits ? i : -1; _rollAt = 0; strlcpy(_rollNow, v.c_str(), sizeof(_rollNow)); }
          else if (strcmp(_rollNow, v.c_str())) {
            strlcpy(_rollWas, _rollNow, sizeof(_rollWas));
            strlcpy(_rollNow, v.c_str(), sizeof(_rollNow));
            _rollAt = motion::stamp();
          }
          roll = motion::phase(_rollAt, 140);
          if (roll >= 1) _rollAt = 0; else _slide = true;
        }
        if (on && _editing) {
          g.fillRoundRect(rx - vw - 10, y + 1, vw + 14, L::ROW_H - 2, 4, t.green);
          g.setTextColor(inkOn(t.bg));
          if (roll < 1) motion::rollText(g, _rollNow, _rollWas, roll, _rollDir, rx - 3, y + 2, max(_lo, (int)L::BODY_Y), _hi);
          else g.drawString(v, rx - vw - 3, y + 2);
          g.setTextColor(t.green);
          g.drawString("<", rx - vw - 22, y + 2);
        } else {
          g.setTextColor(r.kind == RowKind::Info ? t.txt : t.dim);
          g.drawString(v, rx - vw, y + 2);
        }
        break;
      }
      default: break;
    }
  }
  drawScrollbar(g, _rows.size(), _scroll, visible, L::BODY_Y, L::H - L::BODY_Y);
}

// What is typed, large. Not Font4: it has a pound sign for "$" and a degree sign for "`",
// so a password looked wrong that was right.
static const auto& BIG = fonts::FreeSans12pt7b;

// ---- SignsView --------------------------------------------------------------------------
class SignsView : public View {
public:
  explicit SignsView(std::function<void(char)> put) : _put(put) {}
  bool wantsAllKeys() override { return true; }
  void rotate(int d) override { go(((s_at + d) % N + N) % N); }
  void press() override { pick(SIGNS[s_at]); }
  // w a s d move, as in the emoji. A sign or number the keyboard does have goes in as it is.
  void key(char c) override {
    if (c == '\n') press();
    else if (c == 'w') { if (s_at >= COLS) go(s_at - COLS); }
    else if (c == 's') { if (s_at + COLS < N) go(s_at + COLS); }
    else if (c == 'a') go(max(0, s_at - 1));
    else if (c == 'd') go(min(N - 1, s_at + 1));
    else if (c > 0x20 && c < 0x7F && !isalpha((unsigned char)c)) pick(c);
  }
  // Another one lit: the row it is in, and the one it came from.
  int slideRows(int (&y)[4]) override {
    if (s_at == _drawn) return 0;
    const int was = _drawn / COLS, now = s_at / COLS;
    _drawn = s_at;
    y[0] = TOP + min(was, now) * CH; y[1] = TOP + min(was, now) * CH + CH;
    if (was == now) return 1;
    y[2] = TOP + max(was, now) * CH; y[3] = TOP + max(was, now) * CH + CH;
    return 2;
  }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }
  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    if (_lo < L::BODY_Y) { drawHeader(g, "Signs", "press insert  wasd move"); _drawn = s_at; }
    g.setFont(&BIG);
    for (int i = 0; i < N; i++) {
      const int x = X0 + i % COLS * CW, y = TOP + i / COLS * CH;
      if (y >= _hi || y + CH <= _lo) continue;
      const bool on = i == s_at;
      g.fillRoundRect(x + 2, y + 2, CW - 4, CH - 4, 6, on ? t.green : t.panel);
      const char s[2] = { SIGNS[i], 0 };
      g.setTextColor(on ? inkOn(t.bg) : t.txt, on ? t.green : t.panel);
      g.drawString(s, x + (CW - g.textWidth(s)) / 2, y + (CH - g.fontHeight()) / 2);
    }
    g.setFont(&fonts::Font2);
  }
private:
  // The first two rows are on no key of the pager's (keyboard.h has the ones that are).
  static constexpr const char* SIGNS = "#%&<>()^[]{}\\|~`=_+-*/!?$@:;'\",.";
  static constexpr int N = 32, COLS = 8, CW = (L::W - 8) / COLS, CH = (L::H - L::BODY_Y - 8) / (N / COLS);
  static constexpr int X0 = (L::W - COLS * CW) / 2, TOP = L::BODY_Y + 4;
  void go(int to) { s_at = to; }
  void pick(char c) { auto put = _put; nav.pop(); put(c); }
  static int s_at;                               // where it was left: passwords repeat themselves
  int _drawn = 0, _lo = 0, _hi = L::H;           // the one lit in the last picture; the rows of the screen being drawn
  std::function<void(char)> _put;
};
int SignsView::s_at = 0;
void openSigns(std::function<void(char)> put) { nav.push(new SignsView(put)); }

// ---- PromptView -------------------------------------------------------------------------
void PromptView::signs() { openSigns([this](char c) { key(c); }); }     // it lies on top of this one, so this is still there

void PromptView::draw(Canvas& g) {
  const Theme& t = nav.theme();
  g.setFont(&fonts::Font2);
  if (_lo < L::BODY_Y) {
    _box = false;
    drawHeader(g, _title.c_str());
    g.setTextColor(t.dim, t.bg);
    g.drawString(_hint, 12, L::BODY_Y + 8);
  }
  const int fx = 10, fy = BOX_Y, fw = L::W - 20, fh = BOX_H;
  g.fillRoundRect(fx, fy, fw, fh, 6, t.panel);
  g.drawRoundRect(fx, fy, fw, fh, 6, t.green);
  g.setFont(&BIG);
  // A secret is starred unless it's being shown, but the character just typed stays
  // readable for a moment, as on a phone, so a caps-lock slip shows up as it happens.
  const bool hidden = _secret && !_show;
  const bool peek = hidden && _buf.length() && millis() - _typedAt < 900;
  String shown = hidden ? String() : _buf;
  if (hidden) {
    for (size_t i = 0; i + (peek ? 1 : 0) < _buf.length(); i++) shown += '*';
    if (peek) shown += _buf[_buf.length() - 1];
  }
  char safe[200], before[200];
  sanitize(shown.c_str(), safe, sizeof(safe));
  // How far along the shown text the cursor is. Starred, it is a character for a character.
  if (hidden) { before[0] = 0; _winStart = 0; }
  else sanitize(_buf.substring(0, cursorAt()).c_str(), before, sizeof(before));
  const int len = strlen(safe), sp = hidden ? min(cursorAt(), len) : min((int)strlen(before), len);
  // Keep the cursor in view (and clear of the eye): at the end, the end of the text; moved
  // back into it, with a little of what is before it.
  const int room = fw - (_secret ? 56 : 26);
  auto width = [&](int a, int b) { char part[200]; strlcpy(part, safe + a, min((size_t)(b - a + 1), sizeof(part))); return (int)g.textWidth(part); };
  int start = _cur < 0 ? 0 : min(_winStart, sp);
  while (_cur >= 0 && start > 0 && width(start, sp) < room / 3) start--;
  while (start < sp && width(start, sp) > room) start++;
  _winStart = start;
  g.setTextColor(t.white, t.panel);
  { ClipIn clip(g, fx + 8, fy, room + 6, fh); g.drawString(safe + start, fx + 10, fy + (fh - g.fontHeight()) / 2 + 1); }
  if (_caret) g.fillRect(fx + (_cur < 0 ? 12 : 9) + width(start, sp), fy + 8, _cur < 0 ? 3 : 2, 21, t.green);
  g.setFont(&fonts::Font2);
  char cnt[16];
  snprintf(cnt, sizeof(cnt), "%u/%u", (unsigned)_buf.length(), (unsigned)_maxLen);
  g.setTextColor(t.dim, t.bg);
  g.drawString(cnt, L::W - 12 - g.textWidth(cnt), fy + fh + 6);
  if (_secret) {
    // The eye: open while it's shown, struck through while it's hidden.
    const int ex = fx + fw - 24, ey = fy + fh / 2;
    const uint16_t ec = _show ? t.green : t.dim;
    g.drawEllipse(ex, ey, 11, 6, ec);
    g.fillCircle(ex, ey, 3, ec);
    if (!_show) { g.drawLine(ex - 11, ey + 7, ex + 11, ey - 7, ec); g.drawLine(ex - 11, ey + 8, ex + 11, ey - 6, t.panel); }
    g.drawString(_show ? "wheel up hides it" : "wheel up shows it", 12, fy + fh + 6);
  } else if (_say.length()) {
    g.setTextColor(_fine ? t.green : t.amber, t.bg);
    drawUtf8(g, _say.c_str(), 12, fy + fh + 6, L::W - 40 - g.textWidth(cnt));
  }
  g.setTextColor(t.dim, t.bg);
  g.drawString("wheel down: every sign, like # < > ^ %", 12, L::H - 60);
  if (clip::has()) g.drawString("hold the wheel to paste what you copied", 12, L::H - 40);
  g.drawString("enter saves  -  backspace on empty cancels  -  hold orange for 123", 12, L::H - 20);
}

// Up shows a secret or hides it; down leads to the signs no key has.
void PromptView::rotate(int d) {
  if (d > 0) { signs(); return; }
  if (!_secret) return;
  _show = !_show;
  _box = true;
}

void PromptView::key(char c) {
  if (c == '\n') { commit(); return; }
  if ((uint8_t)c < 0x20 || (uint8_t)c > 0x7E || _buf.length() >= _maxLen) return;
  const int at = cursorAt();
  if (_cur < 0) _buf += c;
  else { _buf = _buf.substring(0, at) + c + _buf.substring(at); _cur = at + 1; }
  _spaceAt = c == ' ' ? at : -1;
  _caret = true;
  _typedAt = _cur < 0 ? millis() : 0;            // the character just typed shows only at the end
  check();
}

bool PromptView::backspace() {
  if (!_buf.length()) return false;
  const int at = cursorAt();
  if (!at) return true;                          // nothing before the cursor: the box stays
  int n = at - 1;                                // a whole character: a name's emoji is 4 bytes
  while (n > 0 && ((uint8_t)_buf[n] & 0xC0) == 0x80) n--;
  _buf.remove(n, at - n);
  if (_cur >= 0) _cur = n;
  _caret = true;
  _typedAt = 0;
  check();
  return true;
}

void PromptView::check() {
  _say = ""; _fine = true;
  if (live) _fine = live(_buf, _say);
  _box = true;
}

bool PromptView::holds() { return clip::has(); }

bool PromptView::moveCursor(int steps, bool firstOfHold) {
  if (!steps || !_buf.length()) return false;
  int at = cursorAt();
  if (firstOfHold && _spaceAt >= 0 && _spaceAt < (int)_buf.length() && _buf[_spaceAt] == ' ') {
    _buf.remove(_spaceAt, 1);                            // the space that started the hold
    if (at > _spaceAt) at--;
  }
  _spaceAt = -1;
  const int n = _buf.length();
  for (; steps < 0 && at > 0; steps++) { at--; while (at > 0 && ((uint8_t)_buf[at] & 0xC0) == 0x80) at--; }
  for (; steps > 0 && at < n; steps--) { at++; while (at < n && ((uint8_t)_buf[at] & 0xC0) == 0x80) at++; }
  _cur = at >= n ? -1 : at;
  _caret = true; _blink = millis();
  _typedAt = 0;
  check();
  return true;
}

void PromptView::paste() {
  if (!clip::has()) { nav.toast("nothing copied yet"); return; }
  const String s = clip::line();
  if (_buf.length() + s.length() > _maxLen) { nav.toast("what you copied is too long for this"); return; }
  const int at = cursorAt();
  _buf = _buf.substring(0, at) + s + _buf.substring(at);
  if (_cur >= 0) _cur = at + s.length();
  _typedAt = 0;
  check();
}

void PromptView::tick() {
  if (millis() - _blink > 500) { _blink = millis(); _caret = !_caret; _box = true; }
  if (_typedAt && millis() - _typedAt >= 900) { _typedAt = 0; _box = true; }   // the peek is over: star it
}

void PromptView::commit() {
  check();
  if (!_fine) { nav.toast(_say.length() ? _say.c_str() : "that can't be used"); return; }
  auto fn = _done;
  const String v = _buf;
  nav.pop();
  if (fn) fn(v);
}

// ---- ConfirmView ---------------------------------------------------------------------------
void ConfirmView::draw(Canvas& g) {
  const Theme& t = nav.theme();
  g.setFont(&fonts::Font2);
  // As tall as the text needs, and wider on a narrow screen. It used to hold three
  // lines and 160 characters whatever was asked: an update's notes ran off the end of
  // it, on the T-Deck after about a hundred characters.
  const int x = L::W < 400 ? 10 : 30, w = L::W - 2 * x;
  uint16_t st[8]; uint8_t ln[8];
  char buf[360];
  strlcpy(buf, _detail.c_str(), sizeof(buf));
  const int n = wrapText(g, buf, w - 30, st, ln, min(8, (L::H - 4 - 44 - 50) / 18));
  const int h = max(150, 44 + n * 18 + 50);
  const int y = max(2, min(36, (L::H - h) / 2));
  _x = x; _w = w; _by = y + h - 40;
  g.fillRoundRect(x, y, w, h, 10, t.panel);
  g.drawRoundRect(x, y, w, h, 10, t.amber);
  g.setTextColor(t.amber, t.panel);
  g.drawString(_q, x + (w - g.textWidth(_q)) / 2, y + 16);
  g.setTextColor(t.txt, t.panel);
  for (int i = 0; i < n; i++) {
    char line[120];
    snprintf(line, sizeof(line), "%.*s", ln[i], buf + st[i]);
    g.drawString(line, x + (w - g.textWidth(line)) / 2, y + 44 + i * 18);
  }
  const int by = y + h - 40, bw = 110;
  // No is red, Yes is green; the focused one is filled, the other keeps its colour in the text.
  const float yes = _selAt.to(_sel ? 1 : 0, 32, 0.03f);
  _slide = _selAt.moving();
  drawPill(g, x + w / 2 - bw - 10, by, bw, 26, mixColor(t.red, t.line, yes), mixColor(t.white, t.red, yes), "No");
  drawPill(g, x + w / 2 + 10, by, bw, 26, mixColor(t.line, t.green, yes), mixColor(t.green, t.bg, yes), "Yes");
}

void ConfirmView::press() {
  auto fn = _sel ? _yes : _no;       // copied: pop() below deletes this view
  nav.pop();
  if (fn) fn();
}

// ---- TextPageView ----------------------------------------------------------------------------
void TextPageView::tick() {
  if (!_last || millis() - _last > _refresh) {
    _last = millis();
    const size_t before = _lines.size();
    _lines.clear();
    _fill(_lines);
    const int visible = (L::H - L::BODY_Y - 4) / 18;
    if (_stickBottom && _lines.size() != before) _scroll = max(0, (int)_lines.size() - visible);
    dirty = true;
  }
}

void TextPageView::rotate(int d) {
  const int visible = (L::H - L::BODY_Y - 4) / 18;
  _scroll = constrain(_scroll + d, 0, max(0, (int)_lines.size() - visible));
  dirty = true;
}

void TextPageView::draw(Canvas& g) {
  const Theme& t = nav.theme();
  drawHeader(g, _title.c_str());
  const int visible = (L::H - L::BODY_Y - 4) / 18;
  g.setTextColor(t.txt, t.bg);
  if (_lines.empty()) { g.setTextColor(t.dim, t.bg); g.drawString("nothing yet", 12, L::BODY_Y + 8); }
  for (int i = 0; i < visible && _scroll + i < (int)_lines.size(); i++) {
    char safe[160];
    sanitize(_lines[_scroll + i].c_str(), safe, sizeof(safe));
    const bool dimLine = safe[0] == '#';
    g.setTextColor(dimLine ? t.greenDim : t.txt, t.bg);
    drawRich(g, dimLine ? safe + 1 : safe, 12, L::BODY_Y + 4 + i * 18);
  }
  drawScrollbar(g, _lines.size(), _scroll, visible, L::BODY_Y, L::H - L::BODY_Y);
}
