#include "settings.h"
#include "logstore.h"
#include "haptic.h"
extern LogStore logs;
#include <Preferences.h>
#include <SPIFFS.h>
#include <SD.h>
#include <stddef.h>

UiSettings ui_settings;

// NVS holds the live copy, but it is the ONE copy: anything that clears NVS -
// running other firmware on this board, a corrupt page ESP-IDF decides to wipe,
// an erase - took every preference with it and there was nothing to restore
// from. Contacts, channels, messages and the identity all have two or three
// copies; these now do too. MIRROR is written beside the mesh stores and
// mirrored to SD by the usual backup.
static const char* MIRROR = "/ui.bin";
static bool s_fromNvs = false;

// A saved copy from an older build is a prefix of ours (fields are only ever
// appended), but its length includes the old struct's tail padding, which must not
// land on fields added since. So a shorter copy is taken only up to the first field
// of the newest release it could hold: each entry below is where a release began
// adding. (Getting this wrong resets the settings added in between, on update.)
static void adopt(UiSettings* s, const uint8_t* buf, size_t len) {
  size_t n = len;
  if (len < sizeof(UiSettings)) {
    static const size_t ADDED[] = {offsetof(UiSettings, wifiOn), offsetof(UiSettings, tzZone),
                                   offsetof(UiSettings, squatchQuiet),   // after the 1.2.2 beta
                                   offsetof(UiSettings, chatText),   // chat text size (GitHub #14)
                                   offsetof(UiSettings, gamesQuiet)};  // 1.2.22 on the pager: without it the text size was lost
    for (size_t b : ADDED) if (len >= b) n = b;
  }
  memcpy((void*)s, buf, min(n, sizeof(UiSettings)));
  s->keepSane();
}

// Nothing vouches for what is inside a copy: one from a failing card, or cut short, can say
// anything. A screen that goes off after 0 seconds, or a place in a list of 14 that isn't one
// of them, would stay with the device from then on. What Settings can choose is left as it is.
void UiSettings::keepSane() {
  for (bool* b : {&clock24, &gpsSetsClock, &lockOnSleep, &vibrate, &keyHaptics, &scrollTick, &sound, &bootJingle, &notifyDM, &notifyChannel, &notifyRoom,
                  &notifyNewContact, &channelMentionsOnly, &dnd, &wakeOnMessage, &kbFlash, &dndSchedule, &autoRetry, &autoResetPath, &showHops, &showSnr,
                  &compactChat, &ignoreOneChar, &miles, &ble, &gpsOn, &gpsLivePosition, &mapLabels, &wifiOn, &tileFetch, &ntpSync, &smartCharge, &autoSaver,
                  &autoUpdateCheck, &betaUpdates, &wheelUnlock, &hideHashBytes, &squatchQuiet}) {
    uint8_t v; memcpy(&v, b, 1);
    if (v > 1) *b = true;                      // as a bool, 2 is neither
  }
  const UiSettings d;
  brightness = constrain(brightness, 1, 16);
  dimSecs = constrain(dimSecs, 5, 600);
  sleepSecs = constrain(sleepSecs, 10, 1800);
  volume = min<uint8_t>(volume, 100);
  if (tzMinutes < -720 || tzMinutes > 840) tzMinutes = 0;
  if (vibeMode >= Haptic::CONFIG_COUNT) vibeMode = d.vibeMode;
  if (dndStart > 23) dndStart = d.dndStart;
  if (dndEnd > 23) dndEnd = d.dndEnd;
  if (autoAdvertHours > 48) autoAdvertHours = 0;
  if (!(fabsf(mapLat) <= 85) || !(fabsf(mapLon) <= 180)) { mapLat = d.mapLat; mapLon = d.mapLon; }   // written this way round for "not a number"
  if (saverPct < 5 || saverPct > 50) saverPct = d.saverPct;
  if (tileSource > 2) tileSource = 0;
  if (unplugPos >= UNPLUG_N) unplugPos = 0;
  for (uint16_t& m : unplugMin) if (m > 1440) m = 0;
  for (auto& q : quick) q[sizeof(q) - 1] = 0;
  tileUrl[sizeof(tileUrl) - 1] = 0;
}

// One blob: forty keys would be forty flash writes every time a toggle moves.
// A version mismatch falls back to defaults, which beats misreading.
void UiSettings::load() {
  Preferences p;
  if (!p.begin("inw-ui", true)) return;
  // A shorter blob is an older build: its fields are a prefix of ours (new ones
  // are only ever appended), so read what's there and keep defaults for the rest.
  // A longer one is a newer build's, or another board's (the T-Deck's has fields
  // after ours): ours are a prefix of it, so adopt() takes those. Turning it away
  // would reset every setting on going back to an older release.
  const size_t len = p.getBytesLength("blob");
  if (p.getUChar("ver", 0) == VERSION && len > 0 && len <= 4096) {
    uint8_t* buf = (uint8_t*)malloc(len);
    if (buf) {
      const bool ok = p.getBytes("blob", buf, len) == len;   // a failed read leaves the flash copy to stand in
      if (ok) adopt(this, buf, len);
      free(buf);
      s_fromNvs = ok;
    }
  }
  p.end();
}

static bool s_mirrorWins = false;     // NVS still holds settings older than the flash copy
void UiSettings::save() {
  Preferences p;
  if (!p.begin("inw-ui", false)) {
    logs.add(LOG_WARN, "settings not saved to nvs (won't open)");
    saveMirror();
    return;
  }
  p.putUChar("ver", VERSION);
  // A blob that won't write (a full or damaged NVS) would bring back defaults - and
  // the first-start setup - at every start, with nothing to say why. Say it.
  // The old blob must not stay behind either: the next start would load it and undo the
  // change without a word, with the newer flash copy never looked at (GitHub #17).
  // Removing it also makes room, so the second try usually works.
  bool saved = p.putBytes("blob", this, sizeof(UiSettings)) == sizeof(UiSettings);
  if (!saved) { p.remove("blob"); saved = p.putBytes("blob", this, sizeof(UiSettings)) == sizeof(UiSettings); }
  if (!saved) {
    Serial.println("[ui] settings NOT saved to NVS (full or damaged?): the flash copy stands in");
    logs.add(LOG_WARN, "settings not saved to nvs");
  }
  // Even the old blob won't go: mark the flash copy as the one to believe at the next start.
  const bool stale = !saved && p.isKey("blob");
  p.end();
  if (stale != s_mirrorWins) {
    s_mirrorWins = stale;
    if (!stale) SPIFFS.remove("/ui.win");
    else { File f = SPIFFS.open("/ui.win", FILE_WRITE); if (f) { f.write((uint8_t)1); f.close(); } }
  }
  saveMirror();
}

bool UiSettings::mirrorWins() { return s_mirrorWins; }

// At start-up, when /ui.win is on flash (importBeforeNode's listing sees it).
bool UiSettings::adoptMirror() {
  s_mirrorWins = true;
  uint8_t buf[sizeof(UiSettings) + 1];
  File f = SPIFFS.open(MIRROR, FILE_READ);
  const size_t n = f ? min((size_t)f.size(), sizeof(buf)) : 0;
  const bool ok = n >= 2 && f.read(buf, n) == (int)n && buf[0] == VERSION;
  if (f) f.close();
  if (ok) adopt(this, buf + 1, n - 1);
  return ok;
}

// Same bytes as the NVS blob, one version byte in front. Only written when it
// changed: the mirror is flash too, and save() runs on every settings edit.
bool inwQueueReplace(const char* path, const uint8_t* data, size_t len);   // tools/patch_meshcore.py
static bool s_haveMirror = false;           // what was last handed over for it is on flash, or on its way
void UiSettings::mirrorFailed() { s_haveMirror = false; }
void UiSettings::saveMirror() {
  static uint8_t last[sizeof(UiSettings) + 1];
  bool& have = s_haveMirror;
  uint8_t buf[sizeof(UiSettings) + 1];
  buf[0] = VERSION;
  memcpy(buf + 1, this, sizeof(UiSettings));
  if (have && !memcmp(last, buf, sizeof(buf))) return;
  // Written by the background store task: an open by name on this SPIFFS scans
  // the partition, and save() runs on every settings edit and on leaving the map.
  if (inwQueueReplace(MIRROR, buf, sizeof(buf))) { memcpy(last, buf, sizeof(buf)); have = true; return; }
  File f = SPIFFS.open(MIRROR, FILE_WRITE);
  if (!f) return;
  if (f.write(buf, sizeof(buf)) == sizeof(buf)) { memcpy(last, buf, sizeof(buf)); have = true; }
  f.close();
}

// The copy on flash against what is set now, from the background (dataio.cpp, keepTask). It
// used to be written at every start without looking: 3 to 11 s, with the start held up behind it.
bool UiSettings::mirrorSame() {
  uint8_t buf[sizeof(UiSettings) + 1];
  File f = SPIFFS.open(MIRROR, FILE_READ);
  const bool ok = f && f.size() == sizeof(buf) && f.read(buf, sizeof(buf)) == (int)sizeof(buf);
  if (f) f.close();
  return ok && buf[0] == VERSION && !memcmp(buf + 1, this, sizeof(UiSettings));
}

bool UiSettings::cameFromNvs() { return s_fromNvs; }

// Called once storage is up (load() runs before SPIFFS is mounted, because the
// screen needs a theme first). Only touches anything when NVS came up empty.
uint8_t cardFromBefore();   // dataio.cpp
const char* UiSettings::restoreIfWiped(bool sdReady) {
  if (s_fromNvs) return nullptr;
  uint8_t buf[sizeof(UiSettings) + 1];
  const char* from = nullptr;
  // As in load(): a longer copy (a newer build's) is read as far as our fields go.
  File f = SPIFFS.open(MIRROR, FILE_READ);
  size_t n = f ? min((size_t)f.size(), sizeof(buf)) : 0;
  if (f && n >= 2 && f.read(buf, n) == (int)n && buf[0] == VERSION) {
    adopt(this, buf + 1, n - 1);
    from = "flash copy";
  }
  if (f) f.close();
  if (!from && sdReady && cardFromBefore() != 1) {
    File g = SD.open("/inw/ui.bin", FILE_READ);
    n = g ? min((size_t)g.size(), sizeof(buf)) : 0;
    if (g && n >= 2 && g.read(buf, n) == (int)n && buf[0] == VERSION) {
      adopt(this, buf + 1, n - 1);
      from = "sd card";
    }
    if (g) g.close();
  }
  if (from) { save(); s_fromNvs = true; }    // back into NVS so it survives the next boot
  return from;
}

// Read by node.cpp, which should not depend on the UI headers.
bool inwAutoRetry()     { return ui_settings.autoRetry; }
bool inwAutoResetPath() { return ui_settings.autoResetPath; }
bool inwBleWanted()     { return ui_settings.ble; }
