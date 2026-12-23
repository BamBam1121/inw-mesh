// Things people asked for: the console for this device's own settings (GitHub #15), a chat
// opened at the first unread, days between messages, half-written words kept, all marked as
// read, where the signs are, a map that says why it is empty.
//   sim/run_on_laptop.sh [--tdeck] asked
#include <string>
#include <thread>
#include <vector>
#include "sim.h"
#include "app.h"
#include "clip.h"
#include "ui.h"
#include "node.h"
#include "chats.h"
#include "history.h"
#include "notify.h"
#include "selfcli.h"
#include "settings.h"
#include "regional.h"
#include "walk.h"

#if SIM_PAGER                                  // the wheel held is its menu key, and a chat's is the wheel pressed
#define MENU hold
#else
#define MENU menuKey
#endif

View* makeHomeView();
void openTerminalFor(const uint8_t* pub);

namespace {
int bad = 0, n = 0;
void ok(bool v, const char* what) { n++; printf("%s  %s\n", v ? "pass" : "FAIL", what); if (!v) bad++; }
void idle(int ms) { for (int t = 0; t < ms; t += 20) { sim::advance(20); nav.tick(); } }
void clear() { while (nav.depth() > 1) nav.pop(); nav.cancelTransition(); nav.tick(); }
// Every word on the screen now.
std::string words() {
  std::string s;
  nav.cancelTransition();
  probe::heard = &s; nav.compose(); probe::heard = nullptr;
  return s;
}
bool says(const char* w) { return words().find(w) != std::string::npos; }
void type(const char* s) { for (; *s; s++) nav.key(*s); }
std::string typedNow() { int at = 0; const char* t = nav.top()->typed(at); return t ? t : ""; }
void back(int times) { while (times--) nav.top()->backspace(); }
// The row of a menu that says this, pressed.
bool pick(const char* label) {
  for (int i = 0; i < 60; i++) {
    const std::string s = words();
    // Found by its first letter, as a person with keys would; then row by row.
    if (i == 0) nav.top()->key(label[0]);
    if (probe::menuRow() == label) { nav.top()->press(); idle(300); nav.cancelTransition(); return true; }
    nav.top()->rotate(1);
  }
  printf("      no row \"%s\"\n", label);
  return false;
}
std::string answer(const char* cmd) {            // what the device says to it, all its lines
  g_node->cliClear();
  g_node->sendCli(g_node->self_id.pub_key, cmd);
  std::string s;
  for (int i = 1; i < g_node->cliCount; i++) { if (i > 1) s += "|"; s += g_node->cliLog[i] + 2; }
  return s;
}
}

int askedTest(void (*shot)(const char*)) {
  std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(3)); printf("FAIL  three minutes are up\nFAILED\n"); fflush(stdout); _Exit(3); }).detach();
  app::applyTheme();
  nav.push(makeHomeView());
  char nm[48];
  NodePrefs& p = g_node->prefs();
  for (int i = 0; i < 32; i++) g_node->self_id.pub_key[i] = (uint8_t)(0xA0 + i);

  // ---- the signs no key has: each can be picked into a box, at the cursor ----
  for (int t = 0; t < 6; t++) {
    ui_settings.themeId = t; app::applyTheme();
    String got;
    nav.push(new PromptView("Password", "for the Wi-Fi", "ab", 63, [&](const String& v) { got = v; }, true));
    View* box = nav.top();
    idle(1200); words(); snprintf(nm, sizeof(nm), "signs_box_t%d", t); shot(nm);
    if (!t) {
      nav.rotate(-1); ok(nav.top() == box && says("ab") && says("hides it"), "wheel up shows a password"); nav.rotate(-1); ok(!says("ab"), "and hides it");
    }
    for (int i = 0; i < 32; i++) {
      nav.rotate(1);
      if (nav.top() == box) { ok(false, "wheel down leads to the signs"); break; }
      if (i) nav.rotate(1);                           // where it was left, and on to the next
      if (i == 11) { idle(300); words(); snprintf(nm, sizeof(nm), "signs_t%d", t); shot(nm); }
      nav.press();
    }
    nav.press();
    bool every = got.length() == 34 && got.startsWith("ab");
    for (char c = 0x21; c < 0x7F; c++) if (!isalnum((unsigned char)c) && got.indexOf(c) < 0) every = false;
    ok(every, "every sign can be picked into a password");
    if (!every) printf("      %s\n", got.c_str());
    clip::text() = "x";
    got = "";
    nav.push(new PromptView("Name", "with something copied", "a$b`c<^>|gjpqy", 20, [&](const String& v) { got = v; }));
    idle(1200); words(); snprintf(nm, sizeof(nm), "signs_box2_t%d", t); shot(nm);
    nav.top()->moveCursor(-2, false); nav.rotate(1); nav.key('!'); nav.key('\n');
    ok(got == "a$b`c<^>|gjp!qy", "one typed there goes in where the cursor is");
    got = "";
    nav.push(new PromptView("Name", "", "", 20, [&](const String& v) { got = v; }));
    nav.rotate(1); nav.key('w'); nav.key('w'); nav.key('w'); nav.key('w'); nav.key('a'); nav.key('a'); nav.key('a'); nav.key('a'); nav.key('a'); nav.key('a'); nav.key('a');
    nav.key('s'); nav.key('d'); nav.key('d'); nav.key('x'); nav.key('\n'); nav.key('\n');
    ok(got == "{", "w a s d go about in them, and no letter goes in");
    nav.push(new PromptView("Name", "", "q", 20, [&](const String& v) { got = v; })); View* back1 = nav.top();
    nav.rotate(1); if (!nav.top()->backspace()) nav.pop();
    ok(nav.top() == back1 && typedNow() == "q", "backspace leaves them, and what was typed is there");
    clip::text() = "";
    clear();
    app::openThreadForChannel(1); nav.cancelTransition(); type("a"); nav.press(); idle(300);
    if (!t) shot("emoji_head");
    nav.key('e'); idle(300); nav.press(); ok(typedNow() == "a{", "in a chat: the wheel, e, and the sign is in the message");
    back(2); nav.press(); idle(300); nav.key('q'); idle(300); ok(pick("signs, like # < > ^"), "and from the quick replies"); nav.press(); ok(typedNow() == "{", "too"); back(1);
    clear();
  }
  ui_settings.themeId = 0; app::applyTheme();

  // ---- the console: what each command says ----
  struct { const char *cmd, *say; } CLI[] = {
    {"get radio", "910.5250,62.50,7,5"}, {"set radio 869.618,62.5,8,8", "OK - 869.6180,62.50,8,8"}, {"get freq", "869.6180"},
    {"set radio 869.618,62.5,8", "ERR: radio takes freq,bw,sf,cr  like 910.525,62.5,7,5"},
    {"set radio 869.618,62.5,8,8,", "ERR: radio takes freq,bw,sf,cr  like 910.525,62.5,7,5"},
    {"set radio nan,62.5,8,8", "ERR: radio takes freq,bw,sf,cr  like 910.525,62.5,7,5"},
    {"set radio 869.618,62.5,13,8", "ERR: radio takes freq,bw,sf,cr  like 910.525,62.5,7,5"},
    {"set freq 910.525", "OK - 910.5250"}, {"set freq 10", "ERR: freq takes 150 to 960 MHz"}, {"set freq", "ERR: freq takes 150 to 960 MHz"},
    {"SET TX  20 ", "OK - 20"}, {"set tx 99", "ERR: tx takes -9 to 22 dBm"}, {"set tx abc", "ERR: tx takes -9 to 22 dBm"}, {"get tx", "20"},
    {"set name Ridge Cabin", "OK - Ridge Cabin"}, {"set name a:b", "ERR: name takes up to 31 letters, none of []\\:,?*"}, {"get name", "Ridge Cabin"},
    {"set agc.reset.interval 30", "OK - 28"}, {"get agc.reset.interval", "28"}, {"set agc.reset.interval 5000", "ERR: agc.reset.interval takes seconds, 0 is off, 1020 the most"},
    {"set dutycycle 50", "OK - 50.0%"}, {"get af", "1.00"}, {"set af nan", "ERR: af takes 0 to 9: this many times as long quiet as sending"},
    {"set radio.rxgain off", "OK - off"}, {"set radio.rxgain maybe", "ERR: radio.rxgain takes on or off"},
    {"set repeat on", "OK - on"}, {"set repeat off", "OK - off"}, {"set lat 47.5", "OK - 47.500000"}, {"set lon 181", "ERR: lon takes -180 to 180"},
    {"set multi.acks 1", "OK - 1"}, {"set path.hash.mode 3", "ERR: path.hash.mode takes 0, 1 or 2: one, two or three bytes"},
    {"set pin 1234", "ERR: pin takes 6 digits, for bluetooth"}, {"set public.key 00", "ERR: public.key can only be read"}, {"get role", "companion"},
    {"get public.key", "A0A1A2A3A4A5A6A7A8A9AAABACADAEAFB0B1B2B3B4B5B6B7B8B9BABBBCBDBEBF"},
    {"gps advert share", "OK"}, {"gps advert", "share"}, {"gps advert none", "OK"},
    {"get flood.max", "ERR: only a repeater has that"}, {"neighbors", "ERR: only a repeater has that"}, {"get prv.key", "ERR: the private key is not shown or set here"},
    {"get", "Unknown setting (help lists them)"}, {"settx 3", "Unknown command (help lists them)"}, {"help tx", "tx: -9 to 22 dBm|now 20"},
    {"help nothing", "Unknown setting (help lists them)"}, {"", ""}, {"   ", ""},
  };
  for (auto& c : CLI) {
    const std::string got = answer(c.cmd);
    snprintf(nm, sizeof(nm), "\"%s\"", c.cmd);
    ok(got == c.say, nm);
    if (got != c.say) printf("      said: %s\n", got.c_str());
  }
  ok(p.tx_power_dbm == 20 && p.sf == 8 && !strcmp(p.node_name, "Ridge Cabin") && p.advert_loc_policy == ADVERT_LOC_NONE, "and the settings are what was set");
  // Whatever is typed or pasted: no crash, no setting out of range.
  srand(7);
  static const char* W[] = {"get", "set", "help", "radio", "tx", "name", "freq", "af", "pin", "lat", "repeat", "on", "-", "9999999999999999999999", ",", "1e40", "nan", "\xF0\x9F\x91\x8D", "\xFF\xFE", "%s%n", "agc.reset.interval", "bridge.", ".", "dutycycle", "0", "-0", "inf"};
  bool fine = true;
  for (int i = 0; i < 60000; i++) {
    std::string s;
    for (int k = rand() % 6; k >= 0; k--) { if (rand() % 9) s += W[rand() % 27]; else s += (char)(1 + rand() % 255); if (rand() % 4) s += ' '; if (rand() % 40 == 0) s += std::string(rand() % 400, 'x'); }
    String a, d;
    selfcli::question(s.c_str(), a, d);
    if (s.find("reboot") == std::string::npos) g_node->sendCli(g_node->self_id.pub_key, s.c_str());
    fine = fine && p.freq >= 150 && p.freq <= 960 && p.bw >= 7.7 && p.bw <= 500 && p.sf >= 5 && p.sf <= 12 && p.cr >= 5 && p.cr <= 8 && p.tx_power_dbm >= -9 && p.tx_power_dbm <= 22 &&
           p.airtime_factor >= 0 && p.airtime_factor <= 9 && fabs(p.node_lat) <= 90 && fabs(p.node_lon) <= 180 && strlen(p.node_name) < 32 && g_node->cliCount <= InwNode::CLI_LINES;
  }
  ok(fine, "60000 lines of nonsense: every setting still in range");
  answer("set name Squatch"); answer("set radio 910.525,62.5,7,5"); answer("set tx 22"); g_node->cliClear();

  // ---- the console: asked first, and to be read ----
  openTerminalFor(g_node->self_id.pub_key); nav.cancelTransition(); idle(100);
  View* con = nav.top();
  type("set radio 869.618,62.5,8,8\n"); idle(300);
  ok(nav.top() != con && says("Change the radio?"), "a radio change is asked about"); nav.compose(); shot("cli_question");
  nav.key('n'); idle(300);
  ok(nav.top() == con && p.sf == 7 && typedNow() == "set radio 869.618,62.5,8,8", "no: nothing changed, and it is still there to put right");
  nav.key('\n'); idle(300); nav.key('y'); idle(300);
  ok(nav.top() == con && p.sf == 8 && typedNow() == "", "yes: changed");
  type("set radio 1,2,3\n"); idle(300);
  ok(nav.top() == con && says("ERR"), "a wrong one isn't asked about");
  type("reboot\n"); idle(300);
  ok(says("Reboot?"), "a reboot is asked about"); nav.key('n'); idle(300); back(6);
  answer("set radio 910.525,62.5,7,5"); g_node->cliClear();
  for (int t = 0; t < 6; t++) {
    ui_settings.themeId = t; app::applyTheme();
    g_node->cliClear();
    type("get public.key\n"); type("help\n"); idle(100);
    ok(says("get or set, then one of"), "help is shown from its beginning");
    snprintf(nm, sizeof(nm), "cli_help_t%d", t); shot(nm);
  }
  ui_settings.themeId = 0; app::applyTheme();
  g_node->cliClear(); type("get public.key\n"); idle(100); shot("cli_key");
  { std::string all = words(), hex; for (char c : all) if (c != '\n') hex += c;
    ok(hex.find("A0A1A2A3A4A5A6A7A8A9AAABACADAEAFB0B1B2B3B4B5B6B7B8B9BABBBCBDBEBF") != std::string::npos, "all of a key can be read"); }
#if SIM_PAGER
  nav.top()->press(); idle(300); shot("cli_commands");
#else
  nav.top()->menuKey(); idle(300); shot("cli_commands");
#endif
  ok(pick("set tx") && nav.top() == con && typedNow() == "set tx ", "a setting picked from the list waits for its value");
  type("21\n"); idle(100);
  ok(p.tx_power_dbm == 21, "and takes it");
  clear();

  // ---- a chat opened with more new messages than fit ----
  const ConvKey inw = ConvKey::channel(g_node->channels[1].channel.secret), hike = ConvKey::channel(g_node->channels[2].channel.secret);
  history.clearAll();
  sim::epoch = 1766000000 + 9 * 3600;                    // a morning
  for (int i = 0; i < 6; i++) history.add(inw, 0, ST_RECV, "Trailhead", "seen before", sim::epoch - 3 * 86400 + i * 60, 1, 20);
  history.markRead(inw);
  for (int i = 1; i <= 20; i++) { char s[40]; snprintf(s, sizeof(s), "new number %d.", i); history.add(inw, 0, ST_RECV, "Ridge Runner", s, sim::epoch - (i < 6 ? 90000 : 3600) + i * 60, 1, 20); }
  for (int t = 0; t < 6; t++) {
    ui_settings.themeId = t; app::applyTheme();
    if (t) { history.clearConv(hike); }
    app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
    if (!t) {
      ok(says("new number 1.") && says("NEW") && !says("new number 20."), "it opens at the first unread, under the line");
      ok(says("yesterday"), "with the day they came on");
      ok(says("newer"), "and says how many are under it");
    }
    snprintf(nm, sizeof(nm), "unread_t%d", t); shot(nm);
    clear();
    if (t < 5) { history.clearConv(inw); for (int i = 0; i < 3; i++) history.add(inw, 0, ST_RECV, "Trailhead", "seen before", sim::epoch - 3 * 86400 + i * 60, 1, 20); history.markRead(inw);
      for (int i = 1; i <= 20; i++) { char s[40]; snprintf(s, sizeof(s), "new number %d.", i); history.add(inw, 0, ST_RECV, "Ridge Runner", s, sim::epoch - (i < 4 ? 90000 : 3600) + i * 60, 1, 20); } }
  }
  ui_settings.themeId = 0; app::applyTheme();
  history.clearConv(inw);
  for (int i = 1; i <= 20; i++) { char s[40]; snprintf(s, sizeof(s), "new number %d.", i); history.add(inw, 0, ST_RECV, "Ridge Runner", s, sim::epoch - 3600 + i * 60, 1, 20); }
  app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
  ok(says("new number 1.") && !says("new number 20."), "never opened before: from the first there is");
  int steps = 0;
  for (; steps < 30 && !says("new number 20."); steps++) { nav.top()->rotate(1); idle(300); }
  ok(steps > 8 && steps < 21, "down reads on, a message a step");
  clear();
  app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
  ok(says("new number 20.") && !says("NEW"), "opened again: on the newest");
  history.add(inw, 0, ST_RECV, "Ridge Runner", "and one more", sim::epoch, 1, 20); idle(1500);
  ok(says("and one more"), "what comes in shows at once");
  // Asked for in Settings > Messages: at the newest, with the line where it was.
  clear(); app::openSettings(); nav.cancelTransition(); idle(100);
  nav.top()->key('m'); nav.top()->press(); nav.cancelTransition(); idle(100);
  ok(pick("chats open at"), "Settings > Messages has where a chat opens");
  const bool first = says("first unread");
  for (int t = 0; t < 6; t++) { ui_settings.themeId = t; app::applyTheme(); idle(100); snprintf(nm, sizeof(nm), "opens_t%d", t); shot(nm); }
  ui_settings.themeId = 0; app::applyTheme();
  nav.top()->rotate(-1); idle(300);          // values go up when the wheel turns up
  const bool newest = says("newest") && ui_settings.chatOpens == 1;
  nav.top()->rotate(-1); nav.top()->rotate(1); idle(300);
  const bool back = says("first unread") && !ui_settings.chatOpens;
  nav.top()->rotate(-1); nav.top()->press(); idle(300);
  ok(first && newest && back && ui_settings.chatOpens == 1, "first unread at first, newest one step on, and back");
  for (int c = 0; c < 3; c++) {
    ui_settings.compactChat = c == 1; ui_settings.chatText = c == 2 ? 2 : 0;
    clear(); history.clearConv(inw);
    for (int i = 1; i <= 20; i++) { char s[40]; snprintf(s, sizeof(s), "new number %d.", i); history.add(inw, 0, ST_RECV, "Ridge Runner", s, sim::epoch - 3600 + i * 60, 1, 20); }
    app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
    ok(says("new number 20.") && !says("new number 1.") && !says("newer") && !history.unread(inw), c == 1 ? "opened at the newest, lines" : c ? "opened at the newest, extra large" : "opened at the newest");
    if (!c) {
      for (int i = 0; i < 30; i++) { nav.top()->rotate(-1); idle(300); }
      ok(says("NEW") && says("new number 1."), "up there is the line where the new ones begin");
      shot("opens_newest_up");
    }
  }
  ui_settings.chatOpens = 0; ui_settings.compactChat = false; ui_settings.chatText = 0;
  // Midnight with the chat open.
  clear(); history.clearConv(inw);
  history.add(inw, 0, ST_RECV, "Ridge Runner", "and one more", sim::epoch, 1, 20);
  app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
  ok(says("today"), "today");
  sim::epoch += 15 * 3600; idle(1500);
  ok(says("yesterday") && !says("today"), "past midnight today is yesterday");
  clear();
  history.add(inw, 0, ST_RECV, "Ridge Runner", "just one new", sim::epoch, 1, 20);
  app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
  ok(says("just one new") && says("NEW") && !says("newer"), "room for all that is new: on the newest");
  shot("unread_one");
  // With 200 of them, the picked one stays picked while new ones push the oldest out.
  for (int i = 0; i < 230; i++) history.add(inw, 0, ST_RECV, "Ridge Runner", (String("many ") + i + ".").c_str(), sim::epoch, 1, 20);
  idle(100);
  nav.top()->rotate(-9); idle(1000);
  const bool had = says("many 221.");
  for (int i = 230; i < 240; i++) history.add(inw, 0, ST_RECV, "Ridge Runner", (String("many ") + i + ".").c_str(), sim::epoch, 1, 20);
  idle(1000);
  ok(had && says("many 221.") && !says("many 239."), "read back in a long chat: the page stays where it was");
  for (int s = 0; s < 3; s++) for (int c = 0; c < 2; c++) {         // every size of text, and as lines
    ui_settings.chatText = s; ui_settings.compactChat = c;
    clear(); history.clearConv(inw);
    for (int i = 1; i <= 24; i++) history.add(inw, 0, ST_RECV, "Ridge Runner", (String("sized number ") + i + ".").c_str(), sim::epoch - 86400 + i * 3600, 1, 20);
    app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
    snprintf(nm, sizeof(nm), "size %d%s: at the first unread", s, c ? ", lines" : "");
    ok(says("yesterday") && says("NEW") && !says("24."), nm);
    snprintf(nm, sizeof(nm), "unread_size%d%s", s, c ? "_lines" : ""); shot(nm);
  }
  ui_settings.chatText = 0; ui_settings.compactChat = false;
  clear();

  // ---- half-written words ----
  history.add(hike, 0, ST_RECV, "Trailhead", "Snow at 5000 ft already", sim::epoch - 60, 1, 20);
  app::openThreadForChannel(1); nav.cancelTransition();
  type("meet you at the");
  nav.pop(); nav.cancelTransition(); idle(100);
  app::openChats(); nav.cancelTransition(); idle(100);
  ok(says("draft: ") && says("meet you at the"), "the list marks the chat with something half written");
  for (int t = 0; t < 6; t++) { ui_settings.themeId = t; app::applyTheme(); snprintf(nm, sizeof(nm), "draft_t%d", t); shot(nm); }
  ui_settings.themeId = 0; app::applyTheme();
  clear();
  app::openThreadForChannel(2); nav.cancelTransition();
  ok(typedNow() == "", "another chat has none of it");
  clear();
  app::openThreadForChannel(1); nav.cancelTransition(); idle(100);
  ok(typedNow() == "meet you at the", "and the chat has it still");
  View* chat = nav.top();
#if SIM_PAGER
  nav.top()->press(); idle(300); nav.key('q'); idle(300); shot("quick");
#elif BOARD_KEYS_ONLY
  nav.top()->menuKey(); idle(300); shot("chat_menu");
  ok(pick("quick replies"), "quick replies");
#else
  nav.top()->menuKey(); idle(300); shot("chat_menu");
  nav.pop(); nav.cancelTransition(); nav.top()->press(); idle(300); nav.top()->menuKey(); idle(300);
#endif
  const uint32_t before = history.last(inw)->id;
  ok(pick("Copy that") && nav.top() == chat && history.last(inw)->id != before && !strcmp(history.last(inw)->text, "Copy that"), "a quick reply goes out");
  ok(typedNow() == "meet you at the", "and what was half written stays");
  nav.key('\n'); idle(200);
#if BOARD_KEYS_ONLY
  if (typedNow() != "") { nav.key('\n'); idle(200); }
#endif
  ok(typedNow() == "" && !strcmp(history.last(inw)->text, "meet you at the"), "sent, it is gone");
  clear(); app::openChats(); nav.cancelTransition(); idle(100);
  ok(!says("draft: "), "from the list too");
  // More of them than are kept, and a chat left by the way home.
  clear();
  for (int i = 0; i < 40; i++) { openThread(ConvKey::contact(g_node->contacts[i % g_node->num_contacts].id.pub_key)); type("x"); nav.popToHome(); idle(40); }
  ok(true, "forty chats left half written");

  // ---- mute, favourite, all read ----
  clear();
  history.add(inw, 0, ST_RECV, "Trailhead", "one", sim::epoch, 1, 20); history.add(hike, 0, ST_RECV, "Trailhead", "two", sim::epoch, 1, 20);
  app::openChats(); nav.cancelTransition(); idle(100);
  View* list = nav.top();
  nav.top()->MENU(); idle(300); shot("list_menu");
  nav.top()->press(); idle(100);
#if BOARD_HAS_TOUCH
  nav.top()->press(); idle(100);                        // the ball's first click only shows where it is
#endif
  ok(notifyMode(hike) == NM_MUTED || notifyMode(inw) == NM_MUTED, "the menu's first row mutes the chat");
  setNotifyMode(hike, NM_DEFAULT); setNotifyMode(inw, NM_DEFAULT);
  ok(pick("mark all as read") && history.totalUnread() == 0 && nav.top() == list, "all marked as read"); shot("list_all_read");
  nav.top()->MENU(); idle(300);
  ok(!says("mark all as read"), "with nothing unread it isn't offered");
  clear();
#if !SIM_PAGER                                 // its chats have no menu of their own: contact details is it
  const uint8_t* who = g_node->contacts[4].id.pub_key;
  const bool was = g_node->contacts[4].flags & 1;
  app::openThreadForContact(who); nav.cancelTransition(); idle(100);
  for (int t = 0; t < 6; t += 2) { ui_settings.themeId = t; app::applyTheme(); snprintf(nm, sizeof(nm), "chat_dots_t%d", t); shot(nm); }
  ui_settings.themeId = 0; app::applyTheme();
#if BOARD_HAS_TOUCH && !INW_M9
  { TouchEvent e = {}; e.type = TouchEvent::Down; e.x = e.x0 = L::W - 10; e.y = e.y0 = L::HEAD_Y + 12; nav.touch(e); e.type = TouchEvent::Tap; nav.touch(e); idle(300); }
#else
  nav.top()->menuKey(); idle(300);
#endif
  shot("contact_menu");
  ok(pick("favourite") && ((g_node->contacts[4].flags & 1) != was), "a contact made a favourite from its chat");
  clear();
#endif

  // ---- where the signs are ----
  for (int t = 0; t < 6; t += 2) {
    ui_settings.themeId = t; app::applyTheme();
    app::openKeys(); nav.cancelTransition(); idle(100);
    ok(says("# %"), "the signs no key has are named there");
    for (int s = 0; s < 4; s++) { snprintf(nm, sizeof(nm), "keys_t%d_%d", t, s); shot(nm); nav.top()->rotate(9); idle(600); }
    clear();
  }
  ui_settings.themeId = 0; app::applyTheme();
  app::openTools(); nav.cancelTransition();
  ok(pick("keys: where #, $ and emoji are"), "Tools leads there"); clear();
  printf("%s: %d checks, %d failed\n", bad ? "FAILED" : "ALL PASS", n, bad);
  return bad ? 1 : 0;
}
