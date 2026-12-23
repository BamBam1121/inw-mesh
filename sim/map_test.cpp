// Where the map puts things: sim/run_on_laptop.sh --pager map
// The map's own code, once more under another name, against the sums done in doubles as they
// used to be - every place to the pixel, at every zoom level - and what a busy mesh costs.
#include <algorithm>
#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include <Arduino.h>
#include "display_config.h"
#include "app.h"
#include "fieldtools.h"
#include "node.h"
#include "dataio.h"
#include "netwifi.h"
#include "fx.h"
#include "settings.h"
#include "sim.h"
#include <SD.h>
#define private public                     // a place for the trail
#include "gps.h"
#undef private
extern Gps gps;
namespace app { void openMapAgain(double lat, double lon, const char* focusName); }
#define openMap openMapAgain
#define private public
#include <mapview.cpp>            // the copy the build made, next to the simulator's headers
#undef private
#undef openMap

View* makeHomeView();
static double usNow() { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int mapTest(void (*save)(Canvas&, const char*)) {
  std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(3)); printf("FAIL  three minutes are up\nFAILED\n"); fflush(stdout); _Exit(3); }).detach();
  int bad = 0;
  auto ok = [&](bool v, const char* what) { printf("%s  %s\n", v ? "pass" : "FAIL", what); bad += !v; };
  nav.push(makeHomeView()); nav.cancelTransition();
  srand(3);
  ui_settings.mapNodes = 0; ui_settings.mapLabels = false;
  // A big mesh: most of it round here, some of it anywhere, a few on the very same spot.
  int n = 0;
  for (; n < MAX_CONTACTS; n++) {
    ContactInfo& c = g_node->contacts[n];
    if (n >= 20 || !c.type) {
      memset(&c, 0, sizeof(c));
      for (int i = 0; i < 32; i++) c.id.pub_key[i] = rand();
      snprintf(c.name, sizeof(c.name), "Node %d", n); c.type = 1 + n % 3;
    }
    const bool near = n % 5;
    c.gps_lat = near ? 47650000 + (rand() * 32768 + rand()) % 900000 - 450000 : (int32_t)((rand() * 32768LL + rand()) % 168000000) - 84000000;
    c.gps_lon = near ? -117400000 + (rand() * 32768 + rand()) % 900000 - 450000 : (int32_t)((rand() * 32768LL + rand()) % 358000000) - 179000000;
    if (n % 50 == 1) { c.gps_lat = g_node->contacts[n - 1].gps_lat; c.gps_lon = g_node->contacts[n - 1].gps_lon; }
  }
  g_node->num_contacts = n;
  g_node->simGen++;
  auto* m = new MapView(0, 0, nullptr);
  nav.push(m); nav.cancelTransition();
  ok((int)m->_nodes.size() == n, "every contact with a position is on the map");

  // Each node, where the sums in doubles put it.
  long seen = 0, off = 0, far = 0;
  for (int z = 3; z <= 17; z++)
    for (int k = 0; k < 40; k++) {
      const MapNode& at = m->_nodes[rand() % m->_nodes.size()];
      m->_z = z; m->_lat = at.lat / 1e6; m->_lon = at.lon / 1e6;
      const double left = lon2x(m->_lon, z) - L::W / 2.0, top = lat2y(m->_lat, z) - MAP_H / 2.0;
      const Eye eye(z, left, top);
      for (const MapNode& q : m->_nodes) {
        const int x = (int)lround(lon2x(q.lon / 1e6, z) - left), y = (int)lround(lat2y(q.lat / 1e6, z) - top) + MAP_Y;
        if (x < -20 || x >= L::W + 20 || y < MAP_Y - 20 || y >= L::H + 20) continue;
        seen++;
        const int d = max(abs(x - eye.scrX(q.at)), abs(y - eye.scrY(q.at)));
        off += d == 1; far += d > 1;
      }
    }
  printf("      %ld places looked at, %ld a pixel over (a half rounded the other way), %ld further\n", seen, off, far);
  ok(seen > 10000 && !far && off * 50 < seen, "every node lies where the doubles put it");

  // Nearest first, and still the same list when it is made again; one that moves, moves.
  auto sorted = [&] { for (size_t i = 1; i < m->_nodes.size(); i++) if (m->_nodes[i].dist < m->_nodes[i - 1].dist) return false; return true; };
  ok(sorted(), "nearest first");
  const std::vector<MapNode> had = m->_nodes;
  m->_focus = 7; m->collectNodes();
  bool same = had.size() == m->_nodes.size();
  for (size_t i = 0; same && i < had.size(); i++) same = !memcmp(had[i].pub, m->_nodes[i].pub, 32) && had[i].at.x == m->_nodes[i].at.x && had[i].at.y == m->_nodes[i].at.y;
  ok(same && m->_focus == 7, "made again it is the same list, the picked one still picked");
  // Contacts go and move: every slot after it holds another node.
  for (int i = 500; i < n - 1; i++) g_node->contacts[i] = g_node->contacts[i + 1];
  g_node->num_contacts = --n;
  g_node->contacts[3].gps_lat += 20000; g_node->contacts[4].gps_lat = 0; g_node->contacts[4].gps_lon = 5000000;
  m->collectNodes();
  bool right = (int)m->_nodes.size() == n;
  for (const MapNode& q : m->_nodes) right &= q.at.x == spotX(q.lon) && q.at.y == spotY(q.lat);
  ok(right && sorted(), "after some moved and one went, each is where it says");

  // What it costs, next to the sums as they were.
  double now = 1e9, was = 1e9;
  volatile double sink = 0;
  for (int k = 0; k < 9; k++) {
    double t0 = usNow(); m->collectNodes(); now = min(now, usNow() - t0);
    t0 = usNow();
    struct Old { uint8_t pub[32]; char name[32]; uint8_t type; double lat, lon; float dist; double wx, wy; };
    std::vector<Old> v; ContactInfo c; ContactsIterator it = g_node->startContactsIterator();
    while (it.hasNext(g_node, c)) {
      Old o; memcpy(o.pub, c.id.pub_key, 32); strlcpy(o.name, c.name, 32); o.type = c.type; o.lat = c.gps_lat / 1e6; o.lon = c.gps_lon / 1e6;
      o.dist = app::quickKm(47658800, -117426000, c.gps_lat, c.gps_lon); o.wx = lon2x(o.lon, 0); o.wy = lat2y(o.lat, 0); v.push_back(o);
    }
    std::sort(v.begin(), v.end(), [](const Old& a, const Old& b) { return a.dist < b.dist; });
    sink = sink + v[5].wy;
    was = min(was, usNow() - t0);
  }
  printf("cost  making the list of %d nodes: %.0f us here, as it was %.0f (doubles are hardware here and software on the board)\n", n, now, was);
  // A trail that grows past all it can hold: its oldest points go, and the map's with them.
  {
    gps._fix.valid = true; gps._fix.lat = 47.2; gps._fix.lon = -117.4;
    field::openMenu(); nav.top()->key('b'); nav.top()->press(); nav.top()->press(); nav.pop(); nav.pop(); nav.cancelTransition();
    size_t tn = 0; bool same = true; int looks = 0;
    for (int i = 0; i < 5230; i++) {
      gps._fix.lat += 0.0002; gps._fix.lon += (i % 7) * 0.00001;
      sim::advance(5001); field::tick();
      if (i % 97 && i < 5180) continue;              // looked at now and then, and at every point at the end
      if (i > 5180 && i % 3 == 1) continue;
      nav.compose(); looks++;
      const field::TrailPt* tp = field::trail(tn);
      bool now = m->_trail.size() == tn;
      for (size_t k = 0; now && k < tn; k++) now = m->_trail[k].x == spotX((int32_t)lround(tp[k].lon * 1e6)) && m->_trail[k].y == spotY((int32_t)lround(tp[k].lat * 1e6));
      same &= now;
    }
    printf("      %d points, looked at %d times\n", (int)tn, looks);
    ok(tn == 5000 && same, "the trail on the map is the trail walked, also when the oldest points go");
    double a = 0, b = 0; volatile double s = 0;
    const field::TrailPt* tp = field::trail(tn);
    for (int k = 0; k < 5; k++) {
      double t0 = usNow(); { const Eye eye(12, lon2x(m->_lon, 12) - L::W / 2.0, lat2y(m->_lat, 12) - MAP_H / 2.0); for (const Spot& q : m->_trail) s = s + eye.scrX(q) + eye.scrY(q); } a += usNow() - t0;
      t0 = usNow(); for (size_t i = 0; i < tn; i++) s = s + lon2x(tp[i].lon, 12) + lat2y(tp[i].lat, 12); b += usNow() - t0;
    }
    printf("cost  where its %d points are, every frame: %.0f us here, as it was %.0f\n", (int)tn, a / 5, b / 5);
    field::openMenu(); nav.top()->key('b'); nav.top()->press(); nav.top()->press(); nav.pop(); nav.pop(); nav.cancelTransition();     // stopped
  }

  // A name cut to fit by halves is the one cut a letter at a time, emoji and all.
  {
    Canvas& g = nav.canvas(); g.setFont(&fonts::Font2);
    int odd = 0, cut = 0;
    static const char* const BIT[] = {"\xF0\x9F\x91\x8D", "\xE2\x9D\xA4", "Ridge", " ", "iii", "WWW", "a", ".", "\xF0\x9F\x94\xA5", "Browne Mountain"};
    for (int i = 0; i < 20000; i++) {
      std::string u; for (int k = 1 + rand() % 14; k; k--) u += BIT[rand() % 10];
      char a[260], b[260]; sanitize(u.c_str(), a, 250); strcpy(b, a);
      const int w = 20 + rand() % 300;
      richFit(g, a, w);
      if (richWidth(g, b, -1) > w) {
        cut++;
        const int dots = g.textWidth("..."); int n = strlen(b);
        auto mark = [](char c) { return c == 1 || c == 2; };
        // whole signs only: walked from the front, for a marker's second byte may look like a first
        std::vector<int> at{0}; for (int k = 0; b[k];) { k += mark(b[k]) && b[k + 1] ? 2 : 1; at.push_back(k); }
        size_t q = at.size() - 1; while (q && richWidth(g, b, at[q]) + dots > w) q--;
        n = at[q]; b[n] = 0; strcat(b, "...");
      }
      if (strcmp(a, b)) { if (!odd++) printf("      '%s' / '%s' in %d\n", a, b, w); }
    }
    printf("      %d of 20000 cut, %d another way\n", cut, odd);
    ok(!odd, "a long name is cut where it was cut before");
  }
  const int THEMES[] = {0, 3, 5};
  for (int t : THEMES) {
    ui_settings.themeId = t; app::applyTheme();
    m->_z = 10; m->_focus = 4; ui_settings.mapLabels = false; nav.compose();
    char f[32]; snprintf(f, sizeof(f), "map_dots_t%d", t); save(nav.canvas(), f);
    m->_z = 13; ui_settings.mapLabels = true; nav.compose();
    snprintf(f, sizeof(f), "map_names_t%d", t); save(nav.canvas(), f);
  }
  while (nav.depth() > 1) nav.pop();
  printf("%s\n", bad ? "FAILED" : "ALL PASS");
  return bad ? 1 : 0;
}
