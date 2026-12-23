// Things that happen to the simulated device, as steps of "hwboot" (hw_test.cpp):
//   gps is a sentence down the GPS's serial line, read by the firmware's own parser;
//   battery and plug set what the board's battery stand-in reports;
//   dm and chan are messages arriving, stored as node.cpp's receive hooks store them.
#include <Arduino.h>
#include "sim.h"
#include "app.h"
#include "battery.h"
#include "gps.h"
#include "history.h"
#include "node.h"
#include "hw_node.h"

extern Gps gps;
extern Battery battery;

static void nmea(const char* body, bool spoil) {
  uint8_t sum = 0;
  for (const char* p = body; *p; p++) sum ^= (uint8_t)*p;
  char b[128];
  snprintf(b, sizeof(b), "$%s*%02X\r\n", body, spoil ? sum ^ 1 : sum);
  Serial1.simFeed(b);
}
// ddmm.mmmm,N as NMEA packs it.
static void degMin(char* out, size_t cap, double v, int width, char pos, char neg) {
  const double a = fabs(v), d = floor(a);
  snprintf(out, cap, "%0*d%07.4f,%c", width, (int)d, (a - d) * 60, v < 0 ? neg : pos);
}
static void fixAt(double lat, double lon, bool spoil) {
  char la[24], lo[24], b[120], hms[8], dmy[8];
  degMin(la, sizeof(la), lat, 2, 'N', 'S');
  degMin(lo, sizeof(lo), lon, 3, 'E', 'W');
  const time_t t = (time_t)app::now();
  struct tm tm;
  gmtime_r(&t, &tm);
  snprintf(hms, sizeof(hms), "%02d%02d%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
  snprintf(dmy, sizeof(dmy), "%02d%02d%02d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year % 100);
  snprintf(b, sizeof(b), "GNRMC,%s.00,A,%s,%s,0.0,,%s,,,A", hms, la, lo, dmy);
  nmea(b, spoil);
  snprintf(b, sizeof(b), "GNGGA,%s.00,%s,%s,1,09,1.0,580.0,M,,M,,", hms, la, lo);
  nmea(b, spoil);
}

static bool split(const char* s, char* head, size_t cap, const char*& rest) {
  const char* c = strchr(s, '/');
  if (!c || (size_t)(c - s) >= cap) return false;
  memcpy(head, s, c - s);
  head[c - s] = 0;
  rest = c + 1;
  return true;
}

// "gps:47.65,-117.42" "gpsbad:lat,lon" "gpslost" "battery:45" "plug:1" "wait:SECONDS"
// "dm:NAME/text" "chan:#name/who/text". False if it is none of these (or names nobody).
bool hwevents::step(const char* s) {
  double lat, lon;
  if (sscanf(s, "gps:%lf,%lf", &lat, &lon) == 2 || sscanf(s, "gpsbad:%lf,%lf", &lat, &lon) == 2) {
    if (!gps.started()) gps.begin();
    fixAt(lat, lon, s[3] == 'b');
    while (Serial1.available()) gps.update();
    return true;
  }
  if (!strcmp(s, "gpslost")) {
    nmea("GNRMC,,V,,,,,,,,,,N", false);
    while (Serial1.available()) gps.update();
    return true;
  }
  if (!strncmp(s, "battery:", 8)) { battery.pct = (uint8_t)constrain(atoi(s + 8), 0, 100); return true; }
  if (!strncmp(s, "plug:", 5)) { battery.plugged = s[5] == '1'; return true; }
  if (!strncmp(s, "wait:", 5)) { sim::advance((uint32_t)atoi(s + 5) * 1000u); return true; }
  char a[32], who[24];
  const char* rest;
  if (!strncmp(s, "dm:", 3) && split(s + 3, a, sizeof(a), rest)) {
    for (int i = 0; i < g_node->num_contacts; i++) {
      const ContactInfo& c = g_node->contacts[i];
      if (strcmp(c.name, a)) continue;
      history.add(ConvKey::contact(c.id.pub_key), 0, ST_RECV, c.name, rest, app::now(), 1, 26);
      if (g_node->onEvent) g_node->onEvent(NodeEvent::DirectMsg, &c);
      return true;
    }
    return false;
  }
  if (!strncmp(s, "chan:", 5) && split(s + 5, a, sizeof(a), rest) && split(rest, who, sizeof(who), rest)) {
    for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
      if (strcmp(g_node->channels[i].name, a)) continue;
      history.add(ConvKey::channel(g_node->channels[i].channel.secret), 0, ST_RECV, who, rest, app::now(), 2, 18);
      if (g_node->onEvent) g_node->onEvent(NodeEvent::ChannelMsg, &i);
      return true;
    }
  }
  return false;
}

// "FIX LAT LON SATS DATE BATTERY CHARGING UNREAD"
std::string hwevents::report() {
  const GpsFix& f = gps.fix();
  char b[120];
  snprintf(b, sizeof(b), "%d %.4f %.4f %u %04u-%02u-%02u %u %d %u", gps.fresh(), f.lat, f.lon, f.satellites, f.year, f.month, f.day,
           app::batteryPct(), app::charging(), history.totalUnread());
  return b;
}
