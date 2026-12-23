// This device's own command line: the words a repeater takes over the air, and the answers
// it gives, for the settings a companion has (MeshCore's CommonCLI.cpp is the pattern).
// What only a repeater has says so, rather than "unknown".

#include "app.h"
#include "node.h"
#include "selfcli.h"
#include "settings.h"
#include <time.h>

extern void markUiDirty();

namespace {

NodePrefs& P() { return g_node->prefs(); }

// A whole number or a fraction and nothing after it.
bool number(const char* v, double lo, double hi, double& n) {
  char* end;
  n = strtod(v, &end);
  return end != v && !*end && n >= lo && n <= hi;        // "nan" fails both
}
bool whole(const char* v, long lo, long hi, long& n) {
  char* end;
  n = strtol(v, &end, 10);
  return end != v && !*end && n >= lo && n <= hi;
}
bool onOff(const char* v, bool& on) {
  on = !strcasecmp(v, "on");
  return on || !strcasecmp(v, "off");
}
struct RadioSet { float f = 0, bw = 0; int sf = 0, cr = 0; };
bool radioSet(const char* v, RadioSet& r) {
  char more;
  return sscanf(v, "%f,%f,%d,%d%c", &r.f, &r.bw, &r.sf, &r.cr, &more) == 4 && r.f >= 150 && r.f <= 960 &&
         r.bw >= 7.79 && r.bw <= 500 && r.sf >= 5 && r.sf <= 12 && r.cr >= 5 && r.cr <= 8;
}
void setPlace(double la, double lo) {
  P().node_lat = la; P().node_lon = lo;
  sensors.node_lat = la; sensors.node_lon = lo;
  ui_settings.gpsLivePosition = false; markUiDirty();    // or the GPS puts it back
}

struct Setting {
  const char* name;
  const char* takes;                          // nullptr: only to be looked at
  void (*get)(char* out, size_t cap);
  bool (*set)(const char* v);                 // false: not what it takes
};

const Setting SETTINGS[] = {
  {"name", "up to 31 letters, none of []\\:,?*",
   [](char* o, size_t c) { snprintf(o, c, "%s", P().node_name); },
   [](const char* v) { if (strlen(v) > 31 || strpbrk(v, "[]\\:,?*")) return false; strlcpy(P().node_name, v, sizeof(P().node_name)); return true; }},
  {"radio", "freq,bw,sf,cr  like 910.525,62.5,7,5",
   [](char* o, size_t c) { snprintf(o, c, "%.4f,%.2f,%u,%u", (double)P().freq, (double)P().bw, P().sf, P().cr); },
   [](const char* v) { RadioSet r; if (!radioSet(v, r)) return false;
     P().freq = r.f; P().bw = r.bw; P().sf = (uint8_t)r.sf; P().cr = (uint8_t)r.cr; g_node->applyRadio(); return true; }},
  {"freq", "150 to 960 MHz",
   [](char* o, size_t c) { snprintf(o, c, "%.4f", (double)P().freq); },
   [](const char* v) { double n; if (!number(v, 150, 960, n)) return false; P().freq = (float)n; g_node->applyRadio(); return true; }},
  {"tx", "-9 to 22 dBm",
   [](char* o, size_t c) { snprintf(o, c, "%d", P().tx_power_dbm); },
   [](const char* v) { long n; if (!whole(v, -9, 22, n)) return false; P().tx_power_dbm = (int8_t)n; g_node->applyRadio(); return true; }},
  {"radio.rxgain", "on or off",
   [](char* o, size_t c) { strlcpy(o, P().rx_boosted_gain ? "on" : "off", c); },
   [](const char* v) { bool on; if (!onOff(v, on)) return false; P().rx_boosted_gain = on; g_node->applyRadio(); return true; }},
  {"agc.reset.interval", "seconds, 0 is off, 1020 the most",
   [](char* o, size_t c) { snprintf(o, c, "%u", g_node->agcResetSecs()); },
   [](const char* v) { long n; if (!whole(v, 0, 1020, n)) return false; g_node->setAgcResetSecs((uint16_t)n); return true; }},
  {"af", "0 to 9: this many times as long quiet as sending",
   [](char* o, size_t c) { snprintf(o, c, "%.2f", (double)P().airtime_factor); },
   [](const char* v) { double n; if (!number(v, 0, 9, n)) return false; P().airtime_factor = (float)n; return true; }},
  {"dutycycle", "10 to 100 percent of the time sending",
   [](char* o, size_t c) { snprintf(o, c, "%.1f%%", 100.0 / (P().airtime_factor + 1.0)); },
   [](const char* v) { double n; if (!number(v, 10, 100, n)) return false; P().airtime_factor = (float)(100.0 / n - 1.0); return true; }},
  {"rxdelay", "0 to 20",
   [](char* o, size_t c) { snprintf(o, c, "%.2f", (double)P().rx_delay_base); },
   [](const char* v) { double n; if (!number(v, 0, 20, n)) return false; P().rx_delay_base = (float)n; return true; }},
  {"multi.acks", "0 to 2",
   [](char* o, size_t c) { snprintf(o, c, "%u", P().multi_acks); },
   [](const char* v) { long n; if (!whole(v, 0, 2, n)) return false; P().multi_acks = (uint8_t)n; return true; }},
  {"path.hash.mode", "0, 1 or 2: one, two or three bytes",
   [](char* o, size_t c) { snprintf(o, c, "%u", P().path_hash_mode); },
   [](const char* v) { long n; if (!whole(v, 0, 2, n)) return false; P().path_hash_mode = (uint8_t)n; return true; }},
  {"repeat", "on or off",
   [](char* o, size_t c) { strlcpy(o, P().isRepeatEn() ? "on" : "off", c); },
   [](const char* v) { bool on; if (!onOff(v, on)) return false; P().setRepeatEn(on); return true; }},
  {"lat", "-90 to 90",
   [](char* o, size_t c) { snprintf(o, c, "%.6f", P().node_lat); },
   [](const char* v) { double n; if (!number(v, -90, 90, n)) return false; setPlace(n, P().node_lon); return true; }},
  {"lon", "-180 to 180",
   [](char* o, size_t c) { snprintf(o, c, "%.6f", P().node_lon); },
   [](const char* v) { double n; if (!number(v, -180, 180, n)) return false; setPlace(P().node_lat, n); return true; }},
  {"pin", "6 digits, for bluetooth",
   [](char* o, size_t c) { snprintf(o, c, "%06lu", (unsigned long)blePin()); },
   [](const char* v) { long n; if (strlen(v) != 6 || !whole(v, 100000, 999999, n)) return false; P().ble_pin = (uint32_t)n; return true; }},
  {"public.key", nullptr, [](char* o, size_t) { mesh::Utils::toHex(o, g_node->self_id.pub_key, PUB_KEY_SIZE); }, nullptr},
  {"role", nullptr, [](char* o, size_t c) { strlcpy(o, "companion", c); }, nullptr},
};
constexpr int N = sizeof(SETTINGS) / sizeof(SETTINGS[0]);

// The rest of MeshCore's list, which a companion has nothing of.
const char* const REPEATERS_ONLY[] = {
  "flood.max", "flood.max.advert", "flood.max.unscoped", "flood.advert.interval", "advert.interval", "txdelay",
  "direct.txdelay", "int.thresh", "cad", "loop.detect", "guest.password", "allow.read.only", "owner.info",
  "adc.multiplier", "radio.fem.rxgain", "radio.fem.txgain", "acl",
  "neighbors", "discover.neighbors", "region", "password", "setperm", "tempradio", "powersaving", "log",
};

// "set tx 20": the word after `verb`, and what follows that.
bool split(const char* line, const char* verb, String& what, String& value) {
  const size_t n = strlen(verb);
  if (strncasecmp(line, verb, n) || (line[n] && line[n] != ' ')) return false;
  const char* p = line + n;
  while (*p == ' ') p++;
  const char* e = strchr(p, ' ');
  what = e ? String(p).substring(0, e - p) : String(p);
  value = e ? e : "";
  value.trim();
  return true;
}
const Setting* setting(const String& what) {
  for (const Setting& s : SETTINGS) if (what.equalsIgnoreCase(s.name)) return &s;
  return nullptr;
}
bool repeatersOnly(const String& what) {
  for (const char* s : REPEATERS_ONLY) if (what.equalsIgnoreCase(s)) return true;
  return what.startsWith("bridge.");
}
void noSuch(const String& what, char* out, size_t cap) {
  if (repeatersOnly(what)) strlcpy(out, "ERR: only a repeater has that", cap);
  else if (what.equalsIgnoreCase("prv.key")) strlcpy(out, "ERR: the private key is not shown or set here", cap);
  else strlcpy(out, "Unknown setting (help lists them)", cap);
}

}  // namespace

const char* selfcli::name(int i) { return i >= 0 && i < N ? SETTINGS[i].name : nullptr; }
bool selfcli::canSet(int i) { return i >= 0 && i < N && SETTINGS[i].set; }
String selfcli::now(int i) {
  char b[72] = "";
  if (g_node && i >= 0 && i < N) SETTINGS[i].get(b, sizeof(b));
  return String(b);
}

bool selfcli::question(const char* cmd, String& ask, String& detail) {
  if (!g_node) return false;
  String line = cmd, what, v;
  line.trim();
  if (line.equalsIgnoreCase("reboot")) { ask = "Reboot?"; detail = "this device restarts"; return true; }
  if (!split(line.c_str(), "set", what, v)) return false;
  RadioSet r; double f; bool on;
  if ((what.equalsIgnoreCase("radio") && radioSet(v.c_str(), r)) || (what.equalsIgnoreCase("freq") && number(v.c_str(), 150, 960, f))) {
    ask = "Change the radio?";
    detail = "only devices on the same settings hear each other. to come back: set radio " + now(1);
    return true;
  }
  if (what.equalsIgnoreCase("repeat") && onOff(v.c_str(), on) && on && !P().isRepeatEn()) {
    ask = "Repeat for others?";
    detail = "this device passes on what it hears: more airtime and more battery";
    return true;
  }
  return false;
}

void InwNode::selfCli(const char* typed) {
  String line = typed, what, v;
  line.trim();
  if (!line.length()) return;
  cliAppend("> ", line.c_str());
  char out[CLI_LEN * 2] = "OK";
  auto is = [&](const char* s) { return line.equalsIgnoreCase(s); };
  if (is("ver")) snprintf(out, sizeof(out), "Squatch Mesh " FW_VERSION "\nMeshCore " FIRMWARE_VERSION);
  else if (is("clock")) {
    const time_t t = app::now();
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, sizeof(out), "%02d:%02d - %d/%d/%d UTC", tm.tm_hour, tm.tm_min, tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
  }
  else if (is("advert")) strlcpy(out, advertFlood() ? "OK - Advert sent" : "ERR: not sent", sizeof(out));
  else if (is("advert.zerohop")) strlcpy(out, advertZeroHop() ? "OK - zerohop advert sent" : "ERR: not sent", sizeof(out));
  else if (is("gps advert")) strlcpy(out, P().advert_loc_policy == ADVERT_LOC_NONE ? "none" : "share", sizeof(out));
  else if (is("gps advert none") || is("gps advert share")) {
    P().advert_loc_policy = is("gps advert none") ? ADVERT_LOC_NONE : ADVERT_LOC_SHARE;
    savePrefsNow();
  }
  else if (is("stats-radio")) snprintf(out, sizeof(out), "last rssi %.0f, snr %.1f\nnoise floor %d", (double)lastRssi(), (double)lastSnr(), (int)noiseFloor());
  else if (is("stats-packets")) snprintf(out, sizeof(out), "received %lu, sent %lu\nreceive errors %lu", (unsigned long)rxCount(), (unsigned long)txCount(), (unsigned long)rxErrors());
  else if (is("stats-core")) snprintf(out, sizeof(out), "up %lu min, memory free %u kB", (unsigned long)(millis() / 60000), (unsigned)(ESP.getFreeHeap() / 1024));
  else if (is("reboot")) { app::reboot(); return; }
  else if (split(line.c_str(), "get", what, v)) {
    if (const Setting* s = setting(what)) s->get(out, sizeof(out));
    else noSuch(what, out, sizeof(out));
  }
  else if (split(line.c_str(), "set", what, v)) {
    const Setting* s = setting(what);
    if (!s) noSuch(what, out, sizeof(out));
    else if (!s->set) snprintf(out, sizeof(out), "ERR: %s can only be read", s->name);
    else if (!v.length() || !s->set(v.c_str())) snprintf(out, sizeof(out), "ERR: %s takes %s", s->name, s->takes);
    else {
      savePrefsNow();
      char now[72] = "";
      s->get(now, sizeof(now));
      snprintf(out, sizeof(out), !strcmp(s->name, "pin") ? "OK - %s, after a reboot" : "OK - %s", !strcmp(s->name, "pin") ? v.c_str() : now);
    }
  }
  else if (split(line.c_str(), "help", what, v)) {
    if (!what.length()) {
      strlcpy(out, "get or set, then one of\n", sizeof(out));
      for (int i = 0; i < N; i++) { strlcat(out, SETTINGS[i].name, sizeof(out)); strlcat(out, i < N - 1 ? "  " : "", sizeof(out)); }
      cliAppend("  ", out);
      strlcpy(out, "and by themselves\nver  clock  advert  advert.zerohop  gps advert  stats-core  stats-radio  stats-packets  reboot\nhelp tx says what tx takes", sizeof(out));
    }
    else if (const Setting* s = setting(what)) {
      char now[72] = "";
      s->get(now, sizeof(now));
      snprintf(out, sizeof(out), "%s: %s\nnow %s", s->name, s->takes ? s->takes : "can only be read", now);
    }
    else noSuch(what, out, sizeof(out));
  }
  else {
    const int sp = line.indexOf(' ');
    if (repeatersOnly(sp < 0 ? line : line.substring(0, sp))) strlcpy(out, "ERR: only a repeater has that", sizeof(out));
    else strlcpy(out, "Unknown command (help lists them)", sizeof(out));
  }
  cliAppend("  ", out);
}

// One entry a line of the answer; the console wraps them to its screen.
void InwNode::cliAppend(const char* prefix, const char* text) {
  const char* p = text;
  do {
    const char* nl = strchr(p, '\n');
    size_t n = nl ? (size_t)(nl - p) : strlen(p);
    const char* next = nl ? nl + 1 : p + n;
    if (n > CLI_LEN - 3) {                               // longer than any answer: at a space, never inside a letter
      n = CLI_LEN - 3;
      size_t cut = n;
      while (cut > n / 2 && p[cut] != ' ') cut--;
      if (cut > n / 2) n = cut;
      else while (n && ((uint8_t)p[n] & 0xC0) == 0x80) n--;
      next = p + n + (p[n] == ' ');
    }
    if (cliCount == CLI_LINES) { memmove(cliLog[0], cliLog[1], sizeof(cliLog[0]) * (CLI_LINES - 1)); cliCount--; }
    snprintf(cliLog[cliCount++], sizeof(cliLog[0]), "%s%.*s", prefix, (int)n, p);
    prefix = "  ";
    p = next;
  } while (*p);
  cliGen++;
}
