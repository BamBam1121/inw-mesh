// Settings grid and its menus. Mesh values are saved a few seconds after the
// last change so spinning a value doesn't wear the flash.

#include <Preferences.h>
#include "app.h"
#include "node.h"
#include "flow.h"
#include "clip.h"
#include "history.h"
#include "dataio.h"
#include "haptic.h"
#include "gps.h"
#include "backlight.h"
#include "netwifi.h"
#include "power.h"
#include "eco_power.h"
#include "cpu_sleep.h"
#include "battery.h"
#include "notify.h"
#include "ota.h"
#include "bugreport.h"
#include "logstore.h"
#include "regional.h"
#include "regions.h"
#include "motion.h"
#include <algorithm>
#include <SPIFFS.h>
#include <SD.h>
#include "qrview.h"

extern void markPrefsDirty();
extern void markUiDirty();
extern void gpsPower(bool on);
extern void deviceInfoPage();
extern void logsPage();
extern LogStore logs;
extern void joinChannelFlow();

static NodePrefs& P() { return g_node->prefs(); }

// The mark "start fresh" leaves (dataio.cpp): missing contacts are missing on purpose.
static void markForgotten(bool on) {
  Preferences p;
  if (!p.begin("inw-fresh", false)) return;
  if (on) { p.putUChar("fresh", 1); p.putUChar("noimp", 1); }
  else { p.remove("fresh"); p.remove("noimp"); p.remove("card"); }
  p.end();
}

// Radios stay off while battery saver is on; say why instead of silently ignoring.
static bool saverBlocks() {
  if (!power::saver()) return false;
  nav.toast("battery saver is on - turn it off in Battery first", 3000);
  return true;
}

// ---- profile ------------------------------------------------------------------------------
static void profileMenu() {
  auto* m = new MenuView("Profile");
  m->rebuild = [](MenuView& v) {
    v.value("name", []() -> String { return String(P().node_name); }, [] {
      prompt("Node name", "how you appear on the mesh", P().node_name, 31, [](const String& s) {
        if (!s.length()) return;
        strlcpy(P().node_name, s.c_str(), sizeof(P().node_name));
        g_node->savePrefsNow();
        nav.toast("saved - advert to tell the mesh");
      });
    });
    v.value("public key", []() -> String { char h[20]; mesh::Utils::toHex(h, g_node->self_id.pub_key, 6); return String(h) + "...  copy"; },
            [] { char h[65]; mesh::Utils::toHex(h, g_node->self_id.pub_key, 32); clip::copy(h, "public key"); });
    v.action("show my QR code", [] { qr::showMine(); });   // the MeshCore app scans it to add you
    v.header("position");
    v.info("advert position", []() -> String {
      if (!P().node_lat && !P().node_lon) return String("not set");
      return String(P().node_lat, 5) + ", " + String(P().node_lon, 5); });
    v.toggle("share position in adverts", [] { return P().advert_loc_policy != ADVERT_LOC_NONE; },
             [] { P().advert_loc_policy = P().advert_loc_policy ? ADVERT_LOC_NONE : ADVERT_LOC_SHARE; markPrefsDirty(); });
    v.adjust("position accuracy", []() -> String {
               static const char* const N[] = {"exact", "about 100 m", "about 500 m", "about 1 km"};
               return N[min<int>(app::locPrecision(), 3)];
             },
             [](int d) { app::setLocPrecision((uint8_t)constrain((int)app::locPrecision() + d, 0, 3)); });
    v.toggle("follow gps live", [] { return ui_settings.gpsLivePosition; },
             [] { ui_settings.gpsLivePosition = !ui_settings.gpsLivePosition; markUiDirty(); });
    v.action("set from gps now", [] {
      if (!gps.hasFix()) { nav.toast("no gps fix yet"); return; }
      P().node_lat = gps.fix().lat; P().node_lon = gps.fix().lon;
      sensors.node_lat = P().node_lat; sensors.node_lon = P().node_lon;
      g_node->savePrefsNow(); nav.toast("position set");
    });
    v.action("enter position", [] {
      prompt("Position", "lat,lon  e.g. 47.6588,-117.4260", "", 30, [](const String& s) {
        const int c = s.indexOf(',');
        if (c < 0) { nav.toast("use lat,lon"); return; }
        const double la = s.substring(0, c).toDouble(), lo = s.substring(c + 1).toDouble();
        if (fabs(la) > 90 || fabs(lo) > 180 || (la == 0 && lo == 0)) { nav.toast("not a valid position"); return; }
        ui_settings.gpsLivePosition = false; markUiDirty();
        P().node_lat = la; P().node_lon = lo; sensors.node_lat = la; sensors.node_lon = lo;
        g_node->savePrefsNow(); nav.toast("position set (gps follow off)");
      });
    });
    v.action("clear position", [] {
      P().node_lat = 0; P().node_lon = 0; sensors.node_lat = 0; sensors.node_lon = 0;
      ui_settings.gpsLivePosition = false; markUiDirty();
      g_node->savePrefsNow(); nav.toast("cleared");
    });
    v.header("announce");
    v.action("advert nearby now", [] { nav.toast(g_node->advertZeroHop() ? "sent" : "failed"); });
    v.action("advert whole mesh now", [] { nav.toast(g_node->advertFlood() ? "sent" : "failed"); });
    v.adjust("auto advert (flood) every", []() -> String {
      return ui_settings.autoAdvertHours ? String(ui_settings.autoAdvertHours) + " h" : String("off"); },
      [](int d) { ui_settings.autoAdvertHours = constrain(ui_settings.autoAdvertHours + d, 0, 48); markUiDirty(); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// ---- radio & mesh -----------------------------------------------------------------------------
static const float BWS[] = {7.8f, 10.4f, 15.6f, 20.8f, 31.25f, 41.7f, 62.5f, 125.0f, 250.0f, 500.0f};

static void radioChanged() { g_node->applyRadio(); markPrefsDirty(); }

// ---- where you are: region preset, time zone, first-start setup -------------------------------
// Some presets share their radio settings (USA and Canada; Netherlands, Hungary and
// Slovakia) and differ at most in the path hash size, which several leave alone. Going
// by the radio's settings alone, the first of them in the list was always the one
// ticked: on a mesh using 3-byte hashes, picking USA left the tick on Canada. So the
// preset that was picked is remembered (its own NVS key, the settings blob untouched)
// and wins for as long as the radio still matches it.
static bool regionMatches(int i) {
  const regional::Region& r = regional::REGIONS[i];
  return fabsf(P().freq - r.freq) < 0.0006f && fabsf(P().bw - r.bw) < 0.05f && P().sf == r.sf && P().cr == r.cr &&
         (r.hashMode < 0 || P().path_hash_mode == r.hashMode);
}
static int s_regionPick = -2;                // -2: not read yet; -1: none
static int regionPick() {
  if (s_regionPick == -2) {
    Preferences p;
    s_regionPick = -1;
    if (p.begin("inw-region", true)) { s_regionPick = (int)p.getInt("pick", -1); p.end(); }
  }
  return s_regionPick;
}
static void setRegionPick(int i) {
  s_regionPick = i;
  Preferences p;
  if (p.begin("inw-region", false)) { p.putInt("pick", i); p.end(); }
}

// The preset the radio is on now, or -1 for custom settings.
static int currentRegion() {
  if (!g_node) return -1;
  const int pick = regionPick();
  if (pick >= 0 && pick < regional::REGION_COUNT && regionMatches(pick)) return pick;
  for (int i = 0; i < regional::REGION_COUNT; i++) if (regionMatches(i)) return i;
  return -1;
}
static String regionName() { const int i = currentRegion(); return i < 0 ? String("custom") : String(regional::REGIONS[i].name); }

static void applyRegion(int i) {
  const regional::Region& r = regional::REGIONS[i];
  P().freq = r.freq; P().bw = r.bw; P().sf = r.sf; P().cr = r.cr;
  if (r.hashMode >= 0) P().path_hash_mode = r.hashMode;
  setRegionPick(i);
  radioChanged();
}

// The zone's name without its example cities, for the narrow spots.
static String zoneShort() {
  String n = regional::zoneName();
  const int b = n.indexOf(" (");
  return b > 0 ? n.substring(0, b) : n;
}
static void setZone(uint8_t z) { ui_settings.tzZone = z; markUiDirty(); nav.statusChanged(); }

// next: during setup, where picking one (or keeping what's there) goes on to.
static void regionMenu(const char* title, std::function<void()> next) {
  auto* m = new MenuView(title);
  if (next) m->action("keep this radio  (" + String(P().freq, 3) + " MHz)", next);
  for (int i = 0; i < regional::REGION_COUNT; i++)
    m->toggle(regional::REGIONS[i].name, [i] { return currentRegion() == i; }, [i, next] {
      applyRegion(i);
      // A new pager's map opens over Spokane until the GPS has a fix: open it over
      // the region picked instead.
      if (next && fabsf(ui_settings.mapLat - 47.6588f) < 0.001f && fabsf(ui_settings.mapLon + 117.4260f) < 0.001f) {
        ui_settings.mapLat = regional::REGIONS[i].lat; ui_settings.mapLon = regional::REGIONS[i].lon;
        ui_settings.mapZoom = regional::REGIONS[i].zoom; markUiDirty();
      }
      if (next) next(); else nav.toast((String("radio set: ") + regional::REGIONS[i].name).c_str());
    });
  nav.push(m);
}

static void zoneMenu(const char* title, std::function<void()> next) {
  auto* m = new MenuView(title);
  if (next) m->action("keep  " + regional::zoneName(), next);
  for (int i = 0; i < regional::ZONE_COUNT; i++)
    m->toggle(regional::ZONES[i].name, [i] { return ui_settings.tzZone == i + 1; }, [i, next] {
      setZone(i + 1);
      if (next) next();
    });
  if (!next)
    m->adjust("or a fixed offset", [] { return ui_settings.tzZone ? String("-") : regional::fixedOffsetName(); },
              [](int d) {
                if (ui_settings.tzZone) ui_settings.tzMinutes = regional::offsetMin(app::now());   // start from the zone's
                else ui_settings.tzMinutes = constrain(ui_settings.tzMinutes + d * 30, -720, 840);
                setZone(0);
              });
  nav.push(m);
}

// Shown once, on a pager's first start (and once after the update that brought it):
// its radio region, time zone, and clock and units. Each step can keep what's there;
// backing out of step 1 (before the radio region is settled) leaves it for the next
// start. Once past step 1 it counts as done: a German pager owner kept getting the
// whole setup at every start (help desk, 1.2.8, 2026-10-12), and stopping after the
// region is a fair place to stop - time zone and units are in Settings.
static View* s_setupBelow = nullptr;
static void setupUnits() {
  auto* m = new MenuView("Setup 3/3  clock and units");
  m->toggle("24-hour clock", [] { return ui_settings.clock24; },
            [] { ui_settings.clock24 = !ui_settings.clock24; markUiDirty(); nav.statusChanged(); });
  m->toggle("distances in miles", [] { return ui_settings.miles; },
            [] { ui_settings.miles = !ui_settings.miles; markUiDirty(); });
  m->action("done", [] {
    ui_settings.setupDone = 1;
    markUiDirty();
    nav.popTo(s_setupBelow);
    nav.toast("all set");
  });
  nav.push(m);
}
static void setupZone() {
  ui_settings.setupDone = 1;                // the radio region is settled: no more setup at start
  markUiDirty();
  zoneMenu("Setup 2/3  time zone", setupUnits);
}
void startSetup() {
  s_setupBelow = nav.top();
  if (g_node) regionMenu("Setup 1/3  your radio region", setupZone);
  else setupZone();
}

static void scopeMenu(const uint8_t* secret);   // region scope, below

static void radioMenu() {
  auto* m = new MenuView("Radio & Mesh");
  m->rebuild = [](MenuView& v) {
    v.submenu("region preset", [] { regionMenu("Region presets", nullptr); }, [] { return regionName(); });
    v.adjust("frequency", []() -> String { return String(P().freq, 4) + " MHz"; },
             [](int d) { P().freq = constrain(P().freq + d * 0.0125f, 150.0f, 960.0f); radioChanged(); });
    v.action("type a frequency", [] {
      prompt("Frequency", "MHz, e.g. 910.525", String(P().freq, 4), 10, [](const String& s) {
        const float f = s.toFloat();
        if (f < 150 || f > 960) { nav.toast("out of range"); return; }
        P().freq = f; radioChanged(); nav.toast("frequency set");
      });
    });
    v.adjust("bandwidth", []() -> String { return String(P().bw, 2) + " kHz"; }, [](int d) {
      int i = 0;
      for (int k = 0; k < 10; k++) if (BWS[k] <= P().bw + 0.01f) i = k;
      P().bw = BWS[constrain(i + d, 0, 9)]; radioChanged();
    });
    v.adjust("spreading factor", []() -> String { return String(P().sf); }, [](int d) { P().sf = constrain(P().sf + d, 5, 12); radioChanged(); });
    v.adjust("coding rate", []() -> String { return "4/" + String(P().cr); }, [](int d) { P().cr = constrain(P().cr + d, 5, 8); radioChanged(); });
    v.adjust("tx power", []() -> String { return String(P().tx_power_dbm) + " dBm"; },
             [](int d) { P().tx_power_dbm = constrain(P().tx_power_dbm + d, -9, 22); radioChanged(); });
    v.toggle("rx boosted gain", [] { return P().rx_boosted_gain != 0; },
             [] { P().rx_boosted_gain = !P().rx_boosted_gain; radioChanged(); });
    v.adjust("agc reset every", []() -> String { const uint16_t s = g_node->agcResetSecs(); return s ? String(s) + " s" : String("off"); },
             [](int d) { g_node->setAgcResetSecs((uint16_t)constrain((int)g_node->agcResetSecs() + d * 4, 0, 1020)); });
    v.header("mesh");
    v.submenu("default region scope", [] { scopeMenu(nullptr); }, []() -> String {
      const char* d = regions::defaultName();
      return *d ? String(d) : String("none");
    });
    v.toggle("client repeat (forward packets)", [] { return P().isRepeatEn(); }, [] {
      P().setRepeatEn(!P().isRepeatEn()); markPrefsDirty();
      nav.toast(P().isRepeatEn() ? "repeating: this node now relays traffic" : "repeat off");
    });
    v.adjust("path hash size", []() -> String { return String(P().path_hash_mode + 1) + " byte"; },
             [](int d) { P().path_hash_mode = constrain(P().path_hash_mode + d, 0, 2); markPrefsDirty(); });
    v.adjust("extra acks", []() -> String { return String(P().multi_acks); },
             [](int d) { P().multi_acks = constrain(P().multi_acks + d, 0, 2); markPrefsDirty(); });
    v.adjust("airtime factor", []() -> String { return String(P().airtime_factor, 1); },
             [](int d) { P().airtime_factor = constrain(P().airtime_factor + d * 0.5f, 0.0f, 9.0f); markPrefsDirty(); });
    v.adjust("rx delay base", []() -> String { return String(P().rx_delay_base, 1); },
             [](int d) { P().rx_delay_base = constrain(P().rx_delay_base + d * 0.5f, 0.0f, 20.0f); markPrefsDirty(); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// ---- channels ------------------------------------------------------------------------------------
// ---- region scope ----------------------------------------------------------------------------------
// Where messages flood: everywhere (plain flood), or only through the repeaters that
// serve a region (regions.h). A repeater passes a region's messages on only if it
// has that exact region (spelling and capitals), so the safe way to choose is from
// what the repeaters in range say they serve: RegionScanView asks them.

// What the repeaters in range say they carry (regions::Scan), as the app's
// Discover Regions: every region with how many carry it, to pick one; and how many
// still pass messages with no region. pick(name) gets the region chosen.
class RegionScanView : public MenuView {
public:
  explicit RegionScanView(std::function<void(const char*)> pick) : MenuView("Discover regions"), _pick(pick) {
    refreshMs = 500;
    _scan.start();
    refresh();
  }
  void tick() override {
    MenuView::tick();
    if (_scan.tick()) refresh();
  }

private:
  void refresh() {
    const int f = _focus, s = _scroll;
    _rows.clear();
    if (_scan.failed()) {
      info("radio busy", [] { return String("try again in a moment"); });
    } else {
      const String state = _scan.done() ? String("done") : _scan.asking() ? String("asking a repeater...") : String("listening...");
      info(state, [this] { return String(_scan.answered) + " answered"; });
    }
    for (int i = 0; i < _scan.count(); i++) {
      const String nm = _scan.name(i);
      const int c = _scan.servedBy(i);
      value(nm, [c] { return String(c) + (c == 1 ? " repeater" : " repeaters"); },
            [this, nm] { auto fn = _pick; nav.pop(); fn(nm.c_str()); });
    }
    if (_scan.answered) {
      const int w = _scan.wholeMesh, a = _scan.answered;
      info("no region (unscoped)", [w, a] { return String(w) + " of " + String(a) + " pass it"; });
    }
    if (_scan.done() && !_scan.answered)
      info(_scan.silent ? "no answer" : "no repeaters in range", [] { return String("try closer to one"); });
    if (_scan.added) {
      const int a = _scan.added;
      info("added to contacts", [a] { return String(a) + (a == 1 ? " repeater" : " repeaters"); });
    }
    if (_scan.full) {
      const int u = _scan.full;
      info("contacts full, skipped", [u] { return String(u) + (u == 1 ? " repeater" : " repeaters"); });
    }
    _focus = constrain(f, 0, max(0, (int)_rows.size() - 1));
    _scroll = s;
    dirty = true;
  }

  std::function<void(const char*)> _pick;
  regions::Scan _scan;
};

// The app's Set Region Scope (secret: that channel) and Default Region Scope
// (nullptr): pick from the regions added, clear it, discover what the repeaters
// in range carry, or add one by name. A channel with no region follows the
// default; the default with none is plain flood.
static void regionListMenu();
static void scopeMenu(const uint8_t* secret) {
  struct Who { bool channel; uint8_t s[16]; } who{secret != nullptr, {0}};
  if (secret) memcpy(who.s, secret, 16);
  auto* m = new MenuView(secret ? "Set region scope" : "Default region scope");
  m->rebuild = [who](MenuView& v) {
    auto current = [who]() -> String {
      return who.channel ? String(regions::forChannel(who.s)) : String(regions::defaultName());
    };
    auto set = [who](const char* name) {
      if (who.channel) regions::setForChannel(who.s, name); else regions::setDefault(name);
      if (*name) nav.toast((String("region scope: ") + name).c_str());
      else if (who.channel) nav.toast(*regions::defaultName() ? (String("scope cleared: default ") + regions::defaultName()).c_str()
                                                             : "scope cleared: no region");
      else nav.toast("no default region: flood");
    };
    auto setAndClose = [set](const char* name) { nav.pop(); set(name); };
    v.header("only repeaters that carry it pass it on");
    const char* d = regions::defaultName();
    const String none = who.channel ? (*d ? String("clear scope (default ") + d + ")" : String("clear scope (no region)"))
                                    : String("none: flood");
    v.toggle(none, [current] { return current().length() == 0; }, [setAndClose] { setAndClose(""); });
    char names[regions::LIST_MAX][regions::NAME_LEN + 1];
    const int n = regions::list(names, regions::LIST_MAX);
    for (int i = 0; i < n; i++) {
      const String nm = names[i];
      v.toggle(nm, [current, nm] { return current() == nm; }, [setAndClose, nm] { setAndClose(nm.c_str()); });
    }
    v.action("discover regions", [setAndClose] {
      nav.push(new RegionScanView([setAndClose](const char* c) { setAndClose(c); }));
    });
    v.action("+ add a region", [set] {
      prompt("Add a region", "its name, exactly as the repeaters have it", "", regions::NAME_LEN, [set](const String& s) {
        char name[regions::NAME_LEN + 1];
        const char* err = nullptr;
        if (!s.length()) return;                 // nothing typed: nothing changes
        if (!regions::clean(s.c_str(), name, sizeof(name), &err)) { nav.toast(err); return; }
        // A name no repeater near here carries means messages that go nowhere.
        const String nm = name;
        confirm("Use " + nm + "?", "repeaters that don't carry it drop these messages. spelling and capitals must match",
                [set, nm] { regions::add(nm.c_str()); nav.pop(); set(nm.c_str()); });
      });
    });
    if (n) v.action("edit the list", [] { regionListMenu(); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// The regions added, to remove ones no longer wanted. Removing one from the list
// leaves any channel or default using it as it is.
static void regionListMenu() {
  auto* m = new MenuView("Regions added");
  m->rebuild = [](MenuView& v) {
    char names[regions::LIST_MAX][regions::NAME_LEN + 1];
    const int n = regions::list(names, regions::LIST_MAX);
    if (!n) v.info("none yet", [] { return String(""); });
    for (int i = 0; i < n; i++) {
      const String nm = names[i];
      v.action("remove " + nm, [nm] {
        confirm("Remove " + nm + "?", "from the list; channels using it keep it", [nm] { regions::remove(nm.c_str()); nav.toast("removed"); });
      });
    }
  };
  m->rebuild(*m);
  nav.push(m);
}

// Opened from a channel's chat (its message menu, or the T-Deck's header).
void openChannelRegionScope(const uint8_t* secret16) { scopeMenu(secret16); }

static void channelMenu(int idx) {
  ChannelDetails ch;
  if (!g_node->getChannel(idx, ch) || !ch.name[0]) return;
  auto* m = new MenuView(ch.name);
  uint8_t secret[16];
  memcpy(secret, ch.channel.secret, 16);
  m->action("open chat", [idx] { app::openThreadForChannel(idx); });
  m->value("notifications", [secret]() -> String { return notifyModeName(notifyMode(ConvKey::channel(secret))); }, [secret] {
    const ConvKey k = ConvKey::channel(secret);
    setNotifyMode(k, (notifyMode(k) + 1) % NM_COUNT);      // press to cycle
  });
  m->value("region scope", [secret]() -> String {
    const char* own = regions::forChannel(secret);
    if (*own) return String(own);
    return *regions::defaultName() ? String("default ") + regions::defaultName() : String("none");
  }, [secret] { scopeMenu(secret); });
  m->info("key", [secret]() -> String { char h[40]; mesh::Utils::toHex(h, secret, 16); return String(h); });
  m->action("copy key", [secret] { char h[40]; mesh::Utils::toHex(h, secret, 16); clip::copy(h, "channel key"); });
  m->info("messages", [secret]() -> String { return String(history.count(ConvKey::channel(secret))); });
  m->action("mark all read", [secret] { history.markRead(ConvKey::channel(secret)); nav.toast("done"); });
  m->action("clear history", [secret] {
    confirm("Clear channel history?", "removes these messages from this device",
            [secret] { history.clearConv(ConvKey::channel(secret)); nav.toast("cleared"); });
  });
  m->action("leave channel", [idx] {
    confirm("Leave channel?", "you can re-join it with the same name or key",
            [idx] { g_node->removeChannel(idx); nav.pop(); nav.toast("left"); });
  });
  nav.push(m);
}

void addPrivateChannelFlow();      // chats.cpp
static void channelsMenu() {
  auto* m = new MenuView("Channels");
  m->rebuild = [](MenuView& v) {
    int n = 0;
    for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
      ChannelDetails ch;
      if (!g_node->getChannel(i, ch) || !ch.name[0]) continue;
      n++;
      const uint8_t* s = ch.channel.secret;
      ConvKey k = ConvKey::channel(s);
      v.submenu(ch.name, [i] { channelMenu(i); }, [k]() -> String { const uint16_t u = history.unread(k); return u ? String(u) + " new" : String(""); });
    }
    v.header(String(n) + " of " + String(MAX_GROUP_CHANNELS) + " slots used");
    v.action("+ join #hashtag channel", [] { joinChannelFlow(); });
    v.action("+ add private channel (key)", [] { addPrivateChannelFlow(); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// ---- auto add ------------------------------------------------------------------------------------
#ifndef AUTO_ADD_OVERWRITE_OLDEST
#define AUTO_ADD_OVERWRITE_OLDEST (1 << 0)
#define AUTO_ADD_CHAT             (1 << 1)
#define AUTO_ADD_REPEATER         (1 << 2)
#define AUTO_ADD_ROOM_SERVER      (1 << 3)
#define AUTO_ADD_SENSOR           (1 << 4)
#endif

// Forget contacts not heard for a while. Each choice shows how many it would
// remove before anything happens; favourites and contacts with no heard time are
// always kept; the SD mirror is refreshed first so the list can be recovered
// (Backups -> recover missing contacts).
static bool backedUp(bool card) {            // card: a backup was promised. false: it failed, and that has been said
  const char* r = sdBackupNow();
  if (!card || !strncmp(r, "backed up", 9)) return true;
  nav.toast((String(sdMounted() ? r : "the sd card is gone") + ". nothing was forgotten").c_str(), 5000);
  return false;
}
static void tidyContactsMenu() {
  auto* m = new MenuView("Tidy old contacts");
  m->rebuild = [](MenuView& v) {
    if (!app::timeValid()) { v.info("clock not set yet", []() -> String { return String("needs the time to judge 'old'"); }); return; }
    v.info("contacts", []() -> String { return String(g_node->getNumContacts()); });
    v.header("not heard in...");
    static const uint16_t DAYS[] = {30, 90, 180, 365};
    for (uint16_t d : DAYS) {
      const int n = g_node->countStale(d);
      const String label = String(d) + " days: " + String(n) + (n == 1 ? " contact" : " contacts");
      v.action(label, [d, n] {
        if (n <= 0) { nav.toast("nothing that old"); return; }
        const bool card = sdMount();
        confirm("Forget " + String(n) + " contacts?", "not heard in " + String(d) + " days. favourites are kept. " +
                (card ? "backed up to sd first." : "no sd card, so no backup: this can't be undone."),
                [d, card] {
                  nav.busy(card ? "backing up, then tidying..." : "one moment...");
                  if (!backedUp(card)) return;
                  const int gone = g_node->forgetStale(d);
                  logs.add(LOG_INFO, "tidied %d contacts not heard in %u days", gone, d);
                  nav.toast((String("forgot ") + gone + " contacts").c_str(), 3000);
                  nav.pop();
                });
      });
    }
    v.info("kept always", []() -> String { return String("favourites, and contacts never heard by time"); });
  };
  m->rebuild(*m);
  nav.push(m);
}

static void autoAddMenu() {
  auto* m = new MenuView("Contacts & auto-add");
  auto addBit = [](MenuView& v, const char* label, uint8_t b) {
    v.toggle(label, [b] { return (P().autoadd_config & b) != 0; }, [b] { P().autoadd_config ^= b; markPrefsDirty(); });
  };
  m->rebuild = [addBit](MenuView& v) {
    v.toggle("add everyone automatically", [] { return (P().manual_add_contacts & 1) == 0; },
             [] { P().manual_add_contacts ^= 1; markPrefsDirty(); });
    if (P().manual_add_contacts & 1) {
      v.header("only add these automatically");
      addBit(v, "chat users", AUTO_ADD_CHAT);
      addBit(v, "repeaters", AUTO_ADD_REPEATER);
      addBit(v, "room servers", AUTO_ADD_ROOM_SERVER);
      addBit(v, "sensors", AUTO_ADD_SENSOR);
    }
    addBit(v, "overwrite oldest when full", AUTO_ADD_OVERWRITE_OLDEST);
    v.adjust("max hops away", []() -> String { return P().autoadd_max_hops ? String(P().autoadd_max_hops - 1) : String("any"); },
             [](int d) { P().autoadd_max_hops = constrain(P().autoadd_max_hops + d, 0, 64); markPrefsDirty(); });
    v.info("contacts", []() -> String { return String(g_node->getNumContacts()) + " / " + String(MAX_CONTACTS); });
    v.action("import contacts from sd export", [] { nav.busy("importing, one moment..."); nav.toast(importJsonNow(), 4000); });
    v.action("tidy old contacts", [] { tidyContactsMenu(); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// ---- bluetooth --------------------------------------------------------------------------------------
static void bluetoothMenu() {
  auto* m = new MenuView("Bluetooth (phone app)");
  m->toggle("bluetooth", [] { return bleEnabled(); }, [] {
    if (saverBlocks()) return;
    ui_settings.ble = !bleEnabled();
    bleSetEnabled(ui_settings.ble);
    markUiDirty();
  });
  m->info("status", []() -> String { return String(bleConnected() ? "phone connected" : bleEnabled() ? "waiting for phone" : "off"); });
  m->info("pairing pin", []() -> String { char b[10]; snprintf(b, sizeof(b), "%06lu", (unsigned long)blePin()); return String(b); });
  m->info("device name", []() -> String { return String(BLE_NAME_PREFIX) + P().node_name; });
  m->action("set pairing pin", [] {
    prompt("Pairing PIN", "6 digits (applies after reboot)", "", 6, [](const String& s) {
      const long v = s.toInt();
      if (s.length() != 6 || v < 100000) { nav.toast("use 6 digits, not starting with 0"); return; }
      P().ble_pin = (uint32_t)v; g_node->savePrefsNow(); nav.toast("saved - reboot to apply");
    });
  });
  nav.push(m);
}


// ---- wi-fi -------------------------------------------------------------------------------------
class WifiScanView : public View {
public:
  WifiScanView() { wifi::startScan(); }
  void tick() override {                         // a list that is in doesn't change by itself
    const int now = wifi::scanDone() ? wifi::scanCount() : -1;
    if (now != _shown) { _shown = now; dirty = true; }
  }
  void rotate(int d) override { const int n = wifi::scanCount(); if (n) { _f = ((_f + d) % n + n) % n; dirty = true; } }
  void key(char c) override { if (c == 'r') { wifi::startScan(); _f = 0; } else if (c == '\n') press(); }
  void press() override {
    if (!wifi::scanDone() || !wifi::scanCount()) return;
    const String ss = wifi::scanSsid(_f);
    if (!ss.length()) return;
    if (wifi::scanEnterprise(_f)) { nav.toast("needs a username login (work/school): not supported"); return; }
    if (wifi::scanOpen(_f)) { wifi::save(ss.c_str(), ""); nav.pop(); nav.toast("joining open network"); return; }
    prompt("Password", ss, "", 63, [ss](const String& pw) {
      wifi::save(ss.c_str(), pw.c_str());
      nav.pop();                          // back out of the scan list
      nav.toast("saved - connecting");
    }, true);
  }
  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    drawHeader(g, "Wi-Fi networks", wifi::scanDone() ? "2.4 GHz only   r = rescan" : "scanning...");
    const int n = wifi::scanCount();
    if (!wifi::scanDone()) { g.setTextColor(t.dim, t.bg); g.drawString("looking for networks...", 14, L::BODY_Y + 10); return; }
    if (!n) { g.setTextColor(t.dim, t.bg); g.drawString("nothing found. r to rescan", 14, L::BODY_Y + 10); return; }
    const int visible = 8;
    if (_f < _top) _top = _f;
    if (_f >= _top + visible) _top = _f - visible + 1;
    for (int i = _top; i < n && i < _top + visible; i++) {
      const int y = L::BODY_Y + (i - _top) * L::ROW_H;
      const bool on = i == _f;
      const uint16_t bg = on ? t.focus : t.bg;
      if (on) { g.fillRect(0, y, L::W, L::ROW_H, bg); g.fillRect(0, y, 3, L::ROW_H, t.green); }
      char r[24];
      snprintf(r, sizeof(r), "%s %d dBm", wifi::scanOpen(i) ? "open" : wifi::scanEnterprise(i) ? "login" : "", wifi::scanRssi(i));
      const char* nm = wifi::scanSsid(i);
      g.setTextColor(on ? t.green : t.white, bg);
      drawUtf8(g, *nm ? nm : "(hidden)", 12, y + 2, L::W - 34 - g.textWidth(r));
      g.setTextColor(t.dim, bg);
      g.drawString(r, L::W - 12 - g.textWidth(r), y + 2);
    }
    drawScrollbar(g, n, _top, visible, L::BODY_Y, L::H - L::BODY_Y);
  }
private:
  int _f = 0, _top = 0, _shown = -2;
};

static void wifiMenu() {
  auto* m = new MenuView("Wi-Fi");
  m->rebuild = [](MenuView& v) {
    v.toggle("wi-fi", [] { return wifi::enabled(); }, [] {
      if (saverBlocks()) return;
      ui_settings.wifiOn = !wifi::enabled(); wifi::setEnabled(ui_settings.wifiOn, true); markUiDirty(); nav.statusChanged(); });
    v.info("status", []() -> String { return String(wifi::statusText()); });
    v.action("scan + join a network", [] { nav.push(new WifiScanView()); });
    if (wifi::savedCount()) v.header("saved networks");
    for (uint8_t i = 0; i < wifi::savedCount(); i++) {
      const String ss = wifi::savedSsid(i);
      v.value(ss, [i]() -> String { return String(wifi::savedState(i)); },
              [i, ss] { confirm("Forget " + ss + "?", "to fix a password, scan + join it again", [i] { wifi::forget(i); nav.toast("forgotten"); }); });
    }
    v.header("map tiles");
    v.toggle("download tiles while viewing map", [] { return ui_settings.tileFetch; },
             [] { ui_settings.tileFetch = !ui_settings.tileFetch; markUiDirty(); });
    v.value("tile source", []() -> String {
      static const char* S[] = {"openstreetmap", "wadamesh proxy", "custom url"};
      return String(S[ui_settings.tileSource % 3]); },
      [] { ui_settings.tileSource = (ui_settings.tileSource + 1) % 3; markUiDirty(); });
    v.action("set custom tile url", [] {
      prompt("Tile server", "base url; /{z}/{x}/{y}.png is added", ui_settings.tileUrl, 90, [](const String& u) {
        strlcpy(ui_settings.tileUrl, u.c_str(), sizeof(ui_settings.tileUrl));
        ui_settings.tileSource = 2; markUiDirty();
      });
    });
    v.info("tiles this session", []() -> String {
      return String(wifi::tilesFetched()) + " ok, " + String(wifi::tilesFailed()) + " failed (http " + String(wifi::lastHttpCode()) + ")"; });
    v.header("time");
    v.toggle("set clock from internet", [] { return ui_settings.ntpSync; },
             [] { ui_settings.ntpSync = !ui_settings.ntpSync; markUiDirty(); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// ---- gps / clock ----------------------------------------------------------------------------------------
static void gpsMenu() {
  auto* m = new MenuView("GPS");
  m->toggle("gps receiver", [] { return ui_settings.gpsOn && !power::saver(); },
            [] { if (saverBlocks()) return; ui_settings.gpsOn = !ui_settings.gpsOn; gpsPower(ui_settings.gpsOn); markUiDirty(); });
  m->toggle("advert position follows gps", [] { return ui_settings.gpsLivePosition; },
            [] { ui_settings.gpsLivePosition = !ui_settings.gpsLivePosition; markUiDirty(); });
  m->toggle("set clock from gps", [] { return ui_settings.gpsSetsClock; },
            [] { ui_settings.gpsSetsClock = !ui_settings.gpsSetsClock; markUiDirty(); });
  m->info("fix", []() -> String { return gps.hasFix() ? String(gps.fix().satellites) + " sats" : String("searching"); });
  m->info("position", []() -> String { return gps.hasFix() ? String(gps.fix().lat, 5) + ", " + String(gps.fix().lon, 5) : String("-"); });
  nav.push(m);
}

static void clockMenu() {
  auto* m = new MenuView("Clock & time");
  m->info("now", []() -> String { return app::timeValid() ? String(clockText(app::now(), true)) : String("not set"); });
  m->submenu("time zone", [] { zoneMenu("Time zone", nullptr); }, [] { return zoneShort(); });
  m->toggle("24-hour clock", [] { return ui_settings.clock24; },
            [] { ui_settings.clock24 = !ui_settings.clock24; markUiDirty(); nav.statusChanged(); });
  m->toggle("set from gps", [] { return ui_settings.gpsSetsClock; },
            [] { ui_settings.gpsSetsClock = !ui_settings.gpsSetsClock; markUiDirty(); });
  m->action("set time by hand", [] {
    // With a 12-hour clock the time is typed the way it is shown, "3:45 pm": there used
    // to be no way to say pm short of typing 15:45. A 24-hour time is always taken too.
    const bool h12 = !ui_settings.clock24;
    prompt("Set time", h12 ? "local: YYYY-MM-DD H:MM am/pm" : "local: YYYY-MM-DD HH:MM", "", 20, [h12](const String& s) {
      struct tm tm = {};
      char ap[4] = "";
      const int got = sscanf(s.c_str(), "%d-%d-%d %d:%d %3s", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, ap);
      const char half = (char)tolower((unsigned char)ap[0]);
      if (got < 5 || (ap[0] && half != 'a' && half != 'p') || tm.tm_hour > 23 || tm.tm_min > 59 || (ap[0] && (tm.tm_hour < 1 || tm.tm_hour > 12))) {
        nav.toast(h12 ? "use YYYY-MM-DD H:MM am or pm" : "use YYYY-MM-DD HH:MM"); return;
      }
      if (half == 'p' && tm.tm_hour < 12) tm.tm_hour += 12;
      else if (half == 'a' && tm.tm_hour == 12) tm.tm_hour = 0;
      else if (!ap[0] && h12 && tm.tm_hour >= 1 && tm.tm_hour <= 12) { nav.toast("add am or pm after the time"); return; }
      tm.tm_year -= 1900; tm.tm_mon -= 1;
      // mktime in UTC (TZ is unset on this device), then undo the local offset.
      const time_t local = mktime(&tm);
      if (local < 1700000000) { nav.toast("that date looks wrong"); return; }
      app::setTime((uint32_t)(local - regional::offsetMin(local) * 60));
      nav.toast("clock set");
    });
  });
  nav.push(m);
}

// ---- display / sound ---------------------------------------------------------------------------------
static void displayMenu() {
  auto* m = new MenuView("Display");
  m->adjust("brightness", []() -> String { return String(ui_settings.brightness) + " / 16"; },
            [](int d) { ui_settings.brightness = constrain(ui_settings.brightness + d, 1, 16); app::applyDisplay(); markUiDirty(); });
  m->adjust("dim after", []() -> String { return String(ui_settings.dimSecs) + " s"; },
            [](int d) { ui_settings.dimSecs = constrain((int)ui_settings.dimSecs + d * 5, 5, 600); app::applyDisplay(); markUiDirty(); });
  m->adjust("screen off after", []() -> String { return String(ui_settings.sleepSecs) + " s"; },
            [](int d) { ui_settings.sleepSecs = constrain((int)ui_settings.sleepSecs + d * 10, 10, 1800); app::applyDisplay(); markUiDirty(); });
  m->adjust("keyboard light", []() -> String { return String(ui_settings.kbBacklight * 100 / 255) + "%"; },
            [](int d) { ui_settings.kbBacklight = constrain((int)ui_settings.kbBacklight + d * 25, 0, 255); app::applyDisplay(); markUiDirty(); });
  m->toggle("lock face after screen off", [] { return ui_settings.lockOnSleep; },
            [] { ui_settings.lockOnSleep = !ui_settings.lockOnSleep; markUiDirty(); });
  m->toggle("unlock with wheel press only", [] { return ui_settings.wheelUnlock; },
            [] { ui_settings.wheelUnlock = !ui_settings.wheelUnlock; markUiDirty(); });
  m->toggle("wake screen on message", [] { return ui_settings.wakeOnMessage; },
            [] { ui_settings.wakeOnMessage = !ui_settings.wakeOnMessage; markUiDirty(); });
  // Lifting it into view lights the screen on the lock face (motion.h).
  m->toggle("raise to wake", [] { return !power::eco() && motion::raiseToWake(); }, [] {
    if (power::eco()) {
      nav.toast("turn off ECO mode to use raise to wake", 3000);
      return; // Keep the user's saved preference for when ECO ends.
    }
    motion::setRaiseToWake(!motion::raiseToWake());
    if (motion::raiseToWake() && motion::paused()) nav.toast("starts when battery saver ends", 3000);
    else if (motion::raiseToWake() && !motion::running()) nav.toast("motion sensor not responding", 3000);
  });
  // The lock screen's sasquatch and his speech bubble (squatch_talk.h).
  m->toggle("sasquatch talks", [] { return !ui_settings.squatchQuiet; },
            [] { ui_settings.squatchQuiet = !ui_settings.squatchQuiet; markUiDirty(); });
  // Each theme animates the change from one screen to the next, about half a second a
  // time. Off: screens change at once (waking, sleeping and locking still animate).
  m->toggle("animate screen changes", [] { return app::screenChangesAnimate(); }, [] {
    app::setScreenChangesAnimate(!app::screenChangesAnimate());
    nav.toast(app::screenChangesAnimate() ? "screens change with the theme's animation" : "screens change at once", 3000);
  });
  // The theme's colours drifting behind the screens (flow.h).
  m->toggle("flowing background", [] { return flow::enabled(); }, [] {
    flow::setEnabled(!flow::enabled());
    app::applyTheme();                              // grey text is a little lighter over it
  });
  static const char* const FLOW_SPEED[flow::SPEEDS] = {"calm", "normal", "fast", "wild"};
  m->adjust("background speed", []() -> String { return FLOW_SPEED[flow::speed()]; },
            [](int d) { flow::setSpeed(constrain((int)flow::speed() + d, 0, flow::SPEEDS - 1)); });
  // Signal bars: how well the last packet was heard (dim when nothing was heard lately).
  static const char* const SIG_SIZE[] = {"off", "small", "large"};
  m->adjust("signal bars", []() -> String { return SIG_SIZE[app::signalSize()]; },
            [](int d) { app::setSignalSize(constrain((int)app::signalSize() + d, 0, 2)); });
  m->adjust("lock screen signal", []() -> String { return SIG_SIZE[app::lockSignalSize()]; },
            [](int d) { app::setLockSignalSize(constrain((int)app::lockSignalSize() + d, 0, 2)); });
  m->adjust("lock screen signal side", []() -> String { return app::lockSignalLeft() ? "left" : "right"; },
            [](int d) { app::setLockSignalLeft(d < 0); });
  // With nothing heard for this long and the screen on, nearby repeaters are asked to
  // answer (zero hop: the question is never repeated across the mesh).
  m->adjust("signal check if quiet for", []() -> String {
    return app::signalCheckMins() ? String(app::signalCheckMins()) + " min" : String("never");
  }, [](int d) {
    static const uint8_t steps[] = {0, 1, 2, 5, 10, 15, 30, 60};
    int i = 0;
    while (i < 7 && steps[i] < app::signalCheckMins()) i++;
    app::setSignalCheckMins(steps[constrain(i + d, 0, 7)]);
  });
  // What the map shows of the nodes (GitHub #10). The map switches these too: the m key.
  m->header("map");
  m->adjust("nodes on map", []() -> String {
    static const char* const N[] = {"all", "favourites", "none"};
    return N[min<int>(ui_settings.mapNodes, 2)];
  }, [](int d) { ui_settings.mapNodes = (uint8_t)constrain((int)ui_settings.mapNodes + d, 0, 2); markUiDirty(); });
  m->toggle("node names on map", [] { return ui_settings.mapLabels; },
            [] { ui_settings.mapLabels = !ui_settings.mapLabels; markUiDirty(); });
  // Held up to be read, the screen doesn't time out (motion.h).
  m->toggle("stay on while held", [] { return motion::stayOnHeld(); }, [] {
    motion::setStayOnHeld(!motion::stayOnHeld());
    if (motion::stayOnHeld() && motion::paused()) nav.toast("starts when battery saver ends", 3000);
    else if (motion::stayOnHeld() && !motion::running()) nav.toast("motion sensor not responding", 3000);
  });
  nav.push(m);
}

static void previewSound(const Jingle* j) {
  if (!ui_settings.sound) { nav.toast("sounds are off (Sound settings)"); return; }
  jingle.play(j);
}

static void themeMenu() {
  auto* m = new MenuView("Theme");
  m->rebuild = [](MenuView& v) {
    // The four built in, then the owner's own (made at squatchmesh.com/theme-maker).
    for (uint8_t n = 0; n < themes::count(); n++) {
      const uint8_t i = themes::idAt(n);
      v.value(themes::spec(i).name, [i]() -> String { return ui_settings.themeId == i ? String("active") : String(""); }, [i] {
        if (!themes::valid(i)) { nav.toast("that theme has been taken off"); return; }   // removed over USB with this menu open
        const ThemeSpec& sp = themes::spec(i);
        ui_settings.themeId = i;
        app::applyTheme();
        markUiDirty();
        if (ui_settings.sound) jingle.play(sp.msg);
        if (ui_settings.vibrate) haptic.pattern(sp.vibeMsg.seq, sp.vibeMsg.n);
        nav.toast(sp.blurb, 3000);
      });
    }
    v.header("preview this theme");
    v.action("boot sound", [] { previewSound(app::themeSpec().boot); });
    v.action("message", [] { previewSound(app::themeSpec().msg);
      haptic.pattern(app::themeSpec().vibeMsg.seq, app::themeSpec().vibeMsg.n); });
    v.action("direct message", [] { previewSound(app::themeSpec().dm);
      haptic.pattern(app::themeSpec().vibeDm.seq, app::themeSpec().vibeDm.n); });
    v.action("@mention", [] { previewSound(app::themeSpec().mention);
      haptic.pattern(app::themeSpec().vibeMention.seq, app::themeSpec().vibeMention.n); });
    v.action("see the lock screen", [] { app::lock(); });
    // The owner's own can be taken off here too, not only from the theme maker.
    if (themes::count() > THEME_COUNT) {
      v.header("your own themes");
      for (uint8_t n = THEME_COUNT; n < themes::count(); n++) {
        const uint8_t i = themes::idAt(n);
        const String name = themes::spec(i).name;
        v.action(String("remove ") + name, [i, name] {
          confirm(String("Remove ") + name + "?", "it can be sent again from squatchmesh.com/theme-maker", [i] {
            const CustomTheme* c = themes::custom(i);
            if (!c) return;
            const uint8_t look = c->look < THEME_COUNT ? c->look : 0;   // the one showing goes back to the look it wore
            themes::remove(i);
            if (ui_settings.themeId == i) { ui_settings.themeId = look; app::applyTheme(); markUiDirty(); }
            nav.toast("removed", 2500);
          });
        });
      }
    }
  };
  m->rebuild(*m);
  nav.push(m);
}

static void soundMenu() {
  auto* m = new MenuView("Sound & vibration");
  m->header("vibration");
  m->toggle("vibrate on messages", [] { return ui_settings.vibrate; },
            [] { ui_settings.vibrate = !ui_settings.vibrate; markUiDirty(); });
  m->adjust("strength", []() -> String { return String(Haptic::modeName(ui_settings.vibeMode)); }, [](int d) {
    ui_settings.vibeMode = constrain(ui_settings.vibeMode + d, 0, Haptic::CONFIG_COUNT - 1);
    app::applyHaptics(); haptic.buzz(); markUiDirty();
  });
  m->toggle("key clicks", [] { return ui_settings.keyHaptics; },
            [] { ui_settings.keyHaptics = !ui_settings.keyHaptics; markUiDirty(); });
  m->toggle("scroll tick", [] { return ui_settings.scrollTick; },
            [] { ui_settings.scrollTick = !ui_settings.scrollTick; markUiDirty(); });
  m->header("sound");
  m->toggle("sounds", [] { return ui_settings.sound; }, [] { ui_settings.sound = !ui_settings.sound; app::applySound(); markUiDirty(); });
  m->adjust("volume", []() -> String { return String(ui_settings.volume) + "%"; },
            [](int d) { ui_settings.volume = constrain(ui_settings.volume + d * 5, 0, 100); app::applySound(); markUiDirty(); });
  m->toggle("boot jingle", [] { return ui_settings.bootJingle; },
            [] { ui_settings.bootJingle = !ui_settings.bootJingle; markUiDirty(); });
  m->action("test", [] { app::testNotify(); });
  nav.push(m);
}

static void notifyMenu() {
  auto* m = new MenuView("Notifications");
  auto tg = [](MenuView& v, const char* label, bool* f) {
    v.toggle(label, [f] { return *f; }, [f] { *f = !*f; markUiDirty(); nav.statusChanged(); });
  };
  tg(*m, "do not disturb", &ui_settings.dnd);
  tg(*m, "direct messages", &ui_settings.notifyDM);
  tg(*m, "channel messages", &ui_settings.notifyChannel);
  tg(*m, "  only when @mentioned", &ui_settings.channelMentionsOnly);
  tg(*m, "room messages", &ui_settings.notifyRoom);
  m->info("per chat", []() -> String { return String("a channel or contact's menu overrides these"); });
  tg(*m, "new contacts", &ui_settings.notifyNewContact);
  tg(*m, "light keyboard on message", &ui_settings.kbFlash);
  // Lying flat and still, screen down: messages arrive without light, sound or buzz.
  // A pocket holds it on its edge, so it doesn't go quiet there.
  m->toggle("quiet when face down", [] { return motion::quietFaceDown(); }, [] {
    motion::setQuietFaceDown(!motion::quietFaceDown());
    if (motion::quietFaceDown())
      nav.toast(motion::paused() ? "starts when battery saver ends"
                : motion::running() ? "lie it screen-down: messages stay quiet" : "motion sensor not responding", 3000);
  });
  m->header("quiet hours");
  tg(*m, "quiet hours", &ui_settings.dndSchedule);
  m->adjust("from", []() -> String { return String(ui_settings.dndStart) + ":00"; },
            [](int d) { ui_settings.dndStart = (ui_settings.dndStart + d + 24) % 24; markUiDirty(); });
  m->adjust("until", []() -> String { return String(ui_settings.dndEnd) + ":00"; },
            [](int d) { ui_settings.dndEnd = (ui_settings.dndEnd + d + 24) % 24; markUiDirty(); });
  nav.push(m);
}

static void quickRepliesMenu() {
  auto* m = new MenuView("Quick replies");
  m->rebuild = [](MenuView& v) {
    for (uint8_t i = 0; i < UiSettings::QUICK_MAX; i++) {
      v.value(String(i + 1), [i]() -> String { return String(ui_settings.quick[i][0] ? ui_settings.quick[i] : "(empty)"); }, [i] {
        prompt("Quick reply " + String(i + 1), "empty to remove", ui_settings.quick[i], 30, [i](const String& s) {
          strlcpy(ui_settings.quick[i], s.c_str(), sizeof(ui_settings.quick[i]));
          markUiDirty();
        });
      });
    }
  };
  m->rebuild(*m);
  nav.push(m);
}

static void messagesMenu() {
  auto* m = new MenuView("Messages");
  auto tg = [](MenuView& v, const char* label, bool* f) {
    v.toggle(label, [f] { return *f; }, [f] { *f = !*f; markUiDirty(); });
  };
  tg(*m, "retry direct messages", &ui_settings.autoRetry);
  tg(*m, "flood from the third try", &ui_settings.autoResetPath);
  tg(*m, "show hops", &ui_settings.showHops);
  m->toggle("  with repeater id size (2B)", [] { return !ui_settings.hideHashBytes; },
            [] { ui_settings.hideHashBytes = !ui_settings.hideHashBytes; markUiDirty(); });
  tg(*m, "show signal (snr)", &ui_settings.showSnr);
  tg(*m, "compact (irc style)", &ui_settings.compactChat);
  m->adjust("chat text size", []() -> String {      // GitHub #14
               static const char* const N[] = {"normal", "large", "extra large"};
               return N[ui_settings.chatText <= 2 ? ui_settings.chatText : 0];
             },
             [](int d) { const int now = ui_settings.chatText <= 2 ? ui_settings.chatText : 0;
                          ui_settings.chatText = (uint8_t)constrain(now + d, 0, 2); markUiDirty(); });
  m->adjust("chats open at", []() -> String { return ui_settings.chatOpens == 1 ? "newest" : "first unread"; },
             [](int d) { ui_settings.chatOpens = d > 0 ? 1 : 0; markUiDirty(); });
  tg(*m, "ignore 1-character posts", &ui_settings.ignoreOneChar);
  tg(*m, "distances in miles", &ui_settings.miles);
  m->submenu("quick replies", [] { quickRepliesMenu(); });
  m->info("stored", []() -> String { return String(history.size()) + " / " + String(History::CAP); });
  m->action("clear all chat history", [] {
    confirm("Clear ALL chats?", "every stored message on this device is removed", [] { history.clearAll(); nav.toast("cleared"); });
  });
  nav.push(m);
}

static void telemetryMenu() {
  auto* m = new MenuView("Telemetry");
  static const char* MODE[] = {"nobody", "favourites", "everyone"};
  auto row = [](MenuView& v, const char* label, uint8_t* f) {
    v.value(label, [f]() -> String { return String(MODE[*f % 3]); }, [f] { *f = (*f + 1) % 3; markPrefsDirty(); });
  };
  m->info("answer requests from...", []() -> String { return String(""); });
  row(*m, "battery + basics", &P().telemetry_mode_base);
  row(*m, "location", &P().telemetry_mode_loc);
  row(*m, "environment", &P().telemetry_mode_env);
  nav.push(m);
}

static void backupsMenu() {
  auto* m = new MenuView("Backups");
  m->info("sd card", []() -> String {
    const SdState st = sdState();
    return st == SD_MOUNTED ? String((unsigned long)(sdFreeBytes() / 1048576ULL)) + " MB free"
         : st == SD_UNREADABLE ? String("can't be read") : String("not found");
  });
  // A card this device can't read (exFAT, or a Mac's partition scheme) can be made one it
  // can. Offered only then: a card that works is never formatted.
  if (sdState() == SD_UNREADABLE) {
    m->action("format this card", [] {
      confirm("Format the SD card?", "everything on the card is erased. it becomes FAT32, which this device reads. large cards take a minute",
              [] {
                nav.busy("formatting the card...");
                const char* r = sdFormat();
                if (!strcmp(r, "formatted")) { nav.busy("formatted. backing up to it..."); nav.toast(sdBackupNow(), 4000); }
                else nav.toast(r, 4000);
              });
    });
  } else if (sdState() == SD_MOUNTED) {
    // A card that works, on purpose: maps and all go, so the confirm says so.
    m->action("format sd card", [] {
      confirm("Erase the whole SD card?", "everything on it goes: backups, maps, screenshots. it is made FAT32 again. large cards take a minute",
              [] {
                nav.busy("formatting the card...");
                nav.toast(sdFormatAny(), 4000);
              });
    });
  }
  // A secondhand device: the last owner's backups on the card come back after every
  // reflash. These two clear them (maps stay).
  if (sdState() == SD_MOUNTED) {
    m->action("erase sd backups", [] {
      confirm("Erase the backups on the SD card?", "contacts, channels, messages and keys kept on the card are removed. maps stay. what's on this device stays",
              [] { nav.busy("erasing..."); nav.toast(sdEraseBackups(), 4000); });
    });
  }
  m->action("reset everything", [] {
    confirm("Reset everything?", "like new: contacts, channels, messages, keys, name and settings go, and the backups on the sd card too. maps stay. restarts",
            [] {
              nav.busy("erasing sd backups...");
              // Left behind, they still don't come back (wipeNow's "card" mark), but say so.
              if (!strcmp(sdEraseBackups(), SD_ERASE_FAILED)) { nav.busy("the card wouldn't erase: format it"); delay(3000); }
              if (!wipeRequest(true)) { nav.toast("couldn't start the reset", 4000); return; }
              nav.toast("resetting, restarting");
              delay(800);
              app::rebootDiscard();
            });
  });
  m->info("last sd backup", []() -> String { return ui_settings.lastSdBackup ? String(timeAgo(ui_settings.lastSdBackup)) + " ago" : String("never"); });
  m->action("back up to sd now", [] { nav.busy("backing up..."); nav.toast(sdBackupNow(), 3500); });
  m->action("export meshcore json (includes key!)", [] {
    confirm("Export includes your private key", "anyone with the file can be you on the mesh. keep it safe.",
            [] { nav.busy("exporting..."); nav.toast(exportJson(), 4000); });
  });
  m->action("import contacts + channels from sd", [] { nav.busy("importing, one moment..."); nav.toast(importJsonNow(), 4000); });
  m->action("recover missing contacts from backups", [] { nav.busy("checking backups..."); nav.toast(recoverMissingContacts(), 4000); });
  // Every copy of the messages on the pager and the card is looked through at the
  // restart, and any missing here are put back (history_rescue.cpp). It also happens by
  // itself at a start where a copy has changed; this is for when it is wanted now.
  m->action("restore messages", [] {
    confirm("Restore messages?", "looks through every copy on the device and the sd card and puts back any missing, then restarts", [] {
      History::requestRescue();
      nav.busy("restarting to restore");
      delay(800);
      app::reboot();
    });
  });
  m->action("restore contacts from sd mirror", [] {
    confirm("Restore from SD?", "replaces contacts + channels with /inw on the card, then reboots", [] {
      if (!sdMirrorGood()) { nav.toast("no good backup on the sd card"); return; }   // looked at before anything here goes
      inwStoreFlush(10000);   // a queued save landing after the removes would undo them
      markForgotten(false);
      SPIFFS.remove("/contacts3.bak"); SPIFFS.remove("/contacts3");
      if (SD.exists("/inw/channels2")) {
        SPIFFS.remove("/channels2.bak"); SPIFFS.remove("/channels2");
        Preferences p;                                 // or its copy of today's channels goes first
        if (p.begin("inw-keep", false)) { p.remove("ch"); p.end(); }
      }
      nav.busy("restoring, rebooting");
      delay(800);
      app::rebootDiscard();   // importBeforeNode() pulls the mirror back in on boot
    });
  });
  // To /inw on the card, with the screen off. Once a day unless changed here.
  m->adjust("auto backup every", []() -> String {
    const uint8_t h = sdBackupHours();
    return h >= 24 ? String("day") : h == 1 ? String("hour") : String(h) + " hours";
  }, [](int d) {
    static const uint8_t steps[] = {1, 3, 6, 12, 24};
    int i = 0;
    while (i < 4 && steps[i] < sdBackupHours()) i++;
    setSdBackupHours(steps[constrain(i + d, 0, 4)]);
  });
  nav.push(m);
}

// ---- battery -------------------------------------------------------------------------------------
extern Battery battery;

static void batteryMenu() {
  auto* m = new MenuView("Battery");
  m->info("charge", []() -> String {
    String s = String(app::batteryPct()) + "%  " + String(app::batteryMv()) + " mV";
    if (power::holding()) s += "  held";
    else if (app::charging()) s += "  charging";
    else if (battery.pluggedIn()) s += "  plugged in";
    return s; });
  // "82% health" first: "1244 of 1500 mAh (82%)" reads like a charge level.
  m->info("battery health", []() -> String {
    // Our own measurement, not the gauge's full-charge figure (wrong on these packs: battery.h)
    const uint16_t f = battery.measuredMah();
    if (!f) return String(battery.measuringNow() ? "measuring this charge - let it reach full"
                                                 : "not measured yet - charge from under 60% to full once");
    return String(min(100, f * 100 / Battery::DESIGN_MAH)) + "% health  (holds " + String(f) + " of " +
           String(Battery::DESIGN_MAH) + " mAh when new)"; });
  m->action("reset battery learning", [] {
    confirm("Reset the gauge's learning?", "use this if health looks wrong on a new battery. it re-learns over the next full charge and discharge.",
            [] { nav.toast(battery.relearn() ? "reset - charge to full, then run it low" : "the gauge refused", 4000); });
  });
  m->header("optimised charging");
  m->toggle("hold at 80% until needed", [] { return ui_settings.smartCharge; }, [] {
    ui_settings.smartCharge = !ui_settings.smartCharge;
    if (!ui_settings.smartCharge) power::chargeFullNow();
    markUiDirty(); });
  m->info("status", []() -> String { return String(power::chargeStatus()); });
  m->action("charge to 100% now", [] { power::chargeFullNow(); nav.toast("charging to full this time"); });
  m->header("battery saver");
  m->toggle("battery saver", [] { return power::saver(); }, [] { power::setSaver(!power::saver()); });
  m->toggle("turn on automatically", [] { return ui_settings.autoSaver; },
            [] { ui_settings.autoSaver = !ui_settings.autoSaver; markUiDirty(); });
  m->adjust("turn on at", []() -> String { return String(ui_settings.saverPct) + "%"; },
            [](int d) { ui_settings.saverPct = constrain(ui_settings.saverPct + d * 5, 5, 50); markUiDirty(); });
  m->info("what it does", []() -> String { return String("gps, bluetooth, wi-fi off, dim screen"); });
  // Experimental (from PR #13): off unless turned on here; off, the pager runs exactly as before.
  m->header("ECO mode (experimental)");
  m->toggle("ECO mode", [] { return power::eco(); }, [] {
    if (power::eco()) {
      if (!power::setEco(false)) nav.toast("could not save ECO setting", 3000);
      return;
    }
    confirm("Turn on ECO mode?",
            "experimental. with the screen off the pager runs slower and sleeps between messages to save battery. "
            "it only sleeps with wi-fi, bluetooth and gps off, and raise to wake is off while ECO is on.",
            [] { if (!power::setEco(true)) nav.toast("could not save ECO setting", 3000); });
  });
  m->info("what it does", []() -> String { return String("screen off: slower chip, sleeps between messages"); });
  m->info("sleeps when", []() -> String { return String("wi-fi, bluetooth and gps are off"); });
  nav.push(m);
}

static void systemMenu() {
  auto* m = new MenuView("System");
  m->action("run first-start setup", [] { startSetup(); });
  m->header("updates");
  m->info("version", []() -> String { return String(FW_VERSION); });
  if (ota::supported()) {
    m->action("check for updates", [] {
      nav.busy("checking for updates...");
      const ota::Info info = ota::check();
      if (!info.ok) { nav.toast(info.error, 4000); return; }
      if (!info.newer) { nav.toast((String("up to date (") + FW_VERSION + ")").c_str(), 3000); return; }
      // On a multi-boot setup the update goes over the other firmware: say so, and what to do instead.
      if (ota::replacesOther())
        confirm(String("Replace the other firmware?"),
                String("this device has another firmware in the slot the update is written to (a multi-boot launcher). ") +
                "updating here replaces it. to keep it, install " + info.version + " from your launcher instead.",
                [info] { nav.toast(ota::install(info), 5000); });
      else
      confirm(String("Update to ") + info.version + "?",
              String(info.notes[0] ? info.notes : "a new version is ready") + ". takes about a minute.",
              [info] { nav.toast(ota::install(info), 5000); });
    });
  } else {
    m->info("wi-fi updates", []() -> String { return String("need one usb reinstall first"); });
    m->action("how to enable wi-fi updates", [] {
      sdBackupNow();      // also refreshes the NVS safety copy
      nav.push(new TextPageView("Enable Wi-Fi updates", [](std::vector<String>& out) {
        out.push_back("This pager has the older one-slot layout.");
        out.push_back("One reinstall over USB adds the second slot.");
        out.push_back("");
        out.push_back("# what is kept");
        out.push_back("keys, channels, radio + ui settings: always");
        out.push_back(sdMounted() ? "contacts + messages: yes, backed up to sd just now"
                                  : "contacts + messages: only with an sd card");
        out.push_back("");
        out.push_back("# steps");
        out.push_back("1. plug into a computer, open the website");
        out.push_back("2. choose First install (not Update)");
        out.push_back("3. first boot sets up storage, a few minutes");
      }, 120000));
    });
  }
  // Updates go in by themselves once it's idle (ota.h): official releases only here.
  m->toggle("install updates by itself", [] { return ota::autoInstall(); }, [] {
    ota::setAutoInstall(!ota::autoInstall());
    nav.toast(ota::autoInstall() ? "official releases install when it's idle, on wi-fi" : "it will ask before updating", 3000);
  });
  // Crashes and errors go to the developer (bugreport.h): no messages, names or places.
  m->toggle("send problem reports", [] { return report::enabled(); }, [] {
    report::setEnabled(!report::enabled());
    nav.toast(report::enabled() ? "crashes and errors go to the developer - no messages, names or places"
                                : "problem reports off", 3500);
  });
  m->toggle("check on start (wi-fi)", [] { return ui_settings.autoUpdateCheck; },
            [] { ui_settings.autoUpdateCheck = !ui_settings.autoUpdateCheck; markUiDirty(); });
  m->toggle("beta updates (every build)", [] { return ui_settings.betaUpdates; }, [] {
    ui_settings.betaUpdates = !ui_settings.betaUpdates; markUiDirty();
    nav.toast(ui_settings.betaUpdates ? "beta: you get builds before release" : "stable releases only", 3000);
  });
  m->header("device");
  m->action("usb flash mode (for the web installer)", [] {
    confirm("Enter USB flash mode?", "the screen goes dark until you install from the website or power-cycle.",
            [] { app::rebootToFlashMode(); });
  });
  m->action("device info", [] { deviceInfoPage(); });
  m->action("log", [] { logsPage(); });
  m->action("reboot", [] { confirm("Reboot?", "", [] { app::reboot(); }); });
  m->action("power off", [] { app::powerOffPrompt(); });
  m->action("reset screen/sound settings", [] {
    confirm("Reset UI settings?", "mesh identity, contacts and channels are kept", [] {
      // Screen and sound only: where it is, the first-start answers, the quick replies and
      // what it has learned about charging stay.
      const UiSettings was = ui_settings;
      ui_settings = UiSettings();
      ui_settings.importDone = was.importDone;
      ui_settings.lastSdBackup = was.lastSdBackup;
      ui_settings.setupDone = was.setupDone;
      ui_settings.tzZone = was.tzZone; ui_settings.tzMinutes = was.tzMinutes;
      ui_settings.miles = was.miles;
      ui_settings.wifiOn = was.wifiOn; ui_settings.ble = was.ble; ui_settings.gpsOn = was.gpsOn;   // as the radios are now
      memcpy(ui_settings.quick, was.quick, sizeof(was.quick));
      memcpy(ui_settings.unplugMin, was.unplugMin, sizeof(was.unplugMin));
      ui_settings.unplugPos = was.unplugPos;
      ui_settings.save();
      app::applyTheme();
      app::applyDisplay(); app::applySound(); app::applyHaptics();
      nav.toast("defaults restored");
    });
  });
  m->action("forget all contacts (keeps key)", [] {
    const bool card = sdMount();
    confirm("Forget ALL contacts?", card ? "backed up to sd first. your identity is kept."
                                         : "no sd card, so no backup: this can't be undone. your identity is kept.", [card] {
      nav.busy(card ? "backing up..." : "one moment...");
      if (!backedUp(card)) return;   // also waits for any queued save to land
      markForgotten(true);    // or the next start copies the backup straight back
      SPIFFS.remove("/contacts3"); SPIFFS.remove("/contacts3.bak");
      nav.busy("rebooting");
      delay(800);
      app::rebootDiscard();   // saving on the way out would write them all back
    });
  });
  nav.push(m);
}

// What the keys do, and where the signs are that the keys don't show at a glance.
static void keysHelp(std::vector<String>& out) {
  for (const char* l : {
         "turn, press  move, select      backspace  back",
         "home: m c p t s  open an app      l  lock",
         "orange (hold)  numbers and the small signs      caps  shift lock",
         "orange q to p  1 2 3 4 5 6 7 8 9 0",
         "orange a to l  * / + - = : ' \" @",
         "orange z to m  _ $ ; ? ! , .",
         "on no key:  # % & < > ( ) and the like",
         "in a typing box  wheel down",
         "in a chat  press the wheel, then e",
         "",
         "# in a chat",
         "press the wheel  emoji, q for quick replies, e for signs",
         "turn  go back through it      press  reply, copy, details",
         "hold space and turn  the cursor goes there",
         "hold the wheel  paste",
         "",
         "# lists and the map",
         "hold the wheel on a chat  mute, keep at the top, mark as read",
         "map: turn  zoom      w a s d  move      n  next node      c  me",
       }) out.push_back(l);
}
void app::openKeys() { nav.push(new TextPageView("Keys", keysHelp, 60000)); }

static void aboutPage() {
  nav.push(new TextPageView("About", [](std::vector<String>& out) {
    out.push_back("Squatch Mesh firmware " FW_VERSION);
    out.push_back("# for the LilyGo T-Lora Pager, made in the Inland Northwest");
    out.push_back("mesh engine   MeshCore " FIRMWARE_VERSION " (companion)");
    out.push_back("graphics      LovyanGFX");
    out.push_back("ideas from    Wadamesh (layouts, map, tools)");
    out.push_back("");
    out.push_back("# keys");
    keysHelp(out);
  }, 60000));
}

// ---- the grid ------------------------------------------------------------------------------------------
struct Tile { const char* label; const char* icon; void (*open)(); String (*sub)(); };

static String subProfile() { return g_node ? String(P().node_name) : String(""); }
static String subRadio()   { return g_node ? String(P().freq, 3) + (P().isRepeatEn() ? "  rpt" : "") : String(""); }
static String subChans()   { int n = 0; if (g_node) for (int i = 0; i < MAX_GROUP_CHANNELS; i++) { ChannelDetails c; if (g_node->getChannel(i, c) && c.name[0]) n++; } return String(n); }
static String subBle()     { return bleConnected() ? "linked" : bleEnabled() ? "on" : "off"; }
static String subWifi()    { return String(wifi::shortStatus()); }
static String subGps()     { return !ui_settings.gpsOn ? "off" : gps.hasFix() ? "fix" : "searching"; }
static String subNotify()  { return ui_settings.dnd ? "dnd" : "on"; }
static String subNone()    { return ""; }
static String subTheme()   { return app::themeSpec().name; }
static String subBattery() { return power::saver() ? String(app::batteryPct()) + "% saver" : power::holding() ? String("held 80%") : String(app::batteryPct()) + "%"; }

static const Tile TILES[] = {
  {"Profile", "@", profileMenu, subProfile},
  {"Radio & Mesh", "~", radioMenu, subRadio},
  {"Channels", "#", channelsMenu, subChans},
  {"Contacts", "+", autoAddMenu, subNone},
  {"Bluetooth", "B", bluetoothMenu, subBle},
  {"Wi-Fi", "w", wifiMenu, subWifi},
  {"GPS", "o", gpsMenu, subGps},
  {"Clock", "t", clockMenu, zoneShort},
  {"Display", "*", displayMenu, subNone},
  {"Theme", "^", themeMenu, subTheme},
  {"Sound", "v", soundMenu, subNone},
  {"Notifications", "!", notifyMenu, subNotify},
  {"Messages", "=", messagesMenu, subNone},
  {"Telemetry", "%", telemetryMenu, subNone},
  {"Backups", "S", backupsMenu, subNone},
  {"Battery", "b", batteryMenu, subBattery},
  {"System", "&", systemMenu, subNone},
  {"About", "i", aboutPage, subNone},
};
static constexpr int TILE_N = sizeof(TILES) / sizeof(TILES[0]);

class SettingsGrid : public View {
public:
  void rotate(int d) override { _f = ((_f + d) % TILE_N + TILE_N) % TILE_N; if (!onPage()) dirty = true; }
  // The highlight on another tile of the page: the rows of those two, and "3/18".
  int slideRows(int (&y)[4]) override {
    if (_f == _drawn) return 0;
    const int a = min(_f, _drawn) / COLS, b = max(_f, _drawn) / COLS;
    _drawn = _f;
    y[0] = rowY(a); y[1] = min(rowY(b) + TH, (int)L::H);
    y[2] = L::HEAD_Y; y[3] = L::BODY_Y;
    return 2;
  }
  void drawRows(Canvas& g, int y0, int y1) override { _lo = y0; _hi = y1; draw(g); _lo = 0; _hi = L::H; }
  void press() override {
    // Without a running node only the device-side sections make sense.
    static const bool NEEDS_NODE[TILE_N] = {1,1,1,1,1,0,0,0,0,0,0,0,0,1,1,0,0,0};
    if (g_node || !NEEDS_NODE[_f]) TILES[_f].open(); else nav.toast("radio not running");
  }
  void key(char c) override {
    if (c == '\n') { press(); return; }
    const char lc = tolower(c);
    for (int k = 1; k <= TILE_N; k++) {
      const int i = (_f + k) % TILE_N;
      if (tolower(TILES[i].label[0]) == lc) { rotate(i - _f); return; }
    }
  }
  void tick() override { if (millis() - _last > 2000) { _last = millis(); dirty = true; } }
  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    char pos[12];
    snprintf(pos, sizeof(pos), "%d/%d", _f + 1, TILE_N);
    g.setFont(&fonts::Font2);
    if (_lo < L::BODY_Y) drawHeader(g, "Settings", pos);
    const int cols = COLS, tw = 230, th = TH, gap = GAP, rows = ROWS;
    const int row = _f / cols;
    if (row < _top) _top = row;
    if (row >= _top + rows) _top = row - rows + 1;
    if (_lo <= 0) _drawn = _f;
    for (int r = _top; r < _top + rows; r++) {
      if (rowY(r) >= _hi || rowY(r) + th <= _lo) continue;
      for (int c = 0; c < cols; c++) {
        const int i = r * cols + c;
        if (i >= TILE_N) break;
        const int x = 8 + c * (tw + gap), y = rowY(r);
        const bool on = i == _f;
        g.fillRoundRect(x, y, tw, th, 8, on ? t.focus : t.panel);
        g.drawRoundRect(x, y, tw, th, 8, on ? t.green : t.line);
        g.fillCircle(x + 26, y + th / 2, 15, on ? t.green : t.greenDim);
        g.setTextColor(inkOn(t.bg), on ? t.green : t.greenDim);
        g.drawString(TILES[i].icon, x + 26 - g.textWidth(TILES[i].icon) / 2, y + th / 2 - 8);
        g.setTextColor(on ? t.green : t.white, on ? t.focus : t.panel);
        g.drawString(TILES[i].label, x + 50, y + 9);
        String s = TILES[i].sub();
        if (s.length()) {
          g.setTextColor(t.dim, on ? t.focus : t.panel);
          drawUtf8(g, s.c_str(), x + 50, y + 28, tw - 58);
        }
      }
    }
    drawScrollbar(g, (TILE_N + 1) / 2, _top, rows, L::BODY_Y, L::H - L::BODY_Y);
  }
private:
  static constexpr int COLS = 2, TH = 52, GAP = 6, ROWS = 3;
  int rowY(int r) const { return L::BODY_Y + 4 + (r - _top) * (TH + GAP); }
  bool onPage() const { return _f / COLS >= _top && _f / COLS < _top + ROWS; }
  int _f = 0, _top = 0;
  int _drawn = 0, _lo = 0, _hi = L::H;           // the tile lit in the last picture, and the rows being drawn
  uint32_t _last = 0;
};

void app::openSettings() { nav.push(new SettingsGrid()); }
