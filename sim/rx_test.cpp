// Whatever comes over the air: the firmware's own node (src/node.cpp) on MeshCore as the
// firmware builds it, hearing noise, broken packets, and well-made ones with anything at all
// inside - from people we have a key with, in channels we are in, in answer to what we asked.
//   sim/rx_on_laptop.sh [seconds] [seed]
// Or a full list of contacts, and who a message is from (peersRun):
//   sim/rx_on_laptop.sh peers
#include <Arduino.h>
#include <SD.h>
#include <SPIFFS.h>
#include <signal.h>
#include <time.h>
#include <chrono>
#include <thread>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include <deque>
#include <ArduinoJson.h>
#define private public
#define protected public
#define class struct
#include "node.h"
#include "history.h"
#undef class
#undef private
#undef protected
#include "app.h"
#include "dataio.h"
#include "history.h"
#include "regions.h"
#include "settings.h"
#include "logstore.h"
#include "archive.h"
#include <helpers/esp32/SerialBLEInterface.h>

// ---- what the node leans on ----
static uint32_t s_ms = 1000;
uint32_t millis() { return s_ms; }
uint32_t micros() { return s_ms * 1000; }
void delay(uint32_t) {}
void yield() {}
static uint32_t s_seed = 1;
static uint32_t rnd() { s_seed ^= s_seed << 13; s_seed ^= s_seed >> 17; s_seed ^= s_seed << 5; return s_seed; }
static int upto(int n) { return n > 0 ? rnd() % n : 0; }           // 0..n-1
long random(long n) { return n > 0 ? rnd() % n : 0; }
long random(long a, long b) { return a + random(b - a); }
void randomSeed(unsigned long) {}
uint32_t esp_random() { return rnd(); }
size_t strlcpy(char* d, const char* s, size_t n) { const size_t l = strlen(s); if (n) { const size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; } return l; }
size_t strlcat(char* d, const char* s, size_t n) { const size_t l = strnlen(d, n); return l == n ? n + strlen(s) : l + strlcpy(d + l, s, n - l); }
char* strcasestr(const char* h, const char* n) { const size_t k = strlen(n); for (; *h; h++) if (!strncasecmp(h, n, k)) return (char*)h; return k ? nullptr : (char*)h; }
extern "C" int __wrap___ms_vsnprintf(char* b, size_t n, const char* f, va_list ap) { return __mingw_vsnprintf(b, n, f, ap); }
EspClass ESP;
RxBoard board;
static RadioLibWrapper s_radio;
RadioLibWrapper& radio_driver = s_radio;
InwRTCClock rtc_clock;
InwSensors sensors;
bool SerialBLEInterface::phone = false, SerialBLEInterface::tooLong = false;
bool radio_init() { return true; }
mesh::LocalIdentity radio_new_identity() { static StdRNG r; return mesh::LocalIdentity(&r); }
void inwLocShare(double&, double&) {}
double inwLocLat() { return 47.6; }
double inwLocLon() { return -117.4; }
bool inwAutoRetry() { return true; }
bool inwAutoResetPath() { return true; }
bool inwBleWanted() { return true; }

HardwareSerial Serial, Serial1;
SPIFFSFS SPIFFS;
SDFS SD;
SdState g_simSd = SD_NONE;
LogStore logs;
UiSettings ui_settings;
namespace app { uint32_t now() { return rtc_clock.t; } bool timeValid() { return true; } void reboot() {} }
namespace archive { void push(const HistMsg&) {} void forget(const ConvKey&) {} void forgetAll() {} }
uint16_t History::rescue(bool) { return 0; }
void History::noteCleared(const ConvKey*, uint32_t) {}
constexpr uint8_t Route::MAX;
bool inwQueueAppend(const char*, const uint8_t*, size_t) { return true; }
bool inwQueueReplace(const char*, const uint8_t*, size_t) { return true; }
void inwDropPath(const char*) {}
bool inwStoreFlush(uint32_t) { return true; }
void inwRoutineSave(bool) {}
bool inwRoutineSaved() { return true; }
bool inwStoreTidied() { return true; }
bool inwInputPending() { return false; }
bool storeMayHave(const char*) { return false; }
bool storeMissing(const char*) { return true; }
uint8_t* storeSlurp(const char*, size_t&) { return nullptr; }
void markPrefsDirty() {}
void markUiDirty() {}

// ---- the run ----
static int s_bad = 0, s_checks = 0;
static void ok(bool v, const char* what) { s_checks++; printf("%s  %s\n", v ? "pass" : "FAIL", what); s_bad += !v; fflush(stdout); }
static std::string s_now;                 // the packet being heard
static uint32_t s_n = 0;
static const char* s_part = "";
static void where() {
  printf("      in \"%s\", packet %u, %u bytes: ", s_part, (unsigned)s_n, (unsigned)s_now.size());
  for (uint8_t c : s_now) printf("%02x", c);
  printf("\n"); fflush(stdout);
}
extern "C" void rxOver(const char* f, int l, size_t n, size_t d, size_t s) {
  printf("FAIL  %s:%d copies %u bytes, to %d from %d\n", f, l, (unsigned)n, (int)d, (int)s); where(); printf("FAILED\n"); fflush(stdout); _exit(4);
}
static void fell(int sig) { printf("FAIL  it crashed (%s)\n", sig == SIGILL ? "an index past the end" : sig == SIGSEGV ? "memory that isn't there" : "ended itself"); where(); printf("FAILED\n"); fflush(stdout); _exit(5); }

static uint32_t s_events[24];
static void onEvent(NodeEvent e, const void* arg) {           // reads what main.cpp's does
  s_events[(int)e]++;
  volatile size_t n = 0;
  if ((e == NodeEvent::DirectMsg || e == NodeEvent::RoomMsg) && arg) { HistMsg* m = history.last(ConvKey::contact(((const ContactInfo*)arg)->id.pub_key)); if (m) n += strlen(m->text) + strlen(m->sender); }
  if (e == NodeEvent::ChannelMsg && arg) { const int i = *(const int*)arg; ChannelDetails d; if (i >= 0 && g_node->getChannel(i, d)) n += strlen(d.name); }
  if (e == NodeEvent::NewContact && arg) n += strnlen(((const ContactInfo*)arg)->name, 32);
}

struct Peer { mesh::LocalIdentity id; uint8_t secret[32]; };
static std::vector<Peer> s_peers;
static StdRNG s_rng;

static std::string noise(int n) { std::string s; while (n-- > 0) s += (char)rnd(); return s; }
static std::string le32(uint32_t v) { return std::string((const char*)&v, 4); }
// Text as it might come: fine, empty, long, broken UTF-8, format signs, no end to it.
static std::string words(int cap) {
  static const char* W[] = {"hello ", "%s%n%x", "\xF0\x9F\x91\x8D", "\xF0\x9F", "\xC3", "@[", "@[test] ", ": ", "\xE2\x80\xAE", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D ", "squatch:key:", "http://", "\n\n", "\t", "\x01\x02", "\xFF", "#", "squatch:channel:", "0123456789abcdef", "g|", "\x1b[2J"};
  std::string s;
  for (int k = upto(24); k >= 0; k--) s += upto(4) ? std::string(W[upto(21)]) : noise(upto(20));
  if ((int)s.size() > cap) s.resize(cap);
  return s;
}
static std::string packet(int route, int type, const std::string& payload, bool plain = false) {
  std::string s;
  s += (char)(route | (type << 2));
  if (route == 0 || route == 3) s += noise(4);
  int hs = 1 + upto(3), hc = plain || route >= 2 ? 0 : upto(4) ? upto(6) : upto(64);
  while (hs * hc > 64) hc--;
  while (hs * hc + (int)s.size() + 1 + (int)payload.size() > 255 && hc) hc--;
  s += (char)(((hs - 1) << 6) | hc);
  s += noise(hs * hc);
  return s + payload;
}
static std::string sealed(const uint8_t* secret, const std::string& plain) {
  uint8_t out[256];
  const int n = mesh::Utils::encryptThenMAC(secret, out, (const uint8_t*)plain.data(), std::min<int>(plain.size(), 176));
  return std::string((const char*)out, n);
}
static std::string fromPeer(int route, int type, const Peer& p, const std::string& plain) {
  std::string pay; pay += (char)g_node->self_id.pub_key[0]; pay += (char)p.id.pub_key[0];
  return packet(route, type, pay + sealed(p.secret, plain));
}
static std::string inChannel(int route, int type, const mesh::GroupChannel& c, const std::string& plain) {
  return packet(route, type, std::string(1, (char)c.hash[0]) + sealed(c.secret, plain));
}
static std::string advert(const Peer& p, const std::string& app) {
  const std::string ts = le32(rnd());
  std::string msg((const char*)p.id.pub_key, 32); msg += ts + app.substr(0, 32);
  uint8_t sig[64];
  p.id.sign(sig, (const uint8_t*)msg.data(), msg.size());
  return packet(1, PAYLOAD_TYPE_ADVERT, std::string((const char*)p.id.pub_key, 32) + ts + std::string((const char*)sig, 64) + app);
}

// What must hold whatever was heard.
static const char* wrong() {
  if (SerialBLEInterface::tooLong) return "a frame for the phone longer than its buffer";
  if (!s_radio.ok) return "a packet sent longer than the radio takes";
  if (strnlen(g_node->telemetryText, sizeof(g_node->telemetryText)) == sizeof(g_node->telemetryText)) return "readings without an end";
  if (strnlen(g_node->regionsReply.names, sizeof(g_node->regionsReply.names)) == sizeof(g_node->regionsReply.names)) return "regions without an end";
  if (g_node->cliCount > InwNode::CLI_LINES) return "too many lines in the console";
  if (g_node->discoveredCount > InwNode::DISCOVER_MAX || g_node->lastTrace().hops > 16) return "more hops than there is room for";
  if (g_node->getNumContacts() < 0 || g_node->getNumContacts() > MAX_CONTACTS) return "contacts out of count";
  return nullptr;
}
static void hear(const std::string& s) {
  s_now = s; s_n++;
  s_radio.air.push_back(s);
  s_ms += upto(20) ? upto(60) : upto(4000);
  if (!upto(50)) rtc_clock.t += upto(100);
  nodeLoop();
  if (const char* w = wrong()) { printf("FAIL  %s\n", w); where(); printf("FAILED\n"); fflush(stdout); _exit(6); }
}
static std::string dented(std::string s) {                  // a good one with something wrong with it
  for (int k = upto(4); k >= 0 && !s.empty(); k--) switch (upto(4)) {
    case 0: s[upto(s.size())] = (char)rnd(); break;
    case 1: s.resize(upto(s.size() + 1)); break;
    case 2: s += noise(upto(40)); break;
    case 3: s[upto(std::min<int>(s.size(), 6))] = (char)rnd(); break;
  }
  if (s.size() > 255) s.resize(255);
  return s;
}
// Something asked, by us or by the phone, so that the next answer is one to a question.
static uint32_t asked() {
  const uint8_t* pub = s_peers[upto(s_peers.size())].id.pub_key;
  InwNode& n = *g_node;
  switch (upto(12)) {
    case 0: n.login(pub, "password"); return 0;
    case 1: n.requestStatus(pub); return n._statusTag;
    case 2: n.requestTelemetry(pub); return n._telemTag;
    case 3: n.requestRegions(pub); return n._regionsTag;
    case 4: n.trace(pub); return n._traceTag;
    case 5: n.discover(); return n._discoverTag;
    case 6: memcpy(&n.pending_login, pub, 4); return 0;
    case 7: memcpy(&n.pending_status, pub, 4); return 0;
    case 8: return n.pending_telemetry = rnd() | 1;
    case 9: return n.pending_req = rnd() | 1;
    case 10: return n.pending_discovery = rnd() | 1;
    default: { const uint32_t id = history.add(ConvKey::contact(pub), HF_OUT, ST_SENDING, "me", "hi", rtc_clock.t); n.sendDM(pub, words(150).c_str(), id);
               for (auto& p : n._pending) if (p.used && p.histId == id) return p.acks[p.attempt & 3]; return 0; }
  }
}
static std::string anyPacket() {
  const Peer& p = s_peers[upto(s_peers.size())];
  const int route = upto(4);
  uint32_t tag = upto(3) ? asked() : 0;
  if (!upto(8)) tag = rnd();
  switch (upto(13)) {
    case 0: return noise(upto(256));
    case 1: return packet(route, upto(16), noise(upto(185)));
    case 2: { char fl = (char)(upto(4) ? (upto(3) << 2) | upto(4) : rnd()); return fromPeer(route, PAYLOAD_TYPE_TXT_MSG, p, le32(rnd()) + fl + words(171)); }
    case 3: return fromPeer(route, PAYLOAD_TYPE_RESPONSE, p, (tag ? le32(tag) : noise(upto(5))) + (upto(3) ? noise(upto(173)) : std::string(upto(173), (char)upto(140))));
    case 4: return fromPeer(route, PAYLOAD_TYPE_REQ, p, le32(rnd()) + (char)upto(8) + noise(upto(172)));
    case 5: {                                                 // a path back, with something in it
      std::string b; const int c = upto(3) ? upto(64) : upto(256); b += (char)c;
      if (upto(3)) b += noise((c & 63) * ((c >> 6) + 1));
      static const char T[] = {PAYLOAD_TYPE_ACK, PAYLOAD_TYPE_RESPONSE, 0, PAYLOAD_TYPE_PATH};
      b += T[upto(4)];
      return fromPeer(route, PAYLOAD_TYPE_PATH, p, b + (tag ? le32(tag) : noise(upto(5))) + noise(upto(140)));
    }
    case 6: case 7: { ChannelDetails d; g_node->getChannel(upto(3), d);
      const int t = upto(3) ? PAYLOAD_TYPE_GRP_TXT : PAYLOAD_TYPE_GRP_DATA;
      return inChannel(route, t, d.channel, le32(rnd()) + (char)(upto(5) ? 0 : rnd()) + words(171)); }
    case 8: { std::string app; app += (char)(upto(4) ? 0x90 | upto(5) : rnd()); if (upto(2)) app += noise(8); if (!upto(3)) { app[0] |= 0x20; app += noise(2); } app += words(40); return advert(p, app.substr(0, upto(4) ? 32 : 60)); }
    case 9: if (upto(2)) {                                    // one that has been all the way round
        const int n = upto(24);
        g_node->trace(p.id.pub_key);
        return std::string(1, (char)(2 | (PAYLOAD_TYPE_TRACE << 2))) + (char)n + noise(n) + le32(g_node->_traceTag) + le32(0) + '\0' + noise(n);
      }
      return packet(upto(2) + 1, PAYLOAD_TYPE_TRACE, le32(tag ? tag : rnd()) + le32(0) + (char)upto(5) + noise(upto(176)), true);
    case 10: { std::string b; b += (char)(0x90 | upto(16)); b += (char)rnd(); return packet(2, PAYLOAD_TYPE_CONTROL, b + le32(tag ? tag : rnd()) + noise(upto(60)), true); }
    case 11: return packet(route, PAYLOAD_TYPE_ACK, le32(tag ? tag : rnd()) + noise(upto(6)));
    default: return packet(route, upto(2) ? PAYLOAD_TYPE_MULTIPART : PAYLOAD_TYPE_RAW_CUSTOM, std::string(1, (char)(PAYLOAD_TYPE_ACK | (upto(16) << 4))) + le32(tag) + noise(upto(170)));
  }
}

// ---- 2000 contacts, many with a sender's first byte, and the sender last in the table ----
// How often a shared secret was worked out, by the loop and by the task on the other core,
// and how long: some 20 ms each on the chip, which the loop hasn't got.
static int s_exLoop = 0, s_exTask = 0;
static double s_exUs = 0;
static double nowUs() { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
extern "C" void __real_ed25519_key_exchange(unsigned char* s, const unsigned char* pub, const unsigned char* prv);
extern "C" void __wrap_ed25519_key_exchange(unsigned char* s, const unsigned char* pub, const unsigned char* prv) {
  const double t = nowUs();
  __real_ed25519_key_exchange(s, pub, prv);
  if (simTask().on) { s_exTask++; s_exUs += nowUs() - t; } else s_exLoop++;
}
struct Cost { int loop = 0, task = 0; double us = 0; };
static Cost s_most;                                           // the dearest packet
static Cost heard(const std::string& s, int loops = 1) {
  Cost c; const int l0 = s_exLoop, t0 = s_exTask;
  for (int i = 0; i < loops; i++) {
    const double at = nowUs(), ex = s_exUs;
    if (!i) hear(s); else { s_ms += 5; nodeLoop(); }
    c.us = std::max(c.us, nowUs() - at - (s_exUs - ex));       // the task's work is not the loop's
  }
  c.loop = s_exLoop - l0; c.task = s_exTask - t0;
  s_most.loop = std::max(s_most.loop, c.loop); s_most.task = std::max(s_most.task, c.task); s_most.us = std::max(s_most.us, c.us);
  return c;
}
static Peer peerWith(int byte) {
  Peer p;
  do p.id = mesh::LocalIdentity(&s_rng); while (p.id.pub_key[0] != byte);
  p.id.calcSharedSecret(p.secret, g_node->self_id);
  return p;
}
static void know(const uint8_t* pub, const char* name, uint32_t lastmod, uint8_t flags = 0) {
  ContactInfo c; memset(&c, 0, sizeof(c));
  memcpy(c.id.pub_key, pub, 32); c.type = ADV_TYPE_CHAT; c.out_path_len = OUT_PATH_UNKNOWN; c.lastmod = lastmod; c.flags = flags;
  strncpy(c.name, name, sizeof(c.name) - 1);
  g_node->addContact(c);
}
static bool said(const Peer& p, const char* text) { HistMsg* m = history.last(ConvKey::contact(p.id.pub_key)); return m && !strcmp(m->text, text); }
static std::string dm(const Peer& p, const char* text) { return fromPeer(1, PAYLOAD_TYPE_TXT_MSG, p, le32(++rtc_clock.t) + '\0' + text); }
static void startAgain() {                                    // no secret is known after a start
  for (int i = 0; i < g_node->num_contacts; i++) g_node->contacts[i].shared_secret_valid = false;
}
static void nobodyElse() { g_node->resetContacts(); }

static void peersRun() {
  s_part = "2000 contacts";
  nobodyElse();
  const int self0 = g_node->self_id.pub_key[0], B = self0 == 0x42 ? 0x43 : 0x42;
  const Peer last = peerWith(B);
  // 1999 others, 20 of them with his byte (as many as come by chance with 2000), all older.
  for (int i = 0; i < 1999; i++) {
    uint8_t k[32]; for (uint8_t& b : k) b = (uint8_t)rnd();
    if (k[0] == B || !k[0]) k[0] = B + 1;
    if (i % 95 == 5 && i / 95 < 20) k[0] = B;
    char n[16]; snprintf(n, sizeof(n), "node %d", i);
    know(k, n, 1000 + i);
  }
  know(last.id.pub_key, "last", 900);                          // and heard longest ago: the last to be tried
  int same = 0; for (int i = 0; i < g_node->num_contacts; i++) same += g_node->contacts[i].id.pub_key[0] == B;
  ok(g_node->getNumContacts() == 2000 && same == 21, "2000 contacts, 21 with the sender's byte, the sender last in the table");

  Cost c = heard(dm(last, "from the last one"), 3);
  ok(said(last, "from the last one"), "his message arrives");
  printf("      secrets worked out: %d on the loop, %d by the task; %.0f us of the loop here\n", c.loop, c.task, c.us);
  ok(c.loop == 0, "and the loop worked out no secret for it");
  c = heard(dm(last, "a second one"), 3);
  printf("      the next: %.0f us\n", c.us);
  ok(said(last, "a second one") && !c.loop && !c.task, "his next one arrives, with nothing left to work out");

  // Our message to him, and the receipt in a path back, as it comes for a flooded one.
  const uint32_t id = history.add(ConvKey::contact(last.id.pub_key), HF_OUT, ST_SENDING, "me", "hello there", rtc_clock.t);
  g_node->sendDM(last.id.pub_key, "hello there", id);
  for (int i = 0; i < 5; i++) { s_ms += 50; nodeLoop(); }
  uint32_t ack = 0; for (auto& p : g_node->_pending) if (p.used && p.histId == id) ack = p.acks[p.attempt & 3];
  startAgain();
  heard(fromPeer(1, PAYLOAD_TYPE_PATH, last, std::string("\x02\xAA\xBB", 3) + (char)PAYLOAD_TYPE_ACK + le32(ack)), 3);
  ContactInfo* ci = g_node->contact(last.id.pub_key);
  ok(ack && ci && ci->out_path_len == 2 && ci->out_path[0] == 0xAA && ci->out_path[1] == 0xBB, "the path to him arrives");
  HistMsg* m = history.last(ConvKey::contact(last.id.pub_key));
  ok(m && m->status == ST_DELIVERED, "and the receipt in it: delivered");

  // A message for us that nobody here sent, right after a start: every one of the 21 is tried.
  startAgain();
  std::string junk; junk += (char)self0; junk += (char)B; junk += noise(178);
  c = heard(packet(1, PAYLOAD_TYPE_TXT_MSG, junk), 4);
  printf("      a message nobody can read: %d worked out on the loop, %d by the task; %.0f us of the loop here\n", c.loop, c.task, c.us);
  ok(!c.loop && c.task == 21, "one nobody can read costs the loop no secret");
  junk[5]++;
  c = heard(packet(1, PAYLOAD_TYPE_TXT_MSG, junk), 4);
  printf("      once all are known: %.0f us\n", c.us);
  ok(!c.loop && !c.task, "and the next one none at all");

  // While the task is at it: more come, a contact goes, and there are more than may wait.
  s_part = "more at once";
  for (int i = 0; i < 400; i++) { s_ms += 500; nodeLoop(); }
  const int idle = g_node->_mgr->getFreeCount();
  startAgain();
  simTask().later = true;
  Peer more[8];
  for (int i = 0; i < 8; i++) { more[i] = peerWith(B); if (i < 7) { ContactInfo* old = g_node->contact(g_node->contacts[8 + i * 7].id.pub_key); g_node->removeContact(*old); } else { ContactInfo* old = g_node->contact(g_node->contacts[300].id.pub_key); g_node->removeContact(*old); } char n[16]; snprintf(n, sizeof(n), "more %d", i); know(more[i].id.pub_key, n, 5000 + i); }
  const int l0 = s_exLoop;
  for (int i = 0; i < 8; i++) { char t[24]; snprintf(t, sizeof(t), "words of %d", i); hear(dm(more[i], t)); }
  int early = 0; for (int i = 0; i < 8; i++) { char t[24]; snprintf(t, sizeof(t), "words of %d", i); early += said(more[i], t); }
  printf("      8 messages before the first is worked out: 5 wait, %d done on the loop (%d secrets)\n", early, s_exLoop - l0);
  { ContactInfo* gone = g_node->contact(more[2].id.pub_key); g_node->removeContact(*gone); }
  simTask().later = false; xTaskNotifyGive(nullptr);
  for (int i = 0; i < 12; i++) { s_ms += 50; nodeLoop(); }
  int all = 0; for (int i = 0; i < 8; i++) { char t[24]; snprintf(t, sizeof(t), "words of %d", i); if (i != 2) all += said(more[i], t); }
  ok(all == 7, "all of them arrive, each from the one who wrote it");
  ok(!said(more[2], "words of 2"), "but for one taken off the list meanwhile");
  for (int i = 0; i < 400; i++) { s_ms += 500; nodeLoop(); }
  ok(g_node->_mgr->getFreeCount() == idle, "and all the packets are free again");

  // We become someone else (a key brought in by the phone) while it is at it.
  startAgain();
  simTask().later = true;
  hear(dm(last, "to who we were"));
  const mesh::LocalIdentity was = g_node->self_id;
  g_node->self_id = mesh::LocalIdentity(&s_rng);
  simTask().later = false; xTaskNotifyGive(nullptr);
  for (int i = 0; i < 6; i++) { s_ms += 50; nodeLoop(); }
  uint8_t want[32]; g_node->self_id.calcSharedSecret(want, last.id.pub_key);
  ok(!memcmp(g_node->contact(last.id.pub_key)->getSharedSecret(g_node->self_id), want, 32), "a key changed meanwhile: no secret of the old one is kept");
  g_node->self_id = was; startAgain();

  // Everyone with the same byte, and people whose keys begin with the same four.
  s_part = "one byte";
  nobodyElse();
  for (int i = 0; i < 300; i++) { uint8_t k[32]; for (uint8_t& b : k) b = (uint8_t)rnd(); k[0] = B; char n[16]; snprintf(n, sizeof(n), "node %d", i); know(k, n, 1000 + i); }
  know(last.id.pub_key, "last", 2000);
  c = heard(dm(last, "one of 301"), 3);
  printf("      301 with one byte: %d worked out on the loop, %d by the task; %.0f us of the loop here\n", c.loop, c.task, c.us);
  ok(said(last, "one of 301"), "301 contacts with one byte: a recently added one is still heard");
  uint8_t twin[32]; memcpy(twin, last.id.pub_key, 32); twin[5] ^= 1; know(twin, "twin", 3000);
  startAgain();
  heard(dm(last, "not his twin"), 3);
  ok(said(last, "not his twin") && !history.last(ConvKey::contact(twin)), "two keys with the same first five bytes: the right one of the two");

  // The clock was a year ahead and is put right (src/clockback.h).
  s_part = "clock";
  nobodyElse();
  {
    const uint32_t right = 1766000000, ahead = right + 365 * 86400;
    uint8_t k[4][32]; const uint32_t at[4] = {right - 5000, ahead - 7200, ahead - 30, ahead + 900000};
    for (int i = 0; i < 4; i++) { for (uint8_t& b : k[i]) b = (uint8_t)rnd(); char n[16]; snprintf(n, sizeof(n), "clock %d", i); know(k[i], n, at[i]); }
    g_node->clockWentBack(ahead, right);
    auto heardAt = [&](int i) { return g_node->contact(k[i])->lastmod; };
    ok(heardAt(0) == right - 5000, "clock put back a year: one heard before it was wrong stays as it was");
    ok(heardAt(1) == right - 7200 && heardAt(2) == right - 30, "heard two hours and half a minute ago: still are");
    ok(heardAt(3) == right, "later than the clock ever was (from another device's list): now");
    rtc_clock.t = 1715770350; g_node->bootstrapRTCfromContacts();
    ok(rtc_clock.t <= right + 1, "a start without a clock takes up near the right time, not next year");
    g_node->clockWentBack(right, right - 100);
    ok(heardAt(0) == right - 5000, "and a small step leaves the rest alone");
  }

  // The eight slots for strangers have keys of zeroes, and so a secret anyone knows.
  s_part = "zero";
  nobodyElse();
  const Peer zero = peerWith(0);
  know(zero.id.pub_key, "zero", 1000);
  heard(dm(zero, "my key starts with 0"), 3);
  ok(said(zero, "my key starts with 0"), "one whose key starts with 0 is heard");
  Peer none; memset(&none.id.pub_key, 0, 32);
  g_node->self_id.calcSharedSecret(none.secret, none.id.pub_key);
  const uint32_t dms = s_events[(int)NodeEvent::DirectMsg];
  heard(dm(none, "from nobody"), 3);
  ok(s_events[(int)NodeEvent::DirectMsg] == dms, "and nobody can write with a key of zeroes");
  printf("      the dearest packet: %d secrets on the loop, %d by the task, %.0f us of the loop here\n", s_most.loop, s_most.task, s_most.us);
  double t = nowUs(); for (int i = 0; i < 50; i++) { uint8_t s[32]; g_node->self_id.calcSharedSecret(s, last.id.pub_key); }
  printf("      one secret takes %.0f us here\n", (nowUs() - t) / 50);
}

int main(int argc, char** argv) {
  const bool peers = argc > 1 && !strcmp(argv[1], "peers");
  const int secs = std::min(argc > 1 ? atoi(argv[1]) : 60, 150);
  const uint32_t seed = argc > 2 ? strtoul(argv[2], nullptr, 0) : 1;
  s_seed = seed ? seed : 1;
  for (int g : {SIGILL, SIGSEGV, SIGABRT, SIGFPE}) signal(g, fell);
  std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(3)); printf("FAIL  three minutes are up\n"); where(); printf("FAILED\n"); fflush(stdout); _exit(3); }).detach();
  history.begin();
  if (!nodeBegin()) { printf("FAIL  the node didn't start\n"); return 1; }
  g_node->onEvent = onEvent;
  strcpy(g_node->prefs().node_name, "test");
  static const uint8_t KIND[] = {ADV_TYPE_CHAT, ADV_TYPE_REPEATER, ADV_TYPE_ROOM, ADV_TYPE_SENSOR, ADV_TYPE_CHAT, ADV_TYPE_REPEATER};
  for (int i = 0; i < 12; i++) {
    Peer p; p.id = mesh::LocalIdentity(&s_rng);
    p.id.calcSharedSecret(p.secret, g_node->self_id);
    if (i < 6) {
      ContactInfo c; memset(&c, 0, sizeof(c));
      c.id = p.id; c.type = KIND[i]; c.out_path_len = i & 1 ? 0 : OUT_PATH_UNKNOWN; snprintf(c.name, sizeof(c.name), "peer %d", i); c.flags = i == 4 ? 0xFF : 0;
      g_node->addContact(c);
    }
    s_peers.push_back(p);
  }
  const uint8_t K1[16] = {1, 2, 3}, K2[16] = {9, 9};
  g_node->addChannelNamed("#one", K1); g_node->addChannelNamed("#two", K2);
  for (int i = 0; i < 40; i++) { s_ms += 1000; nodeLoop(); }
  if (peers) {
    peersRun();
    printf("%s: %d checks, %d failed\n", s_bad ? "FAILED" : "ALL PASS", s_checks, s_bad);
    fflush(stdout);
    _exit(s_bad ? 1 : 0);
  }

  const int idle = g_node->_mgr->getFreeCount();

  // First that this test reaches what it should: good packets arrive as themselves.
  s_part = "good packets";
  hear(fromPeer(1, PAYLOAD_TYPE_TXT_MSG, s_peers[0], le32(rtc_clock.t) + '\0' + "are you there"));
  HistMsg* m = history.last(ConvKey::contact(s_peers[0].id.pub_key));
  ok(m && !strcmp(m->text, "are you there"), "a direct message arrives");
  ChannelDetails d; g_node->getChannel(1, d);
  hear(inChannel(1, PAYLOAD_TYPE_GRP_TXT, d.channel, le32(rtc_clock.t) + '\0' + "Anna: hi all"));
  m = history.last(ConvKey::channel(d.channel.secret));
  ok(m && !strcmp(m->text, "hi all") && !strcmp(m->sender, "Anna"), "a channel message arrives");
  g_node->requestStatus(s_peers[1].id.pub_key);
  hear(fromPeer(1, PAYLOAD_TYPE_RESPONSE, s_peers[1], le32(g_node->_statusTag) + std::string("\xA0\x0F", 2) + noise(50)));
  ok(g_node->lastStatus().valid && g_node->lastStatus().battMv == 4000, "a repeater's status arrives");
  const int had = g_node->getNumContacts();
  hear(advert(s_peers[7], std::string("\x81", 1) + "Ridge")); for (int i = 0; i < 5; i++) { s_ms += 50; nodeLoop(); }
  ok(s_events[(int)NodeEvent::NewContact] == 1, "and is told of, once");
  hear(advert(s_peers[7], std::string("\x81", 1) + "Ridge")); for (int i = 0; i < 5; i++) { s_ms += 50; nodeLoop(); }
  ok(g_node->getNumContacts() == had + 1 && s_events[(int)NodeEvent::NewContact] == 1, "an advert makes a contact, its signature checked by the other task");

  // Cases that once went wrong.
  s_part = "kept cases";
  SerialBLEInterface::phone = true;
  memcpy(&g_node->pending_status, s_peers[1].id.pub_key, 4);
  g_node->_statusTag = 0;
  hear(fromPeer(1, PAYLOAD_TYPE_RESPONSE, s_peers[1], noise(176)));
  g_node->pending_req = 0x12345678;
  hear(fromPeer(1, PAYLOAD_TYPE_RESPONSE, s_peers[1], le32(0x12345678) + noise(172)));
  memcpy(&g_node->pending_status, s_peers[1].id.pub_key, 4);
  hear(fromPeer(1, PAYLOAD_TYPE_PATH, s_peers[1], std::string("\x20", 1) + noise(15)));       // 32 hops told of, 15 there
  for (int c = 60; c < 64; c++) for (int t = 0; t < 16; t++) hear(fromPeer(1, PAYLOAD_TYPE_PATH, s_peers[1], std::string(1, (char)c) + noise(t)));
  for (int c = 0; c < 64; c++) for (int t = 0; t < 10; t++) hear(std::string("\x26", 1) + (char)c + noise(c) + noise(t));          // a trace cut short
  ok(true, "answers as long as they come, paths longer than their packet, traces without a beginning");

  s_part = "anything";
  const time_t t0 = time(nullptr);
  while (time(nullptr) - t0 < secs) {
    SerialBLEInterface::phone = (s_n / 500) & 1;
    if (!(s_n % 5000)) { g_node->app_target_ver = upto(12); g_node->prefs().manual_add_contacts = !upto(4); }
    std::string s = anyPacket();
    hear(upto(5) ? s : dented(s));
    if (!upto(400)) hear(s_now);                               // the same again
    if (s_n % 20000 == 0) for (const Peer& p : s_peers) for (int i = 0; i < 3; i++) { ContactInfo* c = g_node->contact(p.id.pub_key); if (c && c->type != ADV_TYPE_CHAT) c->type = KIND[upto(6)]; }
  }
  printf("      %u packets, seed %u; events:", (unsigned)s_n, (unsigned)seed);
  for (uint32_t e : s_events) printf(" %u", (unsigned)e);
  printf("\n");
  ok(true, "any packet at all: nothing falls over");
  int unended = 0, broken = 0;
  for (int i = 0; i < history.size(); i++) { const HistMsg& h = *history.at(i); if (strnlen(h.text, sizeof(h.text)) == sizeof(h.text) || strnlen(h.sender, sizeof(h.sender)) == sizeof(h.sender)) unended++; }
  ContactInfo c; ContactsIterator it = g_node->startContactsIterator();
  while (it.hasNext(g_node, c)) { if (strnlen(c.name, sizeof(c.name)) == sizeof(c.name)) broken++; if (c.out_path_len != OUT_PATH_UNKNOWN && !mesh::Packet::isValidPathLen(c.out_path_len)) broken++; }
  ok(!unended, "every message kept has an end");
  ok(!broken, "every contact has a name and a path that can be used");
  bool all = true;
  for (int e : {(int)NodeEvent::DirectMsg, (int)NodeEvent::ChannelMsg, (int)NodeEvent::RoomMsg, (int)NodeEvent::NewContact, (int)NodeEvent::Delivered, (int)NodeEvent::LoginOk, (int)NodeEvent::LoginFail, (int)NodeEvent::Status, (int)NodeEvent::Telemetry, (int)NodeEvent::Trace, (int)NodeEvent::Discover, (int)NodeEvent::CliReply, (int)NodeEvent::Regions}) if (!s_events[e]) { all = false; printf("      never: event %d\n", e); }
  ok(all, "and every kind of answer was among them");
  // Everything let go again: a packet kept for good is one fewer to hear with.
  s_part = "quiet after it";
  s_now.clear();
  for (int i = 0; i < 4000; i++) { s_ms += 500; nodeLoop(); }
  printf("      %d of %d packets free\n", g_node->_mgr->getFreeCount(), idle);
  ok(g_node->_mgr->getFreeCount() == idle, "all the packets are free again");
  printf("%s: %d checks, %d failed\n", s_bad ? "FAILED" : "ALL PASS", s_checks, s_bad);
  fflush(stdout);
  _exit(s_bad ? 1 : 0);
}
