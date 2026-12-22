// Slippy map from SD tiles (/tiles/{z}/{x}/{y}.jpg|png, /tiles/topo for the
// second layer) with positioned contacts on top.
//
// Keys: wheel zooms, wasd/ijkl pan, n/b step through nodes, c centres on you,
// m toggles labels, t toggles topo.

#include "app.h"
#include "fieldtools.h"
#include "node.h"
#include "dataio.h"
#include "netwifi.h"
#include <SD.h>
#include <math.h>
#include <algorithm>
#include <esp_heap_caps.h>

namespace {

constexpr int TILE = 256;
constexpr int MAP_Y = L::STATUS_H;           // map fills everything under the status bar
constexpr int MAP_H = L::H - L::STATUS_H;

double lon2x(double lon, int z) { return (lon + 180.0) / 360.0 * (1 << z) * TILE; }
double lat2y(double lat, int z) {
  const double r = lat * M_PI / 180.0;
  return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * (1 << z) * TILE;
}
double x2lon(double x, int z) { return x / ((1 << z) * TILE) * 360.0 - 180.0; }
double y2lat(double y, int z) {
  const double n = M_PI - 2.0 * M_PI * y / ((1 << z) * TILE);
  return 180.0 / M_PI * atan(0.5 * (exp(n) - exp(-n)));
}

struct TileSlot {
  int z = -1, x = 0, y = 0;
  uint8_t layer = 0;
  bool missing = false;
  uint32_t used = 0;
  lgfx::LGFX_Sprite* spr = nullptr;
};

// The card, for the map: tried at most every 20 s while it isn't there. Each try is
// a whole SD.begin - allocations, a file system registration, SPI traffic on the bus
// the screen and radio share - and with no card the map used to make one for every
// tile it looked at and every tile that came in, inside the draw.
static bool mapCard() {
  static uint32_t triedAt = 0;
  static bool tried = false;
  if (sdMounted()) return true;
  if (tried && millis() - triedAt < 20000) return false;
  tried = true;
  triedAt = millis();
  return sdMount();
}

class TileCache {
public:
  static constexpr int N = 12;
  TileSlot slots[N];
  uint8_t* fileBuf = nullptr;
  static constexpr size_t FILE_MAX = 96 * 1024;

  ~TileCache() {
    for (auto& s : slots) if (s.spr) { s.spr->deleteSprite(); delete s.spr; }
    free(fileBuf);
  }

  // In memory already (or known to be missing): get() answers at once.
  bool ready(int z, int x, int y, uint8_t layer) const {
    const int n = 1 << z;
    if (y < 0 || y >= n) return true;
    x = ((x % n) + n) % n;
    for (auto& s : slots) if (s.z == z && s.x == x && s.y == y && s.layer == layer) return true;
    return false;
  }

  // Returns the sprite, or null when there is no tile for this spot.
  lgfx::LGFX_Sprite* get(int z, int x, int y, uint8_t layer) {
    const int n = 1 << z;
    if (y < 0 || y >= n) return nullptr;
    x = ((x % n) + n) % n;
    TileSlot* victim = &slots[0];
    for (auto& s : slots) {
      if (s.z == z && s.x == x && s.y == y && s.layer == layer) {
        s.used = millis();
        return s.missing ? nullptr : s.spr;
      }
      if (s.used < victim->used) victim = &s;
    }
    victim->z = z; victim->x = x; victim->y = y; victim->layer = layer;
    victim->used = millis();
    victim->missing = !load(*victim);
    if (victim->missing && layer == 0) wifi::requestTile((uint8_t)z, x, y);
    return victim->missing ? nullptr : victim->spr;
  }

  // No card: a downloaded tile goes straight into a slot, decoded, and shows from there.
  bool put(int z, int x, int y, const uint8_t* data, size_t len, bool png) {
    TileSlot* victim = &slots[0];
    for (auto& s : slots) {
      if (s.z == z && s.x == x && s.y == y && s.layer == 0) { victim = &s; break; }
      if (s.used < victim->used) victim = &s;
    }
    if (!victim->spr) {
      victim->spr = new lgfx::LGFX_Sprite();
      victim->spr->setPsram(true);
      victim->spr->setColorDepth(16);
      if (!victim->spr->createSprite(TILE, TILE)) { delete victim->spr; victim->spr = nullptr; return false; }
    }
    victim->spr->fillScreen(0);
    const bool ok = png ? victim->spr->drawPng(data, len, 0, 0) : victim->spr->drawJpg(data, len, 0, 0);
    victim->z = z; victim->x = x; victim->y = y; victim->layer = 0;
    victim->used = millis();
    victim->missing = !ok;
    return ok;
  }

  // A tile just landed on the card: forget that we thought it was missing.
  void forget(int z, int x, int y) {
    for (auto& s : slots) if (s.z == z && s.x == x && s.y == y && s.layer == 0) { s.z = -1; s.used = 0; }
  }

private:
  bool load(TileSlot& s) {
    if (!mapCard()) return false;
    if (!fileBuf) fileBuf = (uint8_t*)heap_caps_malloc(FILE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!fileBuf) return false;
    char path[64];
    const char* base = s.layer ? "/tiles/topo" : "/tiles";
    bool png = false;
    snprintf(path, sizeof(path), "%s/%d/%d/%d.jpg", base, s.z, s.x, s.y);
    if (!SD.exists(path)) {
      snprintf(path, sizeof(path), "%s/%d/%d/%d.png", base, s.z, s.x, s.y);
      if (!SD.exists(path)) return false;
      png = true;
    }
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    const size_t len = f.size();
    if (!len || len > FILE_MAX) { f.close(); return false; }
    const size_t got = f.read(fileBuf, len);
    f.close();
    if (got != len) return false;
    if (!s.spr) {
      s.spr = new lgfx::LGFX_Sprite();
      s.spr->setPsram(true);
      s.spr->setColorDepth(16);
      if (!s.spr->createSprite(TILE, TILE)) { delete s.spr; s.spr = nullptr; return false; }
    }
    s.spr->fillScreen(0);
    return png ? s.spr->drawPng(fileBuf, len, 0, 0) : s.spr->drawJpg(fileBuf, len, 0, 0);
  }
};

struct MapNode {
  uint8_t pub[32];
  char name[32];
  uint8_t type;
  double lat, lon;
  float dist;
  double wx, wy;             // lon2x/lat2y at zoom 0
};

// What the map shows of the nodes (GitHub #10): every node with names, every node as
// dots only, the favourites, or none. Kept as two settings (which nodes, and names on
// or off) that Settings > Display shows separately; the map's own switch steps
// through these four.
enum NodeShow : uint8_t { SHOW_ALL, SHOW_DOTS, SHOW_FAVS, SHOW_NONE };
static NodeShow nodeShow() {
  if (ui_settings.mapNodes >= 2) return SHOW_NONE;
  if (ui_settings.mapNodes == 1) return SHOW_FAVS;
  return ui_settings.mapLabels ? SHOW_ALL : SHOW_DOTS;
}
static void setNodeShow(NodeShow s) {
  ui_settings.mapNodes = s == SHOW_NONE ? 2 : s == SHOW_FAVS ? 1 : 0;
  if (s != SHOW_NONE) ui_settings.mapLabels = s != SHOW_DOTS;
}

} // namespace

class MapView : public View {
public:
  bool flows() override { return false; }
  MapView(double lat, double lon, const char* focus) {
    _cache = new TileCache();
    _z = constrain((int)ui_settings.mapZoom, 3, 17);
    double mla, mlo;
    if (lat != 0 || lon != 0) { _lat = lat; _lon = lon; }
    else if (app::myPosition(mla, mlo)) { _lat = mla; _lon = mlo; }
    else { _lat = ui_settings.mapLat; _lon = ui_settings.mapLon; }
    // Opened on one node ("show on map"): that one is on the map whatever is hidden.
    if (focus) strlcpy(_pin, focus, sizeof(_pin));
    collectNodes();
    if (focus) {
      for (int i = 0; i < (int)_nodes.size(); i++) if (!strcmp(_nodes[i].name, focus)) _focus = i;
    }
  }
  ~MapView() override {
    ui_settings.mapZoom = _z;
    ui_settings.mapLat = _lat;
    ui_settings.mapLon = _lon;
    ui_settings.save();
    delete _cache;
  }
  bool wantsAllKeys() override { return true; }

  void rotate(int d) override { _z = constrain(_z + (d > 0 ? 1 : -1), 3, 17); dirty = true; }

  void key(char c) override {
    const double step = 0.25;
    double px = lon2x(_lon, _z), py = lat2y(_lat, _z);
    switch (tolower(c)) {
      case 'w': case 'i': py -= MAP_H * step; break;
      case 's': case 'k': py += MAP_H * step; break;
      case 'a': case 'j': px -= L::W * step; break;
      case 'd': case 'l': px += L::W * step; break;
      case 'c': {
        double la, lo;
        if (app::myPosition(la, lo)) { _lat = la; _lon = lo; _focus = -1; }
        else nav.toast("no gps fix yet");
        dirty = true;
        return;
      }
      case 'n': jump(1); return;
      case 'b': jump(-1); return;
      case 'm': stepNodeShow(); return;
      case 't': _layer = !_layer; dirty = true; return;
      case '=': case '+': rotate(1); return;
      case '-': rotate(-1); return;
      case '\n': press(); return;
      default: return;
    }
    _lon = x2lon(px, _z);
    _lat = constrain(y2lat(py, _z), -85.0, 85.0);
    dirty = true;
  }

  void press() override {
    if (_focus >= 0 && _focus < (int)_nodes.size()) app::openContactDetail(_nodes[_focus].pub);
    else key('c');
  }

  bool _pending = false;                 // tiles still to be read from the card
  bool _empty = false;                   // there are none of what is shown
  void tick() override {
    if (_pending) dirty = true;
    // Finished downloads are written HERE, on the loop task: the SD card shares
    // the SPI bus with the panel and radio, so no other task may touch it.
    wifi::TileDone d;
    while (wifi::pollTile(d)) {
      if (mapCard()) {
        char dir[40], path[64];
        snprintf(dir, sizeof(dir), "/tiles/%u", d.z);
        if (!SD.exists("/tiles")) SD.mkdir("/tiles");
        if (!SD.exists(dir)) SD.mkdir(dir);
        snprintf(dir, sizeof(dir), "/tiles/%u/%ld", d.z, (long)d.x);
        if (!SD.exists(dir)) SD.mkdir(dir);
        snprintf(path, sizeof(path), "%s/%ld.%s", dir, (long)d.y, d.png ? "png" : "jpg");
        File f = SD.open(path, FILE_WRITE);
        if (f) { f.write(d.data, d.len); f.close(); }
        else sdWriteFailed("map tile");
        _cache->forget(d.z, d.x, d.y);
        dirty = true;
      } else if (_cache->put(d.z, d.x, d.y, d.data, d.len, d.png)) {
        dirty = true;                     // no card: shown from memory until it's pushed out
      }
      free(d.data);
    }
    if (g_node && g_node->contactsGen() != _gen && millis() - _collected > 5000) { collectNodes(); dirty = true; }
    if (millis() - _last > 5000) { _last = millis(); dirty = true; }   // my position moves
  }

  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    const double cx = lon2x(_lon, _z), cy = lat2y(_lat, _z);
    const double left = cx - L::W / 2.0, top = cy - MAP_H / 2.0;
    const int tx0 = (int)floor(left / TILE), ty0 = (int)floor(top / TILE);
    const int tx1 = (int)floor((left + L::W) / TILE), ty1 = (int)floor((top + MAP_H) / TILE);
    g.setClipRect(0, MAP_Y, L::W, MAP_H);
    g.fillRect(0, MAP_Y, L::W, MAP_H, t.panel);
    // One tile read from the card a frame (60-150 ms each): the map moves at once and its
    // tiles fill in, instead of everything waiting for all of them.
    bool any = false, loaded = false;
    _pending = false;
    for (int ty = ty0; ty <= ty1; ty++) {
      for (int tx = tx0; tx <= tx1; tx++) {
        const int sx = (int)lround(tx * TILE - left), sy = (int)lround(ty * TILE - top) + MAP_Y;
        const bool have = _cache->ready(_z, tx, ty, _layer);
        if (!have && loaded) _pending = true;
        lgfx::LGFX_Sprite* s = have || !loaded ? _cache->get(_z, tx, ty, _layer) : nullptr;
        if (!have) loaded = true;
        if (s) { s->pushSprite(&g, sx, sy); any = true; }
        else {
          // No tile: a faint grid so panning still reads as movement.
          for (int k = 0; k < TILE; k += 64) {
            g.drawFastHLine(sx, sy + k, TILE, t.line);
            g.drawFastVLine(sx + k, sy, TILE, t.line);
          }
        }
      }
    }
    // Nothing at all of it: said why. An empty map looked broken, with only "no tiles here" in a corner.
    if (any) _empty = false; else if (!_pending) _empty = true;      // as it was while tiles are looked for: no blinking
    if (!any && _empty) {
      const bool fetching = wifi::connected() && ui_settings.tileFetch && !_layer;
      const char* why = !sdMounted() ? (fetching ? "fetching the map over wi-fi. an sd card would keep it for next time"
                                                 : "the map needs an sd card with map tiles on it, or wi-fi to fetch them")
                      : fetching ? nullptr
                      : _layer ? "no topo map of this place on the sd card"
                               : "no map of this place on the sd card. with wi-fi on it is fetched as you look";
      if (why) {
        uint16_t st[3]; uint8_t ln[3];
        g.setFont(&fonts::Font2);
        const int n = wrapText(g, why, L::W - 120, st, ln, 3);
        g.setTextColor(t.txt, t.panel);
        for (int i = 0; i < n; i++) {
          char line[80];
          snprintf(line, sizeof(line), "%.*s", ln[i], why + st[i]);
          g.drawString(line, (L::W - g.textWidth(line)) / 2, L::H - 32 - (n - i) * 18);     // under where you are
        }
      }
    }
    // Nodes
    g.setFont(&fonts::Font2);
    static uint8_t taken[3][((L::W + 40) / 3 + 1) * ((L::H + 40) / 3 + 1) / 8 + 1];     // a bit for every 3 x 3 px, for each kind
    memset(taken, 0, sizeof(taken));
    const double full = (double)(1u << _z);
    const bool labelled = ui_settings.mapLabels && _z >= 11;
    for (int i = 0; i < (int)_nodes.size(); i++) {
      const MapNode& n = _nodes[i];
      const int x = (int)lround(n.wx * full - left), y = (int)lround(n.wy * full - top) + MAP_Y;
      if (x < -20 || x >= L::W + 20 || y < MAP_Y - 20 || y >= L::H + 20) continue;
      const bool f = i == _focus;
      if (!f && !labelled) {
        const int cell = (y + 20) / 3 * ((L::W + 40) / 3 + 1) + (x + 20) / 3;
        uint8_t& b = taken[n.type == ADV_TYPE_REPEATER ? 0 : n.type == ADV_TYPE_ROOM ? 1 : 2][cell >> 3];
        if (b & (1 << (cell & 7))) continue;
        b |= 1 << (cell & 7);
      }
      const uint16_t col = n.type == ADV_TYPE_REPEATER ? t.green : n.type == ADV_TYPE_ROOM ? t.amber : t.blue;
      if (n.type == ADV_TYPE_REPEATER) { g.fillTriangle(x, y - 6, x - 5, y + 4, x + 5, y + 4, col); g.drawTriangle(x, y - 7, x - 6, y + 5, x + 6, y + 5, t.bg); }
      else { g.fillCircle(x, y, 4, col); g.drawCircle(x, y, 5, t.bg); }
      if (f) g.drawCircle(x, y, 9, t.white);
      if (labelled || f) {
        char nm[40];
        sanitize(n.name, nm, sizeof(nm) - 4);
        richFit(g, nm, 130);
        const int w = richWidth(g, nm) + 6;
        g.fillRoundRect(x + 8, y - 8, w, 16, 3, f ? t.greenDim : t.bg);
        g.setTextColor(f ? t.white : t.txt, f ? t.greenDim : t.bg);
        drawRich(g, nm, x + 11, y - 8);
      }
    }
    // Breadcrumb trail (field tools): the path walked, and a flag at the start.
    size_t tn = 0;
    const field::TrailPt* tp = field::trail(tn);
    if (tn) {
      int px = 0, py = 0;
      for (size_t i = 0; i < tn; i++) {
        const int x = (int)lround(lon2x(tp[i].lon, _z) - left);
        const int y = (int)lround(lat2y(tp[i].lat, _z) - top) + MAP_Y;
        if (i) { g.drawLine(px, py, x, y, t.amber); g.drawLine(px, py + 1, x, y + 1, t.amber); }
        px = x; py = y;
      }
      const int sx = (int)lround(lon2x(tp[0].lon, _z) - left);
      const int sy = (int)lround(lat2y(tp[0].lat, _z) - top) + MAP_Y;
      g.drawFastVLine(sx, sy - 14, 14, t.white);
      g.fillTriangle(sx, sy - 14, sx, sy - 7, sx + 9, sy - 10, t.green);
      g.fillCircle(sx, sy, 3, t.green);
    }
    // Me
    double la, lo;
    if (app::myPosition(la, lo)) {
      const int x = (int)lround(lon2x(lo, _z) - left);
      const int y = (int)lround(lat2y(la, _z) - top) + MAP_Y;
      g.fillCircle(x, y, 7, t.white);
      g.fillCircle(x, y, 5, t.blue);
    }
    g.clearClipRect();

    // Chrome: zoom chip, scale bar, focus panel.
    char z[40];
    if (wifi::connected() && ui_settings.tileFetch && !_layer)
      snprintf(z, sizeof(z), "z%d  wifi %u tiles", _z, wifi::tilesFetched());
    else
      snprintf(z, sizeof(z), "z%d%s%s", _z, _layer ? " topo" : "", any ? "" : "  no tiles");
    drawPill(g, 6, MAP_Y + 4, g.textWidth(z) + 16, 18, t.panel, t.txt, z);
    const double mpp = 156543.03392 * cos(_lat * M_PI / 180.0) / (1 << _z);
    static const double STEPS_M[] = {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000};
    static const double STEPS_MI[] = {0.02, 0.05, 0.1, 0.25, 0.5, 1, 2, 5, 10, 20, 50, 100};
    double meters = 0; char label[16] = "";
    if (ui_settings.miles) {
      for (double mi : STEPS_MI) { if (mi * 1609.34 / mpp > 90) break; meters = mi * 1609.34;
        if (mi < 0.5) snprintf(label, sizeof(label), "%d ft", (int)lround(mi * 5280)); else snprintf(label, sizeof(label), "%g mi", mi); }
    } else {
      for (double m : STEPS_M) { if (m / mpp > 90) break; meters = m;
        if (m < 1000) snprintf(label, sizeof(label), "%d m", (int)m); else snprintf(label, sizeof(label), "%g km", m / 1000); }
    }
    if (meters > 0) {
      const int px = (int)(meters / mpp);
      const int y = L::H - 10;
      g.fillRect(8, y - 14, px + 50, 20, t.bg);
      g.drawFastHLine(10, y, px, t.white);
      g.drawFastVLine(10, y - 4, 5, t.white);
      g.drawFastVLine(10 + px, y - 4, 5, t.white);
      g.setTextColor(t.white, t.bg);
      g.drawString(label, 14 + px, y - 12);
    }
    if (_focus >= 0 && _focus < (int)_nodes.size()) {
      const MapNode& n = _nodes[_focus];
      char info[96];
      if (n.dist >= 0) snprintf(info, sizeof(info), "%s  %s", n.name, app::fmtDistance(n.dist));
      else snprintf(info, sizeof(info), "%s", n.name);
      const int w = min(L::W - 20, widthUtf8(g, info) + 20);
      drawPill(g, L::W - w - 6, L::H - 24, w, 20, t.panel, t.green, info);
    } else {
      const char* hint = "turn zoom  wasd pan  n next node  c me";
      g.setTextColor(t.txt, t.bg);
      g.fillRect(L::W - g.textWidth(hint) - 12, L::H - 22, g.textWidth(hint) + 12, 20, t.bg);
      g.drawString(hint, L::W - g.textWidth(hint) - 6, L::H - 20);
    }
    char cnt[32];
    switch (nodeShow()) {
      case SHOW_NONE: strlcpy(cnt, "nodes hidden", sizeof(cnt)); break;
      case SHOW_FAVS: snprintf(cnt, sizeof(cnt), "%d favourite%s", (int)_nodes.size(), _nodes.size() == 1 ? "" : "s"); break;
      case SHOW_DOTS: snprintf(cnt, sizeof(cnt), "%d nodes, dots", (int)_nodes.size()); break;
      default:        snprintf(cnt, sizeof(cnt), "%d nodes", (int)_nodes.size()); break;
    }
    _cntX = L::W - g.textWidth(cnt) - 22;
    drawPill(g, _cntX, MAP_Y + 4, g.textWidth(cnt) + 16, 18, t.panel, t.txt, cnt);
  }

private:
  void collectNodes() {
    // The picked node is a place in this list, and the list is rebuilt and sorted
    // again whenever the contacts change - every few seconds on a busy mesh. Kept by
    // its key, or the label at the bottom right jumped to whatever node took its place.
    uint8_t keep[32];
    const bool had = _focus >= 0 && _focus < (int)_nodes.size();
    if (had) memcpy(keep, _nodes[_focus].pub, sizeof(keep));
    _focus = -1;
    _nodes.clear();
    _collected = millis();
    if (!g_node) return;
    _gen = g_node->contactsGen();
    double mla = 0, mlo = 0;
    const bool me = app::myPosition(mla, mlo);
    ContactsIterator it = g_node->startContactsIterator();
    ContactInfo c;
    const NodeShow show = nodeShow();
    while (it.hasNext(g_node, c)) {
      if (!c.type || (!c.gps_lat && !c.gps_lon)) continue;
      const bool pinned = _pin[0] && !strcmp(c.name, _pin);
      if (!pinned && (show == SHOW_NONE || (show == SHOW_FAVS && !(c.flags & 1)))) continue;
      MapNode n;
      memcpy(n.pub, c.id.pub_key, 32);
      strlcpy(n.name, c.name, sizeof(n.name));
      n.type = c.type;
      n.lat = c.gps_lat / 1e6; n.lon = c.gps_lon / 1e6;
      if (fabs(n.lat) > 85 || fabs(n.lon) > 180) continue;
      n.dist = me ? app::quickKm((int32_t)(mla * 1e6), (int32_t)(mlo * 1e6), c.gps_lat, c.gps_lon) : -1.0f;
      n.wx = lon2x(n.lon, 0); n.wy = lat2y(n.lat, 0);
      _nodes.push_back(n);
    }
    std::sort(_nodes.begin(), _nodes.end(), [](const MapNode& a, const MapNode& b) {
      if ((a.dist < 0) != (b.dist < 0)) return b.dist < 0;
      return a.dist < b.dist;
    });
    if (had)
      for (int i = 0; i < (int)_nodes.size(); i++)
        if (!memcmp(_nodes[i].pub, keep, sizeof(keep))) { _focus = i; break; }
  }

  // The map's own switch for the nodes: names, dots only, favourites, none, and round.
  void stepNodeShow() {
    static const char* const SAY[] = {"nodes with names", "nodes as dots only", "favourites only", "nodes hidden"};
    const NodeShow s = (NodeShow)((nodeShow() + 1) % 4);
    setNodeShow(s);
    collectNodes();
    nav.toast(SAY[s]);
    dirty = true;
  }

  void jump(int d) {
    if (_nodes.empty()) {
      const NodeShow s = nodeShow();
      nav.toast(s == SHOW_NONE ? "nodes are hidden: m shows them"
                : s == SHOW_FAVS ? "no favourites have shared a position" : "no contacts have shared a position");
      return;
    }
    const int n = _nodes.size();
    _focus = _focus < 0 ? (d > 0 ? 0 : n - 1) : ((_focus + d) % n + n) % n;
    _lat = _nodes[_focus].lat;
    _lon = _nodes[_focus].lon;
    if (_z < 11) _z = 12;
    dirty = true;
  }

  TileCache* _cache;
  std::vector<MapNode> _nodes;
  double _lat = 0, _lon = 0;
  int _z = 12, _focus = -1;
  uint8_t _layer = 0;
  char _pin[32] = "";                  // the node the map was opened on, always shown
  int _cntX = L::W;                    // the node count at the top right: the nodes switch (touch)
  uint32_t _gen = 0, _collected = 0, _last = 0;
};

void app::openMap(double lat, double lon, const char* focusName) {
  nav.push(new MapView(lat, lon, focusName));
}
