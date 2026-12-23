// Use for months, in a minute or two.
//   sim/run_on_laptop.sh [--tdeck] leaks    every screen opened and closed 1000 times: the memory in use stays the same
//   sim/run_on_laptop.sh [--tdeck] names    names and messages with emoji, right-to-left text, broken UTF-8 and no sense, everywhere
#include <Arduino.h>
#include <malloc.h>
#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>
#define private public
#define protected public
#include "ui.h"
#include "node.h"
#undef private
#undef protected
#include "sim.h"
#include "app.h"
#include "chats.h"
#include "history.h"
#include "regions.h"
#include "settings.h"
#include "themestore.h"
#include "walk.h"
#include "walk_data.h"

#if SIM_PAGER                                  // the wheel held is its menu key
#define MENU hold
#define WHEEL(m)
#else
#define MENU menuKey
#define WHEEL(m) (m)->_wheel = true
#endif

View* makeHomeView();
extern Theme theme;
extern LGFX display;

namespace {
int s_bad = 0, s_checks = 0;
void ok(bool v, const std::string& what) { s_checks++; printf("%s  %s\n", v ? "pass" : "FAIL", what.c_str()); s_bad += !v; fflush(stdout); }
std::string s_at;
void limit() { std::thread([] { std::this_thread::sleep_for(std::chrono::seconds(175)); printf("FAIL  three minutes are up, in %s\nFAILED\n", s_at.c_str()); fflush(stdout); _Exit(3); }).detach(); }
double secs() { static const auto t0 = std::chrono::steady_clock::now(); return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
size_t inUse() {
  _HEAPINFO h; h._pentry = nullptr;
  size_t n = 0;
  while (_heapwalk(&h) == _HEAPOK) if (h._useflag == _USEDENTRY) n += h._size;
  return n;
}

// A screen, and how it is come to: one that can be asked for, then rows of menus.
struct Page { std::string name; std::function<void()> root; std::vector<int> rows; };
std::vector<Page> s_pages;
MenuView* menu() { return dynamic_cast<MenuView*>(nav.top()); }
void still() { nav.cancelTransition(); nav.tick(); nav.cancelTransition(); }
// false: a row on the way isn't there, or opens nothing now.
bool goTo(const Page& p) {
  p.root(); still();
  for (int r : p.rows) {
    MenuView* m = menu();
    if (!m || r >= (int)m->_rows.size()) return false;
    m->_focus = r; WHEEL(m); m->_scroll = std::max(0, r - 2);
    const int d = nav.depth();
    m->press(); still();
    if (nav.depth() <= d) return false;
  }
  return true;
}
void home() { while (nav.depth() > 1) nav.pop(); still(); sim::advance(20); nav.tick(); }
// Rows that do something for good, or that the simulator has nothing behind.
bool leftAlone(const std::string& s) {
  for (const char* w : {"power off", "restart", "reboot", "reset everything", "erase", "format"}) if (s.find(w) != std::string::npos) return true;
  return false;
}
void find(Page p, std::set<std::string>& seen) {
  home();
  if (!goTo(p)) { home(); return; }
  MenuView* m = menu();
  const std::string title = m ? m->title().c_str() : "";
  s_pages.push_back(p);
  if (!m || p.rows.size() > 3 || !seen.insert(title).second) { home(); return; }
  const int n = std::min<int>(m->_rows.size(), 60);
  std::vector<std::string> labels;
  for (int i = 0; i < n; i++) labels.push_back(m->_rows[i].label.c_str());
  home();
  for (int i = 0; i < n; i++) {
    if (leftAlone(labels[i])) continue;
    Page q = p; q.name += " > " + labels[i]; q.rows.push_back(i);
    const UiSettings was = ui_settings;
    s_at = q.name;
    if (goTo(q)) { home(); find(q, seen); }
    home();
    ui_settings = was;
  }
}
void findAll() {
  const uint8_t* c = g_node->contacts[4].id.pub_key;
  std::vector<std::pair<std::string, std::function<void()>>> R = {
    {"chats", [] { app::openChats(); }}, {"contacts", [] { app::openContacts(); }}, {"map", [] { app::openMap(); }}, {"tools", [] { app::openTools(); }},
    {"settings", [] { app::openSettings(); }},
#if !SIM_PAGER                                 // it has none
    {"quick settings", [] { app::openQuickSettings(); }},
#endif
    {"keys", [] { app::openKeys(); }},
    {"channel", [] { app::openThreadForChannel(1); }}, {"direct chat", [c] { app::openThreadForContact(c); }}, {"contact", [c] { app::openContactDetail(c); }},
    {"repeater", [] { app::openContactDetail(g_node->contacts[0].id.pub_key); }},
    {"channel menu", [] { app::openThreadForChannel(1); still(); nav.top()->MENU(); }}, {"contact's menu", [c] { app::openThreadForContact(c); still(); nav.top()->MENU(); }},
    {"message menu", [] { app::openThreadForChannel(1); still(); nav.compose(); nav.top()->rotate(-1); nav.top()->press(); }},
    {"list menu", [] { app::openChats(); still(); nav.compose(); nav.top()->MENU(); }}, {"map menu", [] { app::openMap(); still(); nav.top()->MENU(); }},
    {"contacts menu", [] { app::openContacts(); still(); nav.top()->MENU(); }}};
  for (int i = 0; i < 16; i++)
    R.push_back({"settings " + std::to_string(i), [i] { app::openSettings(); still(); nav.compose(); nav.top()->rotate(0); for (int k = 0; k < i; k++) nav.top()->rotate(1); nav.top()->press(); }});
  std::set<std::string> seen;
  for (auto& r : R) { s_at = r.first; find({r.first, r.second, {}}, seen); }
}
void begin() {
  limit(); secs();
  walkdata::fill(walkdata::NORMAL);
  ui_settings.setupDone = 1; ui_settings.tzZone = 3;
  app::applyTheme(); probe::begin();
  nav.push(makeHomeView()); still();
}
int verdict() { printf("%s: %d checks, %d failed\n", s_bad ? "FAILED" : "ALL PASS", s_checks, s_bad); return s_bad ? 1 : 0; }
}

int leaksTest() {
  begin();
  findAll();
  printf("      %d screens found, %.0f s\n", (int)s_pages.size(), secs());
  for (auto& p : s_pages) printf("        %s\n", p.name.c_str());
  ok(s_pages.size() > 60, "the screens are found");
  { const size_t a = inUse(); void* p[10]; for (auto& q : p) q = malloc(500); const size_t b = inUse(); for (auto& q : p) free(q);
    printf("      %u KB in use\n", (unsigned)(a / 1024));
    ok(a > 100000 && b >= a + 5000 && inUse() < b, "what is taken is seen"); }
  int worst = 0, least = 1000;
  auto use = [](const Page& p, bool look) { goTo(p); if (look) { nav.compose(); if (nav.top()) nav.top()->rotate(1); nav.compose(); } home(); };
  const double from = secs();
  for (size_t i = 0; i < s_pages.size(); i++) {
    const Page& p = s_pages[i];
    s_at = p.name;
    const UiSettings was = ui_settings;
    const NodePrefs prefs = g_node->_prefs;
    const double share = (160 - from) * (i + 1) / s_pages.size() + from;      // each has its part of the time there is
    for (int k = 0; k < 60; k++) use(p, k % 10 == 0);                          // what is made once and kept, is made
    const size_t a = inUse();
    int k = 0;
    for (; k < 1000 && (k < 150 || secs() < share); k++) use(p, k % 25 == 0);
    const int more = (int)inUse() - (int)a;
    least = std::min(least, k); worst = std::max(worst, more);
    ui_settings = was; g_node->_prefs = prefs;
    // A hundred bytes at once is a list that grew; the same again and again is a leak.
    if (more > 512 && more > k / 2) ok(false, p.name + ": " + std::to_string(more) + " bytes more after " + std::to_string(k) + " times");
  }
  printf("      each at least %d times; %d bytes the most any had more\n", least, worst);
  ok(true, "every one opened and closed over and over");
  return verdict();
}

int namesTest(void (*shot)(const char*)) {
  begin();
  static const struct { const char *what, *s; } N[] = {
    {"emoji", "\xF0\x9F\x91\x8D\xF0\x9F\x94\xA5\xE2\x9D\xA4\xEF\xB8\x8F Bob \xF0\x9F\x90\xBE"},
    {"joined emoji", "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7 \xF0\x9F\x87\xBA\xF0\x9F\x87\xB8"},
    {"hebrew", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D"},
    {"arabic", "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 12"},
    {"turned round", "\xE2\x80\xAE" "gnp.exe\xE2\x80\xAC"},
    {"chinese", "\xE5\xB1\xB1\xE5\xB1\xB1\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C\xE5\xB1\xB1\xE5\xB1\xB1"},
    {"cut emoji", "Anna \xF0\x9F\x91"}, {"cut at the start", "\x91\x8D Anna"}, {"never utf-8", "\xFF\xFE\xC0\xAF\xF8\x88"}, {"half a letter", "\xC3"},
    {"too big", "\xF4\x90\x80\x80\xED\xA0\x80"}, {"signs that move", "a\tb\nc\rd\x1b[2J\x08\x07"}, {"low bytes", "\x01\x02\x03\x04\x05\x1F\x7F"},
    {"format signs", "%s%n%d%x%99999s"}, {"only spaces", "      "}, {"nothing", ""}, {"markup", "@[Bob] #tag #: [x] {y}"},
    {"combining", "Z\xCD\x91\xCD\x97\xCC\x80\xCD\xAF" "a\xCC\x81\xCC\x82\xCC\x83\xCC\x84\xCC\x85l"}, {"zero width", "\xE2\x80\x8B\xE2\x80\x8B\xEF\xBB\xBF"},
  };
  findAll();
  printf("      %d screens, %.0f s\n", (int)s_pages.size(), secs());
  // What a screen says of itself with plain names: only what the names add counts.
  auto issues = [](const Page& p, std::set<std::string>& out) {
    home(); if (!goTo(p)) { home(); return; }
    for (int k = 0; k < 2; k++) { for (auto& i : probe::take().issues) if (i.kind == "off-screen" || i.kind == "cut-at-bottom") out.insert(i.kind); if (nav.top()) nav.top()->rotate(3); sim::advance(400); nav.tick(); }
    home();
  };
  std::map<std::string, std::set<std::string>> plain;
  for (auto& p : s_pages) { s_at = p.name; issues(p, plain[p.name]); }
  const double each = (150 - secs()) / (sizeof(N) / sizeof(*N));
  double until = secs();
  // A clock that is wrong by a lifetime, theirs or ours: 2096, and 1970.
  g_node->contacts[3].last_advert_timestamp = g_node->contacts[3].lastmod = 4000000000u;
  g_node->contacts[4].last_advert_timestamp = g_node->contacts[4].lastmod = 1;
  for (auto& nm : N) {
    until += each;
    char cut[32];
    strlcpy(cut, nm.s, sizeof(cut));
    strlcpy(g_node->prefs().node_name, cut, sizeof(g_node->prefs().node_name));
    for (int i = 0; i < g_node->num_contacts; i++) strlcpy(g_node->contacts[i].name, cut, 32);
    history.clearAll();
    for (int i = 0; i < 3; i++) {
      strlcpy(g_node->channels[i].name, *cut ? cut : "x", 32);
      const ConvKey k = ConvKey::channel(g_node->channels[i].channel.secret);
      history.add(k, 0, ST_RECV, nm.s, nm.s, sim::epoch - 300, 2, 10); history.add(k, HF_OUT, ST_SENT, nm.s, (std::string(nm.s) + " " + nm.s + "\n" + nm.s).c_str(), sim::epoch - 200);
      history.add(k, HF_MENTION, ST_RECV, "", nm.s, sim::epoch - 100, 1, 4);
    }
    for (int i = 3; i < 6; i++) { const ConvKey k = ConvKey::contact(g_node->contacts[i].id.pub_key); history.add(k, 0, ST_RECV, nm.s, nm.s, sim::epoch - 90, 1, 4); history.add(k, HF_OUT, ST_FAILED, nm.s, nm.s, sim::epoch - 80); }
    strlcpy(ui_settings.quick[0], cut, 32);
    int looked = 0; std::set<std::string> said;
    for (size_t i = 0; i < s_pages.size() && (secs() < until || looked < 30); i++) {
      const Page& p = s_pages[i]; s_at = std::string(nm.what) + ", " + p.name;
      std::set<std::string> now; issues(p, now); looked++;
      for (auto& x : now) if (!plain[p.name].count(x)) said.insert(x + " in " + p.name);
    }
    for (auto& s : said) printf("      %s: %s\n", nm.what, s.c_str());
    ok(said.empty(), std::string(nm.what) + ": " + std::to_string(looked) + " screens, nothing off its place");
    app::openChats(); still(); char f[40]; snprintf(f, sizeof(f), "names_%s_chats", nm.what); for (char* c = f; *c; c++) if (*c == ' ') *c = '_'; shot(f); home();
    app::openThreadForChannel(1); still(); f[strlen(f) - 5] = 0; strcat(f, "chat"); shot(f); home();
  }
  // Written back to somebody with such a name, and a reply to their message.
  // Then messages of no sense at all, each opened and its menu too: links, keys and invites are looked for in them.
  static const char* W[] = {"http://", "https://a.b/", "www.", "squatch:", "squatch:key:", "meshcore://contact/add?name=", "meshcore://channel/add?name=", "&public_key=", "&secret=", "0123456789abcdef0123456789abcdef", "#", "@[", "]", "g|", "\xF0\x9F", "\xD7\xA9", "\n", " ", "1 2 3", "geo:47.1,-117.2", "47.65880, -117.42600", "%", "\x01", "=", "&"};
  srand(3);
  s_at = "messages of no sense";
  const ConvKey k = ConvKey::channel(g_node->channels[1].channel.secret);
  int n = 0;
  while (secs() < 166) {
    history.clearConv(k);
    for (int m = 0; m < 6; m++) { std::string s; for (int i = rand() % 16; i >= 0; i--) s += rand() % 5 ? std::string(W[rand() % 25]) : std::string(1, (char)(1 + rand() % 255)); history.add(k, 0, ST_RECV, s.substr(0, rand() % 12).c_str(), s.c_str(), sim::epoch, 2, 4); }
    app::openThreadForChannel(1); still(); nav.compose();
    for (int m = 0; m < 6; m++) { nav.top()->rotate(-1); const int d = nav.depth(); nav.top()->press(); still(); if (nav.depth() > d) { nav.compose(); if (rand() % 4 == 0 && menu()) { menu()->_focus = rand() % menu()->_rows.size(); if (!leftAlone(menu()->_rows[menu()->_focus].label.c_str())) menu()->press(); still(); nav.compose(); } while (nav.depth() > d) nav.pop(); still(); } n++; }
    home();
  }
  ok(n > 100, std::to_string(n) + " messages of no sense read, and their menus");
  // A theme sent as a line, right or wrong.
  int took = 0;
  for (int i = 0; i < 200000; i++) {
    std::string s = "1 2 "; for (int c = 0; c < 90; c++) s += "0123456789abcdef"[rand() % 16]; s += " "; s += N[rand() % (sizeof(N) / sizeof(*N))].s;
    for (int c = rand() % 4; c > 0; c--) s[rand() % s.size()] = (char)(rand() % 256);
    if (rand() % 6 == 0) s.resize(rand() % s.size());
    CustomTheme t; if (!themeline::parse(s.c_str(), t)) continue;
    took++;
    char line[256]; themeline::format(t, line, sizeof(line));
    CustomTheme u; if (!themeline::parse(line, u) || strcmp(u.name, t.name) || memcmp(u.colour, t.colour, sizeof(t.colour)) || t.look >= CustomTheme::LOOKS) { ok(false, "a theme's line written and read again"); break; }
  }
  ok(took > 1000, "200000 lines for a theme: the right ones taken, the same when written again");
  return verdict();
}
