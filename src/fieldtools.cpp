#include "fieldtools.h"
#include <math.h>
#include <vector>
#include <Preferences.h>
#include <SD.h>
#include "app.h"
#include "node.h"
#include "history.h"
#include "dataio.h"
#include "gps.h"
#include "haptic.h"
#include "audio_jingle.h"
#include "backlight.h"
#include "logstore.h"
#include "regional.h"
#include "settings.h"
#include "motion.h"

extern LogStore logs;

namespace field {

// ---- shared ------------------------------------------------------------------------------
static bool fix(double& lat, double& lon) {
  if (!gps.hasFix()) return false;
  lat = gps.fix().lat; lon = gps.fix().lon;
  return true;
}

// Metres between two points (haversine; plenty for walking distances).
static double metres(double la1, double lo1, double la2, double lo2) {
  const double r = 6371000.0, d2r = M_PI / 180.0;
  const double dla = (la2 - la1) * d2r, dlo = (lo2 - lo1) * d2r;
  const double a = sin(dla / 2) * sin(dla / 2) + cos(la1 * d2r) * cos(la2 * d2r) * sin(dlo / 2) * sin(dlo / 2);
  return 2 * r * asin(sqrt(a));
}

static double bearing(double la1, double lo1, double la2, double lo2) {
  const double d2r = M_PI / 180.0;
  const double y = sin((lo2 - lo1) * d2r) * cos(la2 * d2r);
  const double x = cos(la1 * d2r) * sin(la2 * d2r) - sin(la1 * d2r) * cos(la2 * d2r) * cos((lo2 - lo1) * d2r);
  return fmod(atan2(y, x) / d2r + 360.0, 360.0);
}

static const char* compass(double deg) {
  static const char* P[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  return P[(int)((deg + 22.5) / 45.0) % 8];
}

static String distText(double m) {
  if (m < 1000) return String((int)lround(m)) + " m";
  return String(m / 1000.0, m < 10000 ? 2 : 1) + " km";
}

// A file under /inw/<dir> named for when it started, or null with no card.
static bool openLog(const char* dir, const char* stem, const char* header, char* path, size_t cap) {
  if (!sdMount()) return false;
  char d[24];
  snprintf(d, sizeof(d), "/inw/%s", dir);
  if (!SD.exists("/inw")) SD.mkdir("/inw");
  if (!SD.exists(d)) SD.mkdir(d);
  if (app::timeValid()) {
    const time_t t = (time_t)app::now() + regional::offsetMin(app::now()) * 60;
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(path, cap, "%s/%s-%04d%02d%02d-%02d%02d.csv", d, stem, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
  } else {
    snprintf(path, cap, "%s/%s-%lu.csv", d, stem, (unsigned long)(millis() / 1000));
  }
  File f = SD.open(path, FILE_WRITE);
  if (!f) return false;
  f.println(header);
  f.close();
  return true;
}

// Lines wait here until nobody is using the screen, half a minute at most: opening a file on
// the card for each one was a hitch at every point of a trail, on the map being looked at.
static String s_held;
static char s_heldFor[64] = "";
static uint32_t s_heldAt = 0;
void saveLog() {
  if (!s_held.length()) return;
  if (sdMounted()) {
    File f = SD.open(s_heldFor, FILE_APPEND);
    if (f) { f.print(s_held); f.close(); }
    else sdWriteFailed("field log");
  }
  s_held = String();
}
static void appendLine(const char* path, const String& line) {
  if (!path[0] || !sdMounted()) return;
  if (strcmp(path, s_heldFor) || s_held.length() > 2000) saveLog();
  if (!s_held.length()) { strlcpy(s_heldFor, path, sizeof(s_heldFor)); s_heldAt = millis(); }
  s_held += line;
  s_held += "\r\n";
}
static void saveLogTick() {
  if (s_held.length() && (dimmer.asleep() || dimmer.idleFor() > 2000 || millis() - s_heldAt > 30000)) saveLog();
}

static String utcStamp() {
  if (!app::timeValid()) return String("");
  const time_t t = (time_t)app::now();
  struct tm tm;
  gmtime_r(&t, &tm);
  char b[24];
  snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
  return String(b);
}

// ---- range test ------------------------------------------------------------------------------
static bool s_range = false;
static uint16_t s_rangeEvery = 30;          // seconds between discovers
static uint32_t s_rangeNext = 0, s_rangeAsked = 0;
static uint32_t s_rounds = 0, s_hitsTotal = 0, s_answered = 0;
static uint8_t s_lastHits = 0;
static int8_t s_bestSnr4 = -128;
static char s_rangeBest[36] = "";
static char s_rangePath[64] = "";
static const uint32_t LISTEN_MS = 10000;    // repeaters answer within a few seconds

bool rangeOn() { return s_range; }

static void rangeStart() {
  if (!g_node) { nav.toast("radio not running"); return; }
  if (!openLog("range", "range", "time_utc,lat,lon,sats,repeater,key,they_hear_us_db,we_hear_them_db,rssi_dbm", s_rangePath, sizeof(s_rangePath))) {
    nav.toast("needs an sd card for the log", 3000);
    return;
  }
  s_range = true;
  s_rounds = s_hitsTotal = s_answered = 0;
  s_lastHits = 0; s_bestSnr4 = -128; s_rangeBest[0] = 0;
  s_rangeNext = millis() + 1500;              // give the GPS a moment
  s_rangeAsked = 0;
  logs.add(LOG_INFO, "range test started: %s", s_rangePath);
}

static void rangeStop() {
  if (!s_range) return;
  s_range = false;
  saveLog();
  logs.add(LOG_INFO, "range test stopped: %lu rounds, %lu answers", (unsigned long)s_rounds, (unsigned long)s_hitsTotal);
}

static void rangeTick() {
  if (!s_range || !g_node) return;
  const uint32_t now = millis();
  // Results in: log every repeater that answered this round.
  if (s_rangeAsked && now - s_rangeAsked >= LISTEN_MS) {
    s_rangeAsked = 0;
    s_rounds++;
    double la = 0, lo = 0;
    const bool haveFix = fix(la, lo);
    const String where = String(utcStamp()) + "," + (haveFix ? String(la, 6) : String("")) + "," +
                         (haveFix ? String(lo, 6) : String("")) + "," + String(gps.fix().satellites);
    const uint8_t n = g_node->discoveredCount;
    s_lastHits = n;
    if (n) s_answered++;
    for (uint8_t i = 0; i < n; i++) {
      const DiscoverHit& h = g_node->discovered[i];
      char nm[36], key[10];
      ContactInfo* c = g_node->contact(h.pub);
      if (c) sanitize(c->name, nm, sizeof(nm)); else strlcpy(nm, "(unknown)", sizeof(nm));
      for (char* p = nm; *p; p++) if (*p == ',' || *p == '"') *p = ' ';
      snprintf(key, sizeof(key), "%02x%02x%02x%02x", h.pub[0], h.pub[1], h.pub[2], h.pub[3]);
      appendLine(s_rangePath, where + "," + nm + "," + key + "," + String(h.theirSnr4 / 4.0, 1) + "," +
                              String(h.ourSnr4 / 4.0, 1) + "," + String(h.rssi));
      if (h.ourSnr4 >= s_bestSnr4) { s_bestSnr4 = h.ourSnr4; strlcpy(s_rangeBest, nm, sizeof(s_rangeBest)); }
    }
    s_hitsTotal += n;
    if (!n) appendLine(s_rangePath, where + ",none,,,,");
  }
  // Next round.
  if (!s_rangeAsked && (int32_t)(now - s_rangeNext) >= 0) {
    s_rangeNext = now + s_rangeEvery * 1000UL;
    if (g_node->discover()) s_rangeAsked = now;
  }
}

static void rangePage() {
  auto* v = new TextPageView("Range test", [](std::vector<String>& out) {
    out.push_back(s_range ? "RUNNING - leave it on, the screen can go off" : "stopped");
    out.push_back(String("discover every ") + s_rangeEvery + " s");
    double la, lo;
    out.push_back(fix(la, lo) ? String("gps  ") + String(la, 5) + ", " + String(lo, 5) + "  (" + gps.fix().satellites + " sats)"
                              : String("gps  searching for a fix..."));
    out.push_back(String("rounds ") + s_rounds + "   answered " + s_answered + "   answers " + s_hitsTotal);
    if (s_rangeAsked) out.push_back(String("listening... ") + (LISTEN_MS - (millis() - s_rangeAsked)) / 1000 + " s");
    else if (s_rounds) out.push_back(String("last round: ") + s_lastHits + (s_lastHits == 1 ? " repeater" : " repeaters"));
    if (s_rangeBest[0]) out.push_back(String("best heard: ") + s_rangeBest + "  " + String(s_bestSnr4 / 4.0, 1) + " dB");
    if (s_rangePath[0]) out.push_back(String("log  sd ") + s_rangePath);
    out.push_back("");
    out.push_back("press: start / stop");
  }, 1000);
  v->onPress = [] { if (s_range) rangeStop(); else rangeStart(); };
  nav.push(v);
}

// ---- SOS -------------------------------------------------------------------------------------
static bool s_sos = false;
static uint32_t s_sosNext = 0, s_sosSent = 0;
static const uint32_t SOS_EVERY_MS = 5UL * 60UL * 1000UL;
// Why the countdown started when it wasn't the user ("no movement for 10 min"),
// and so why the SOS went out: it goes in the message, for whoever reads it.
static char s_armWhy[40] = "", s_sosWhy[40] = "";

bool sosOn() { return s_sos; }

// The SOS channel is kept apart from the UI settings blob so adding it doesn't
// change that blob's layout (which the settings mirror and restore depend on).
static int sosChannel() {
  Preferences p;
  int idx = 0;
  uint8_t sec[6];
  bool haveSec = false;
  if (p.begin("inw-field", true)) {
    idx = p.getInt("sosch", 0);
    haveSec = p.getBytes("sossec", sec, 6) == 6;
    p.end();
  }
  // Known by its key: the place in the list moves when another channel is left, and the
  // SOS would have gone to whatever took it.
  if (haveSec && g_node) {
    const int at = g_node->findChannelBySecret(sec);
    if (at >= 0) return at;
    idx = -1;
  }
  ChannelDetails ch;
  if (!g_node || !g_node->getChannel(idx, ch) || !ch.name[0]) {
    for (int i = 0; i < MAX_GROUP_CHANNELS; i++) if (g_node && g_node->getChannel(i, ch) && ch.name[0]) return i;
    return -1;
  }
  return idx;
}
static void setSosChannel(int idx) {
  Preferences p;
  ChannelDetails ch;
  if (!g_node || !g_node->getChannel(idx, ch) || !p.begin("inw-field", false)) return;
  p.putInt("sosch", idx);
  p.putBytes("sossec", ch.channel.secret, 6);
  p.end();
}
// Chosen before it was kept by its key: written down once, at start-up, while the place is right.
void pinSosChannel() {
  Preferences p;
  int idx = -1;
  if (p.begin("inw-field", true)) { if (p.isKey("sosch") && !p.isKey("sossec")) idx = p.getInt("sosch", -1); p.end(); }
  if (idx >= 0) setSosChannel(idx);
}

static void sosSend() {
  const int idx = sosChannel();
  if (idx < 0 || !g_node) { logs.add(LOG_ERROR, "sos: no channel to send on"); return; }
  ChannelDetails ch;
  g_node->getChannel(idx, ch);
  double la, lo;
  char text[140], why[48] = "";              // with the reason, still under 125 at most
  if (s_sosWhy[0]) snprintf(why, sizeof(why), " (%s)", s_sosWhy);
  if (fix(la, lo))
    snprintf(text, sizeof(text), "SOS - %s needs help%s. At %.5f,%.5f (gps, %u sats)", g_node->name(), why, la, lo,
             gps.fix().satellites);
  else if (g_node->prefs().node_lat || g_node->prefs().node_lon)
    snprintf(text, sizeof(text), "SOS - %s needs help%s. Last known %.5f,%.5f (no gps fix now)", g_node->name(), why,
             g_node->prefs().node_lat, g_node->prefs().node_lon);
  else
    snprintf(text, sizeof(text), "SOS - %s needs help%s. Position unknown (no gps fix)", g_node->name(), why);
  const uint32_t id = history.add(ConvKey::channel(ch.channel.secret), HF_OUT, ST_SENDING, g_node->name(), text, app::now());
  g_node->sendChannel(idx, text, id);
  s_sosSent++;
  logs.add(LOG_WARN, "sos sent (%lu) on %s", (unsigned long)s_sosSent, ch.name);
}

static void sosStart() {
  if (sosChannel() < 0) { nav.toast("join a channel first - sos goes to a channel", 3000); return; }
  s_sos = true;
  s_sosSent = 0;
  strlcpy(s_sosWhy, s_armWhy, sizeof(s_sosWhy));
  sosSend();                                 // position may be old; the next send has a fresh fix
  s_sosNext = millis() + SOS_EVERY_MS;
  haptic.buzz(3);
  nav.banner("SOS on", "sent now and every 5 minutes. tools > field to stop.", 6000);
}

static void sosStop() {
  if (!s_sos) return;
  s_sos = false;
  logs.add(LOG_INFO, "sos stopped after %lu sends", (unsigned long)s_sosSent);
  nav.toast("sos stopped", 3000);
}

static void sosTick() {
  if (!s_sos || (int32_t)(millis() - s_sosNext) < 0) return;
  s_sosNext = millis() + SOS_EVERY_MS;
  sosSend();
}

// Countdown before an SOS goes out: a pocketed pager pressed five times shouldn't
// call for help. Any key, the wheel or backspace cancels. The countdown itself
// runs in field::tick(), not in this view: someone in a panic keeps pressing the
// side button, which locks the screen on top of this view, and a countdown that
// only ran while its view was on top would then never send.
static uint32_t s_armAt = 0;                 // millis the countdown started; 0 = not armed
// 20 s: long enough to notice an SOS you didn't mean and cancel it, from a pocket.
static constexpr uint32_t ARM_MS = 20000;
static uint32_t armRemaining() {
  if (!s_armAt) return 0;
  // Signed: s_armAt is millis()|1, one ahead of millis() on an even millisecond.
  // Unsigned, that wrapped to "the time has passed" and could skip the cancel window.
  const int32_t e = max((int32_t)(millis() - s_armAt), (int32_t)0);
  return e >= (int32_t)ARM_MS ? 0 : (uint32_t)(ARM_MS - e + 999) / 1000;
}

// A siren for each second of the countdown: a square wave sweeping up and back
// down, ~0.9 s so one per second. Full volume even when the pager is muted or in
// quiet hours - arming an SOS is deliberate, and whoever is nearby should hear
// it. The user's volume comes back when the countdown ends either way.
static const ToneStep SOS_SIREN[] = {{880, 440, 1400}, {1400, 440, 880}};
static const Jingle SOS_SIREN_J = {"sos", SOS_SIREN, 2, WAVE_SQUARE, false};
static void sirenOn()  { jingle.setVolume(100); jingle.play(&SOS_SIREN_J); }
static void sirenOff() { app::applySound(); }

class SosArmView : public View {
public:
  SosArmView() { haptic.buzz(2); }
  void tick() override {
    if (!s_armAt) { if (nav.top() == this) nav.pop(); return; }   // sent or cancelled
    _shown = armRemaining();
    dirty = true;                                   // the shockwaves move every frame
  }
  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    g.fillRect(0, L::HEAD_Y, L::W, L::H - L::HEAD_Y, t.red);
    // A shockwave out from the middle on every beat of the countdown. Red in
    // every theme: an emergency screen should always look like one.
    g.setClipRect(0, L::HEAD_Y, L::W, L::H - L::HEAD_Y);        // not over the status bar
    const uint32_t beat = (millis() - s_armAt) % 1000;
    for (int k = 0; k < 2; k++) {
      const float ph = (beat + k * 350) % 1000 / 1000.0f;
      const int r = 10 + (int)(ph * 260);
      const uint16_t c = ph < 0.35f ? t.white : ph < 0.7f ? 0xFD55 : 0xFB6D;   // white, pale red, soft red
      g.drawCircle(L::W / 2, 118, r, c);
      g.drawCircle(L::W / 2, 118, r + 1, c);
    }
    g.clearClipRect();
    g.setTextColor(t.white, t.red);
    g.setTextDatum(textdatum_t::middle_center);
    g.setFont(&fonts::Font4);
    g.drawString("SOS", L::W / 2, 70);
    char b[48];
    snprintf(b, sizeof(b), "sending in %lu", (unsigned long)armRemaining());
    g.drawString(b, L::W / 2, 110);
    g.setFont(&fonts::Font2);
    int y = 145;
    if (s_armWhy[0]) { g.drawString(s_armWhy, L::W / 2, 138); y = 158; }   // the man-down alarm started it
    const int idx = sosChannel();
    ChannelDetails ch;
    if (idx >= 0 && g_node && g_node->getChannel(idx, ch)) {
      char nm[40];
      sanitize(ch.name, nm, sizeof(nm));
      richFit(g, nm, L::W - 230);
      char to[80];
      snprintf(to, sizeof(to), "to channel %s, with your position", nm);
      g.drawString(to, L::W / 2, y);
    }
    g.drawString("press any key to cancel", L::W / 2, s_armWhy[0] ? 182 : 180);
    g.setTextDatum(textdatum_t::top_left);
  }
  void key(char) override { cancel(); }
  void press() override { cancel(); }
  void rotate(int) override { cancel(); }
  bool backspace() override { cancel(); return true; }
  bool wantsAllKeys() override { return true; }
private:
  void cancel() {
    if (!s_armAt) return;
    s_armAt = 0;
    motion::noteActivity();                  // someone is there: the man-down clock starts over
    sirenOff();
    logs.add(LOG_INFO, "sos countdown cancelled");
    nav.pop();
    nav.toast("sos cancelled");
  }
  uint32_t _shown = 99;
};

void sosArm(const char* why) {
  if (s_sos) { nav.toast("sos is already on - tools > field to stop", 3000); return; }
  if (s_armAt) return;                       // already counting down
  strlcpy(s_armWhy, why ? why : "", sizeof(s_armWhy));
  s_armAt = millis() | 1;
  dimmer.wake();
  nav.push(new SosArmView());
}

static void armTick() {
  static uint32_t lastSec = 0;
  if (!s_armAt) { lastSec = 0; return; }
  // Siren and a buzz on every second, from here rather than the view so they
  // carry on even if the countdown screen is covered.
  const uint32_t left = armRemaining();
  if (left && left != lastSec) { lastSec = left; haptic.buzz(1); sirenOn(); }
  if (left) return;
  lastSec = 0;
  s_armAt = 0;                               // the view sees this and closes itself
  sirenOff();
  sosStart();
}

// Five presses of the side button inside four seconds.
void sosNoteButton() {
  static uint32_t t[5] = {};
  static uint8_t i = 0;
  const uint32_t now = millis();
  t[i] = now;
  i = (i + 1) % 5;
  const uint32_t oldest = t[i];
  if (oldest && now - oldest < 4000) {
    memset(t, 0, sizeof(t));
    sosArm();
  }
}

// ---- man-down alarm --------------------------------------------------------------------------
// No movement for the time set under SOS beacon (motion.h keeps the clock, and any
// key or the wheel counts as moving): a minute of chirps that come faster, on a
// screen saying why, then the SOS countdown above. Moving the pager or pressing
// anything starts the time again. It waits while the pager charges: on a charger
// it's on a desk or a nightstand, not on someone who is down.
static constexpr uint32_t MD_WARN_MS = 60000;
static bool s_mdWarn = false;
// Two quick rising chirps: still "a chirp", but long enough to carry (one 70 ms blip
// went unheard on a pager).
static const ToneStep MD_CHIRP[] = {{2000, 90, 2900}, {0, 60}, {2000, 90, 2900}};
static const Jingle MD_CHIRP_J = {"chirp", MD_CHIRP, 3, WAVE_SQUARE, false};

static uint32_t mdLimit() { return motion::manDownMin() * 60000UL; }
static uint32_t mdLeft() {
  const uint32_t s = motion::stillFor(), l = mdLimit();
  return s >= l ? 0 : (l - s + 999) / 1000;
}

#if INW_DEV
bool manDownOnUsb = false;
#else
static constexpr bool manDownOnUsb = false;
#endif

// Why it isn't counting, or nullptr when it is.
static const char* manDownWaiting() {
  if (!motion::manDownMin()) return "off";
  if (s_sos) return "waiting: the SOS is on";
  if (!motion::running()) return "motion sensor not responding";
  if (app::pluggedIn() && !manDownOnUsb) return "waiting: on the charger";
  return nullptr;
}

// Amber, where the countdown is red: this one is still asking.
class ManDownView : public View {
public:
  void tick() override {
    if (!s_mdWarn) { if (nav.top() == this) nav.pop(); return; }   // moved, or on to the countdown
    const uint32_t left = mdLeft();
    if (left != _shown) { _shown = left; dirty = true; dimmer.wake(); }   // lit for the whole minute
  }
  void draw(Canvas& g) override {
    const uint16_t amber = 0xFDA0;
    g.fillRect(0, L::HEAD_Y, L::W, L::H - L::HEAD_Y, amber);
    g.setTextColor(TFT_BLACK, amber);
    g.setTextDatum(textdatum_t::middle_center);
    g.setFont(&fonts::Font4);
    g.drawString("Are you OK?", L::W / 2, 66);
    char b[48];
    snprintf(b, sizeof(b), "SOS countdown in %lu", (unsigned long)mdLeft());
    g.drawString(b, L::W / 2, 106);
    g.setFont(&fonts::Font2);
    snprintf(b, sizeof(b), "no movement for %lu min", (unsigned long)(motion::stillFor() / 60000));
    g.drawString(b, L::W / 2, 146);
    g.drawString("move the pager or press any key", L::W / 2, 176);
    g.setTextDatum(textdatum_t::top_left);
  }
  // main.cpp already counts every input as movement; the tick then closes this.
  void key(char) override { motion::noteActivity(); }
  void press() override { motion::noteActivity(); }
  void rotate(int) override { motion::noteActivity(); }
  bool backspace() override { motion::noteActivity(); return true; }
  bool wantsAllKeys() override { return true; }
private:
  uint32_t _shown = 0;
};

static void mdEnd() {
  if (!s_mdWarn) return;
  s_mdWarn = false;
  app::applySound();                         // the chirps' volume back to the user's
}

static void manDownTick() {
  static uint32_t lastChirp = 0;
  if (s_armAt || manDownWaiting()) { mdEnd(); return; }
  const uint32_t still = motion::stillFor(), limit = mdLimit();
  const uint32_t warn = min(MD_WARN_MS, limit / 2);   // the dev build's 1-minute setting warns for 30 s
  if (still + warn < limit) {
    if (s_mdWarn) nav.toast("man-down alarm reset");   // moved, or a key: say it was heard
    mdEnd();
    return;
  }
  if (still >= limit) {
    mdEnd();
    char why[40];
    snprintf(why, sizeof(why), "no movement for %u min", motion::manDownMin());
    logs.add(LOG_WARN, "man-down: sos countdown, still %u min", motion::manDownMin());   // log lines hold 43
    sosArm(why);
    return;
  }
  if (!s_mdWarn) {
    s_mdWarn = true;
    lastChirp = 0;
    logs.add(LOG_INFO, "man-down: no movement, warning");
    dimmer.wake();
    nav.push(new ManDownView());
  }
  // A chirp and a buzz every 6 s, every 3 s from half a minute out, every second
  // for the last ten. Loud even when muted: whoever turned this on wants to hear it.
  const uint32_t left = limit - still;
  const uint32_t every = left > 30000 ? 6000 : left > 10000 ? 3000 : 1000;
  if (!lastChirp || millis() - lastChirp >= every) {
    lastChirp = millis();
    haptic.buzz(1);
    jingle.setVolume(100);                   // as loud as the SOS siren
    jingle.play(&MD_CHIRP_J);
#if INW_DEV
    Serial.printf("[man-down] chirp, %lus left, %s\n", (unsigned long)(left / 1000), jingle.playing() ? "playing" : "NOT playing");
#endif
  }
}

static void sosMenu() {
  auto* m = new MenuView("SOS beacon");
  m->rebuild = [](MenuView& v) {
    v.info("status", []() -> String { return s_sos ? String("ON - sent ") + s_sosSent + (s_sosSent == 1 ? " time" : " times") : String("off"); });
    if (s_sos) v.action("STOP SOS", [] { sosStop(); nav.pop(); });
    else v.action("send SOS now (20 s countdown)", [] { nav.pop(); sosArm(); });
    v.value("channel", []() -> String {
      const int idx = sosChannel();
      ChannelDetails ch;
      if (idx < 0 || !g_node->getChannel(idx, ch)) return String("none joined");
      char nm[40]; sanitize(ch.name, nm, sizeof(nm));
      return String(nm);
    }, [] {
      // Step to the next joined channel.
      int idx = sosChannel();
      for (int k = 1; k <= MAX_GROUP_CHANNELS; k++) {
        const int j = (idx + k) % MAX_GROUP_CHANNELS;
        ChannelDetails ch;
        if (g_node->getChannel(j, ch) && ch.name[0]) { setSosChannel(j); break; }
      }
      nav.invalidate();
    });
    v.info("repeats", []() -> String { return String("every 5 min until stopped"); });
    v.info("shortcut", []() -> String { return String("press the side button 5 times fast"); });
    v.header("man-down alarm");
    v.value("no movement for", []() -> String {
      const uint8_t m = motion::manDownMin();
      return m ? String(m) + " min" : String("off");
    }, [] {
#if INW_DEV
      static const uint8_t M[] = {0, 1, 5, 10, 15, 30};   // 1 min, for trying it out
#else
      static const uint8_t M[] = {0, 5, 10, 15, 30};
#endif
      constexpr uint8_t N = sizeof(M) / sizeof(M[0]);
      uint8_t i = 0;
      for (uint8_t k = 0; k < N; k++) if (M[k] == motion::manDownMin()) i = k;
      motion::setManDownMin(M[(i + 1) % N]);
      if (motion::manDownMin() && !motion::running()) nav.toast("motion sensor not responding", 3000);
      nav.invalidate();
    });
    v.info("now", []() -> String {
      if (const char* w = manDownWaiting()) return String(w);
      const uint32_t s = motion::stillFor() / 1000;
      return s < 60 ? String("watching") : String("still for ") + (s / 60) + " min";
    });
    v.info("then", []() -> String { return String("a minute of chirps, then the SOS countdown"); });
  };
  m->rebuild(*m);
  nav.push(m);
}

// ---- breadcrumb trail ------------------------------------------------------------------------
static bool s_trail = false;
static std::vector<TrailPt>* s_pts = nullptr;
static uint32_t s_trailCheck = 0;
static double s_walked = 0;
static double s_farLat = 0, s_farLon = 0;   // fixes far from the trail's end: how many in a row agree
static uint8_t s_far = 0;
static char s_trailPath[64] = "";
static const size_t TRAIL_MAX = 5000;       // ~40 kB in PSRAM; about 75 km at 15 m spacing
static const double TRAIL_STEP_M = 15;

bool trailOn() { return s_trail; }
const TrailPt* trail(size_t& n) { n = s_pts ? s_pts->size() : 0; return n ? s_pts->data() : nullptr; }

static void trailStart() {
  if (!s_pts) s_pts = new std::vector<TrailPt>();
  s_pts->clear();
  s_pts->reserve(256);
  s_walked = 0;
  s_far = 0;
  s_trail = true;
  s_trailCheck = 0;
  if (!openLog("trail", "trail", "time_utc,lat,lon,sats", s_trailPath, sizeof(s_trailPath))) s_trailPath[0] = 0;
  logs.add(LOG_INFO, "trail started%s%s", s_trailPath[0] ? ": " : " (no sd, map only)", s_trailPath);
}

static void trailStop() {
  if (!s_trail) return;
  s_trail = false;
  saveLog();
  logs.add(LOG_INFO, "trail stopped: %u points, %s", (unsigned)(s_pts ? s_pts->size() : 0), distText(s_walked).c_str());
}

static void trailTick() {
  if (!s_trail || millis() - s_trailCheck < 5000) return;
  s_trailCheck = millis();
  double la, lo;
  if (!fix(la, lo)) return;
  if (!s_pts->empty()) {
    const TrailPt& p = s_pts->back();
    const double d = metres(p.lat, p.lon, la, lo);
    if (d <= 2000) s_far = 0;
    if (d < TRAIL_STEP_M) return;
    if (d > 2000) {
      // A GPS jump, not a walk - unless it stays there: a drive or a tunnel without a fix.
      // Then the trail goes on from here, and the gap isn't counted as walked.
      s_far = s_far && metres(s_farLat, s_farLon, la, lo) <= 2000 ? s_far + 1 : 1;
      s_farLat = la; s_farLon = lo;
      if (s_far < 3) return;
      s_far = 0;
    } else s_walked += d;
  }
  if (s_pts->size() >= TRAIL_MAX) s_pts->erase(s_pts->begin() + 1);   // keep the start, drop the oldest after it
  s_pts->push_back({(float)la, (float)lo});
  appendLine(s_trailPath, utcStamp() + "," + String(la, 6) + "," + String(lo, 6) + "," + String(gps.fix().satellites));
}

static void trailPage() {
  auto* v = new TextPageView("Breadcrumb trail", [](std::vector<String>& out) {
    out.push_back(s_trail ? "RECORDING - the screen can go off" : "stopped");
    const size_t n = s_pts ? s_pts->size() : 0;
    out.push_back(String("points ") + n + "   walked " + distText(s_walked));
    double la, lo;
    if (n && fix(la, lo)) {
      const TrailPt& s = s_pts->front();
      const double d = metres(la, lo, s.lat, s.lon), b = bearing(la, lo, s.lat, s.lon);
      out.push_back(String("back to start: ") + distText(d) + "  " + String((int)lround(b)) + " deg " + compass(b));
    } else if (!fix(la, lo)) {
      out.push_back("gps  searching for a fix...");
    }
    if (s_trailPath[0]) out.push_back(String("log  sd ") + s_trailPath);
    out.push_back("the map shows the trail and the start point");
    out.push_back("");
    out.push_back(s_trail ? "press: stop" : "press: start a new trail");
  }, 1000);
  v->onPress = [] { if (s_trail) trailStop(); else trailStart(); };
  nav.push(v);
}

// ---- menu / loop ------------------------------------------------------------------------------
// The SOS countdown and the man-down warning count too, so the SOS goes out with a
// fresh position rather than one from the last half-hourly fix.
bool wantsGps() { return s_range || s_sos || s_trail || s_armAt || s_mdWarn; }

void tick() {
  rangeTick();
  armTick();
  manDownTick();
  sosTick();
  trailTick();
  saveLogTick();
}

void openMenu() {
  auto* m = new MenuView("Field");
  m->rebuild = [](MenuView& v) {
    v.action(s_range ? "range test  (running)" : "range test", [] { rangePage(); });
    v.adjust("range test: discover every", []() -> String { return String(s_rangeEvery) + " s"; }, [](int d) {
      static const uint16_t S[] = {15, 30, 60, 120};
      int i = 0;
      for (int k = 0; k < 4; k++) if (S[k] <= s_rangeEvery) i = k;
      s_rangeEvery = S[constrain(i + d, 0, 3)];
    });
    v.action(s_sos ? "SOS beacon  (ON)" : "SOS beacon", [] { sosMenu(); });
    v.action(s_trail ? "breadcrumb trail  (recording)" : "breadcrumb trail", [] { trailPage(); });
    v.info("gps", []() -> String { return wantsGps() ? String("kept on while these run") : String("as set in settings"); });
  };
  m->rebuild(*m);
  nav.push(m);
}

}  // namespace field
