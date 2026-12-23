// The chat page and the long lists: the "N newer" button, a message decrypting, a mesh
// that never goes quiet over 2000 contacts.   sim/run_on_laptop.sh [--tdeck] lists
#include "sim.h"
#include "app.h"
#include "ui.h"
#include "node.h"
#if BOARD_HAS_TOUCH
#include "touch.h"
#endif
#include "backlight.h"
#include "chats.h"
#include "history.h"
#include "settings.h"
#include "walk_data.h"
#include <chrono>
#include <vector>

View* makeHomeView();

int listsTest(void (*shot)(const char*)) {
  int bad = 0, n = 0;
  auto ok = [&](bool v, const char* what) { n++; printf("%s  %s\n", v ? "pass" : "FAIL", what); if (!v) bad++; };
  auto idle = [&](int ms) { for (int t = 0; t < ms; t += 20) { sim::advance(20); nav.tick(); } };
#if BOARD_HAS_TOUCH
  auto touch = [&](TouchEvent::Type t, int x, int y, int dy = 0) {
    TouchEvent e = {}; e.type = t; e.x = e.x0 = x; e.y = e.y0 = y; e.dy = dy; nav.touch(e);
  };
#endif
  auto clear = [&] { while (nav.depth() > 1) nav.pop(); nav.cancelTransition(); };
  auto grab = [&] { nav.compose(); const uint16_t* p = (const uint16_t*)nav.canvas().getBuffer(); return std::vector<uint16_t>(p, p + L::W * L::H); };
  auto us = [](auto f) { const auto a = std::chrono::steady_clock::now(); f(); return (int)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - a).count(); };
  nav.push(makeHomeView());

  // ---- a chat scrolled back, and one decrypting ----
  const ConvKey inw = ConvKey::channel(g_node->channels[1].channel.secret);
  static const char* SAY[] = {"illi ill, till it's lit. I'll fill it, little lil will. ill till it is still lit",
                              "Heading up now, back by ten", "ok", "Snow \xF0\x9F\x94\xA5 on the pass, take chains and something warm to drink"};
  for (int i = 0; i < 12; i++) history.add(inw, 0, ST_RECV, "Ridge Runner", SAY[i % 4], sim::epoch - 900 + i * 60, 1, 20);
  app::openThreadForChannel(1); nav.cancelTransition(); idle(200); clear();      // read once: with something unread it opens there, not at the newest
  for (int t = 0; t < 6; t++) {
    ui_settings.themeId = t; app::applyTheme();
    char nm[40];
    app::openThreadForChannel(1); nav.cancelTransition(); idle(200);
    const auto newest = grab();
#if BOARD_HAS_TOUCH
    {
      touch(TouchEvent::Down, 100, 150);
      for (int i = 0; i < 9; i++) touch(TouchEvent::Drag, 100, 150, 12);
      touch(TouchEvent::Up, 100, 150);
    }
#else
    nav.rotate(-6);
#endif
    idle(600);
    snprintf(nm, sizeof(nm), "newer_t%d", t); shot(nm);
    const auto up = grab();
    ok(up != newest, "scrolled back");
#if BOARD_HAS_TOUCH
    touch(TouchEvent::Down, L::W - 40, L::H - 16); touch(TouchEvent::Tap, L::W - 40, L::H - 16);
    idle(600);
    ok(grab() == newest, "a tap on \"N newer\" goes to the newest message");
#else
    nav.backspace(); idle(600);
    ok(grab() == newest, "backspace, as the bar says, goes to the newest message");
    for (const char* c = "a draft of a few words"; *c; c++) nav.key(*c);
    nav.rotate(-3); idle(200); snprintf(nm, sizeof(nm), "newer_draft_t%d", t); shot(nm);
    nav.backspace(); { int k; ok(String(nav.top()->typed(k)) == "a draft of a few words", "and leaves the draft"); }
    { int k; while (*nav.top()->typed(k)) nav.backspace(); }        // it is kept, and the next round would find it
#endif
    clear(); app::openThreadForChannel(1); nav.cancelTransition(); idle(200);
    // Every pixel the decrypting changes lies on the bubble, never on the page beside it.
    for (int s = 0; s < 4; s++) {
      const uint32_t id = history.last(inw)->id;
      history.add(inw, 0, ST_RECV, "Trailhead", SAY[s], sim::epoch, 1, 20);
      ok(history.last(inw)->id != id, "a message arrives");
      std::vector<std::vector<uint16_t>> film;
      nav.tick();
      for (int f = 0; f < 8; f++) {
        film.push_back(grab());
        if (f == 2) { snprintf(nm, sizeof(nm), "decrypt_t%d_%d", t, s); shot(nm); }
        sim::advance(50); nav.tick();
      }
      idle(3000);
      const auto done = grab();
      if (s == 0) { snprintf(nm, sizeof(nm), "decrypt_t%d_done", t); shot(nm); }
      const uint16_t bg = (uint16_t)(theme.bg << 8 | theme.bg >> 8);
      int moved = 0, off = 0;
      for (auto& f : film) for (int i = L::W * L::BODY_Y; i < L::W * (L::H - 60); i++) if (f[i] != done[i]) { moved++; if (done[i] == bg) off++; }
      snprintf(nm, sizeof(nm), "theme %d, text %d: %d changed, %d outside", t, s, moved, off);
      ok(moved && !off, nm);
    }
    clear();
  }

  // ---- 2000 contacts, one of them heard every second ----
  ui_settings.themeId = 0; app::applyTheme();
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) g_node->channels[i].name[0] = 0;
  g_node->num_contacts = 0;
  walkdata::fill(walkdata::HEAVY);
#if SIM_PAGER
  app::openChats(); nav.cancelTransition(); nav.compose(); shot("chats_2000");
  printf("the chats, all of them: %d us\n", us([] { for (int i = 0; i < 100; i++) { history.gen++; nav.top()->resume(); } }) / 100);
  printf("and with nothing new: %d us\n", us([] { for (int i = 0; i < 100; i++) nav.top()->resume(); }) / 100);
  clear();
#else
  printf("the chats, all of them: %d us\n", us([] { ChatEntry e[8]; for (int i = 0; i < 100; i++) { history.gen++; recentChats(e, 8); } }) / 100);
  printf("and with nothing new: %d us\n", us([] { ChatEntry e[8]; for (int i = 0; i < 100; i++) recentChats(e, 8); }) / 100);
#endif
  // The one walk says what the three a chat said.
  uint16_t cn = 0; ConvKey keys[64];
  const History::Chat* c = history.chats(cn);
  const uint16_t kn = history.conversations(keys, 64);
  bool same = cn >= kn;
  for (int i = 0; i < kn && same; i++)
    same = c[i].k == keys[i] && c[i].last == history.last(keys[i]) && c[i].unread == history.unread(keys[i]) &&
           c[i].mentions == history.unreadMentions(keys[i]) && c[i].mention == history.hasMention(keys[i]);
  ok(same && kn > 20, "the chats' summary is what each chat says itself");

  printf("the contacts opened: %d us\n", us([] { app::openContacts(); }));
  nav.cancelTransition(); nav.compose();
  auto heard = [&](int i) { g_node->contacts[i].lastmod = ++sim::epoch; g_node->simGen++; };
  auto walks = [&](auto f) { const uint32_t w = g_node->simWalks; f(); return (int)(g_node->simWalks - w); };
  int w = walks([&] { idle(60000); });
  printf("a quiet minute: all contacts gone through %d times\n", w);
  ok(w == 0, "a quiet minute goes through the contacts not once");
  w = walks([&] { for (int s = 0; s < 60; s++) { heard(1000 + s); idle(1000); } });
  printf("a busy minute: %d times\n", w);
  ok(w > 5, "a busy one keeps the list fresh");
  // The three ways to sort them.
  {
    nav.rotate(-1);                                   // from the first of them to "sort"
    for (int s = 1; s <= 3; s++) { nav.press(); idle(200); char f[24]; snprintf(f, sizeof(f), "contacts_sort%d", s % 3); shot(f); printf("sorted anew (%s): %d us\n", s == 1 ? "name" : s == 2 ? "distance" : "recent", us([&] { nav.top()->resume(); })); }
    nav.rotate(1);
  }
#if !BOARD_HAS_TOUCH
  w = walks([&] { for (int s = 0; s < 60; s++) { heard(1100 + s % 9); nav.rotate(s % 7 ? 1 : -1); idle(100); } });
  ok(w == 0, "not under a highlight on the move");
  w = walks([&] { idle(3000); });
  ok(w == 1, "once it rests");
#endif
  { dimmer.sleepNow(); const int k = walks([&] { for (int s = 0; s < 40; s++) { heard(1000 + s); idle(1000); } });
    ok(k == 0, "nor with the screen off"); dimmer.wake(); const int j = walks([&] { idle(60); }); ok(j == 1, "and once when it is lit again"); }
#if BOARD_HAS_TOUCH
  touch(TouchEvent::Down, 100, 150);
  for (int i = 0; i < 40; i++) { touch(TouchEvent::Drag, 100, 150, -12); idle(20); }
  w = walks([&] { for (int s = 0; s < 6; s++) { heard(1200 + s); idle(1000); } });
  ok(w == 0, "not under a finger");
  touch(TouchEvent::Up, 100, 150);
  shot("contacts_before");
  w = walks([&] { heard(1300); idle(3000); });
  shot("contacts_after");
  ok(w == 1, "once it has lifted");
#endif
  clear();
  printf("%s: %d checks, %d failed\n", bad ? "FAILED" : "ALL PASS", n, bad);
  return bad ? 1 : 0;
}
