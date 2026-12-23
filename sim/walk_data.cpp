// The mesh the walk looks at: none at all, an ordinary one, or as much and as awkward as
// it can hold (2000 contacts, 40 channels, 800 messages, names and texts at full length).
#include <Arduino.h>
#include "sim.h"
#include "app.h"
#include "node.h"
#include "history.h"
#include "settings.h"
#include "logstore.h"
#include "regions.h"
#include "walk_data.h"

namespace walkdata {

static uint32_t mix(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; return x ^ (x >> 16); }

static ContactInfo& contact(const char* name, uint8_t type, uint8_t pathLen, uint32_t agoS, double lat = 0, double lon = 0) {
  ContactInfo& c = g_node->contacts[g_node->num_contacts];
  memset(&c, 0, sizeof(c));
  for (int i = 0; i < 32; i++) c.id.pub_key[i] = (uint8_t)(mix(g_node->num_contacts * 64 + i + 7) >> 8);
  g_node->num_contacts++;
  strlcpy(c.name, name, sizeof(c.name));
  c.type = type;
  c.out_path_len = pathLen;
  c.lastmod = c.last_advert_timestamp = sim::epoch - agoS;
  c.gps_lat = (int32_t)(lat * 1e6); c.gps_lon = (int32_t)(lon * 1e6);
  return c;
}
static void channel(int idx, const char* name) {
  ChannelDetails& ch = g_node->channels[idx];
  strlcpy(ch.name, name, sizeof(ch.name));
  for (int i = 0; i < 32; i++) ch.channel.secret[i] = (uint8_t)(mix(90000 + idx * 64 + i) >> 8);
  ch.channel.hash[0] = ch.channel.secret[0];
}

static void answers(const uint8_t* pub, bool big) {   // what a repeater says when asked
  RemoteStatus& s = g_node->_status;
  s.valid = true;
  memcpy(s.pub, pub, 6);
  s.battMv = 4120; s.noiseFloor = -114; s.lastRssi = -92; s.lastSnr4 = 26;
  s.recv = big ? 4294967295u : 48213; s.sent = big ? 4294967295u : 20411;
  s.recvFlood = big ? 4294967295u : 40110; s.recvDirect = big ? 4294967295u : 8103;
  s.sentFlood = big ? 4294967295u : 18000; s.sentDirect = big ? 4294967295u : 2411;
  s.airSecs = big ? 4294967295u : 8123; s.upSecs = big ? 4294967295u : 912345; s.txQueue = big ? 65535 : 2; s.rtt = big ? 99999 : 1840;
  TraceResult& t = g_node->_trace;
  t.valid = true; t.hops = big ? 16 : 3; t.rtt = 5210; t.finalSnr4 = 18;
  for (int i = 0; i < t.hops; i++) { t.hashes[i] = g_node->contacts[i * 3].id.pub_key[0]; t.snr4[i] = (int8_t)(big ? -80 : 30 - i * 9); }
  strlcpy(g_node->telemetryText, big ? "ch 1  voltage 4.12 V\nch 1  temperature 21.4 C\nch 2  humidity 38 %  pressure 1012.6 hPa  luminosity 31200 lux\nch 3  gps 47.65880, -117.42600  altitude 1791 m"
                                     : "ch 1  voltage 4.12 V\nch 1  temperature 21.4 C", sizeof(g_node->telemetryText));
}

static void radioLog(int n, bool big) {
  for (int i = 0; i < n; i++) {
    PacketLogEntry& e = g_node->pktLog[i];
    e.at = 0; e.payloadType = (uint8_t)(i % 12); e.routeType = (uint8_t)(i & 3); e.hops = (uint8_t)(big ? 63 : i % 5); e.len = (uint8_t)(big ? 255 : 30 + i);
    e.snr4 = (int8_t)(big ? -80 : 26 - i); e.rssi = (int16_t)(big ? -132 : -80 - i); e.tx = i % 7 == 3;
  }
  g_node->pktHead = n % InwNode::PKT_LOG_MAX; g_node->pktCount = n;
  for (int i = 0; i < (big ? 48 : 6); i++) logs.add((LogLevel)(i % 3), big ? "line %d of the log as long as one can be here" : "radio: line %d", i);
  const int lines = big ? InwNode::CLI_LINES : 4;
  for (int i = 0; i < lines; i++) snprintf(g_node->cliLog[i], sizeof(g_node->cliLog[i]), i % 2 ? "  %d  -> v1.9 (Build: 10 Sep 2026) MeshCore repeater, as long as a line gets" : "> get line %d", i);
  g_node->cliCount = lines;
}

static void message(const ConvKey& k, uint8_t flags, uint8_t st, const char* who, const char* text, uint32_t agoS, uint8_t hops = 0xFF, int8_t snr4 = 0) {
  const uint8_t path[] = {g_node->contacts[0].id.pub_key[0], g_node->contacts[1].id.pub_key[0], 0x51};
  history.add(k, flags, st, who, text, sim::epoch - agoS, hops, snr4, path, hops <= 3 ? hops : 0);
}

static void ordinary() {
  strlcpy(g_node->prefs().node_name, "Squatch", sizeof(g_node->prefs().node_name));
  contact("Mt Spokane RPT", ADV_TYPE_REPEATER, 0, 120, 47.9217, -117.1133);
  contact("Browne Mtn RPT", ADV_TYPE_REPEATER, 1, 600, 47.6135, -117.3526);
  contact("CDA Hill RPT", ADV_TYPE_REPEATER, 2, 3000, 47.6905, -116.7640);
  contact("Trailhead", ADV_TYPE_CHAT, 1, 300, 47.8960, -117.1280);
  contact("Ridge Runner", ADV_TYPE_CHAT, 2, 900, 47.7512, -117.2050);
  contact("Basecamp", ADV_TYPE_CHAT, 0, 60, 47.6720, -117.4080).flags |= 1;
  contact("Silver Valley Room", ADV_TYPE_ROOM, 2, 7200, 47.5410, -116.1210);
  contact("Pine Marten", ADV_TYPE_CHAT, 0xFF, 86400);
  contact("Weather Station", ADV_TYPE_SENSOR, 1, 1200, 47.7000, -117.3000);
  channel(0, "Public"); channel(1, "#inw"); channel(2, "#hiking");
  const ConvKey pubc = ConvKey::channel(g_node->channels[0].channel.secret), inw = ConvKey::channel(g_node->channels[1].channel.secret);
  const ConvKey trail = ConvKey::contact(g_node->contacts[3].id.pub_key), ridge = ConvKey::contact(g_node->contacts[4].id.pub_key);
  const ConvKey room = ConvKey::contact(g_node->contacts[6].id.pub_key);
  message(inw, 0, ST_RECV, "Ridge Runner", "Anyone copy from the north side of the lake?", 3100, 2, 22);
  message(inw, HF_OUT, ST_DELIVERED, "Squatch", "Loud and clear from Spokane", 3000);
  message(inw, 0, ST_RECV, "Pine Marten", "Copy. Browne Mtn repeater is back up", 2880, 3, 14);
  message(inw, 0, ST_RECV, "Basecamp", "Nice. Coffee at the trailhead after?", 900, 0xFF, 36);
  history.markRead(inw);
  message(inw, HF_MENTION, ST_RECV, "Ridge Runner", "@[Squatch] count me in", 240, 2, 18);
  message(pubc, 0, ST_RECV, "Silver Valley Room", "Weekly net tonight at 7 on Public", 7000, 2, 8);
  message(pubc, HF_OUT, ST_SENT, "Squatch", "Checking in from the valley", 6800);
  history.markRead(pubc);
  message(room, HF_ROOM, ST_RECV, "Pine Marten", "Room test, one two", 5000, 2, 9);
  history.markRead(room);
  message(trail, 0, ST_RECV, "Trailhead", "At the summit, signal is great up here", 600, 1, 26);
  message(trail, HF_OUT, ST_DELIVERED, "Squatch", "Nice! How many hops to you?", 540);
  message(trail, 0, ST_RECV, "Trailhead", "Just one, straight through Mt Spokane \xF0\x9F\x91\x8D", 500, 1, 26);
  message(trail, HF_OUT, ST_FAILED, "Squatch", "See you at the lodge", 400);
  history.markRead(trail);
  message(ridge, 0, ST_RECV, "Ridge Runner", "Save me a seat", 200, 2, 16);
  answers(g_node->contacts[0].id.pub_key, false);
  radioLog(12, false);
}

#define E1 "\xF0\x9F\x91\x8D"      // thumbs up
#define E2 "\xE2\x9D\xA4\xEF\xB8\x8F"   // heart
#define E3 "\xF0\x9F\x94\xA5"      // fire
static void heavy() {
  strlcpy(g_node->prefs().node_name, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", sizeof(g_node->prefs().node_name));
  // Every name starts with a number, so one can be found by typing it.
  static const char* TAIL[] = {" WWWWWWWWWWWWWWWWWWWWWWWWWWW", " " E1 E3 E1 E3 E1 E3, " Extremely Long Repeater N", " iiiiiiiiiiiiiiiiiiiiiiiiii",
                               " " E2 " Mt Spokane " E2, " \xC3\x85ngstr\xC3\xB6m \xE5\xB1\xB1\xE5\xB1\xB1", "", "NoSpacesInThisNameAtAllHere"};
  for (int i = 0; i < 2000; i++) {
    char n[64];
    snprintf(n, sizeof(n), "%04d%s", i, TAIL[i % 8]);
    n[31] = 0;
    const uint32_t r = mix(i);
    ContactInfo& c = contact(n, (uint8_t)(1 + i % 4), i % 11 == 0 ? 0xFF : (uint8_t)(i % 64), (i % 2) ? r % 86400 : r % 40000000,
                             i % 5 ? 47.66 + ((int)(r % 2000) - 1000) / 1000.0 : 0, i % 5 ? -117.43 + ((int)(r / 2000 % 2000) - 1000) / 1000.0 : 0);
    if (i % 40 == 0) c.flags |= 1;
  }
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
    char n[32];
    snprintf(n, sizeof(n), i % 3 == 0 ? "#%02d-wwwwwwwwwwwwwwwwwwwwwwwwwww" : i % 3 == 1 ? "%02d " E3 E3 E3 E3 E3 E3 : "#%02d", i);
    channel(i, n);
  }
  char wide[160], words[160], emoji[160];
  memset(wide, 'W', 159); wide[159] = 0;
  words[0] = 0; while (strlen(words) < 150) strlcat(words, "On my way up the mountain ", sizeof(words));
  emoji[0] = 0; while (strlen(emoji) < 152) strlcat(emoji, E1 E3, sizeof(emoji));
  const char* T[] = {wide, words, emoji, "ok", "line one\nline two\n\nline four", "https://squatchmesh.com/a/very/long/link/with/no/spaces/in/it/at/all/that/has/to/break/somewhere"};
  for (int i = 0; i < 800; i++) {
    const int ci = (i * 7) % 60;
    const bool chan = i % 3 != 0, out = i % 5 == 2;
    const ConvKey k = chan ? ConvKey::channel(g_node->channels[(i / 3) % 40 < 20 ? 1 : (i / 3) % 40].channel.secret) : ConvKey::contact(g_node->contacts[ci].id.pub_key);
    message(k, (out ? HF_OUT : 0) | (i % 17 == 0 && !out ? HF_MENTION : 0), out ? (uint8_t)(ST_SENDING + i % 4) : ST_RECV,
            out ? g_node->name() : g_node->contacts[(i * 13) % 2000].name, T[i % 6], (800 - i) * 900, (uint8_t)(i % 9), (int8_t)(i % 60 - 30));
  }
  for (int i = 0; i < UiSettings::QUICK_MAX; i++) strlcpy(ui_settings.quick[i], i % 2 ? "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWW" : "I am running late, see you soon", sizeof(ui_settings.quick[i]));
  answers(g_node->contacts[1].id.pub_key, true);
  radioLog(InwNode::PKT_LOG_MAX, true);
}

void fill(Set s) {
  history.clearAll();
  if (s != EMPTY) { regions::add("spokane"); regions::add("us-wa"); }
  if (s == HEAVY) for (int i = 0; i < 20; i++) { char n[32]; snprintf(n, sizeof(n), "%02d-wwwwwwwwwwwwwwwwwwwwwwwwwww", i); regions::add(n); }
  if (s == NORMAL) ordinary();
  else if (s == HEAVY) heavy();
}

void discover(int n) {                       // repeaters answering a "discover"
  for (int i = 0; i < n && i < InwNode::DISCOVER_MAX; i++) {
    DiscoverHit& h = g_node->discovered[i];
    if (i * 3 < g_node->num_contacts && i % 3 != 2) memcpy(h.pub, g_node->contacts[i].id.pub_key, 32);
    else for (int k = 0; k < 32; k++) h.pub[k] = (uint8_t)(mix(500 + i * 40 + k) >> 5);
    h.type = 2; h.theirSnr4 = (int8_t)(40 - i * 5); h.ourSnr4 = (int8_t)(36 - i * 5); h.rssi = (int16_t)(-70 - i * 2); h.at = millis();
  }
  g_node->discoveredCount = n;
}

}  // namespace walkdata
