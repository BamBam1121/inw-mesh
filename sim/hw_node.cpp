// The simulated device's start-up and its mesh node's files, for the storage tests.
// The storage code itself is the firmware's (dataio, settings, history, regions,
// archive); here is only what stands between: MeshCore's store formats, the background
// writer without its task, and main.cpp's setup() order. build.py warns if that order changes in main.cpp.
#include <Arduino.h>
#include <SPIFFS.h>
#include <SD.h>
#include <Preferences.h>
#include <helpers/IdentityStore.h>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include "sim.h"
#include "app.h"
#include "node.h"
#include "dataio.h"
#include "history.h"
#include "regions.h"
#include "settings.h"
#include "logstore.h"
#include "hw.h"
#include "hw_host.h"
#include "hw_node.h"

extern LogStore logs;
SimClock rtc_clock;
uint32_t SimClock::getCurrentTime() { return app::now(); }
void storeListingOver();     // dataio.cpp
// A copy calls inwProgress for each block: a block takes a while, when a test wants it to.
void (*hwnode::onNode)() = nullptr;
bool hwnode::dark = true;
namespace sim { void advance(uint32_t ms); }
void inwProgress(const char*, uint32_t, uint32_t) { if (hwnode::onNode) sim::advance(16); }
bool inwCanSaveNow() { return hwnode::dark; }
bool sdCardInSlot() { return false; }   // main.cpp: the slot's switch and power
void sdPowerCycle() {}
void nodeLoop() { if (hwnode::onNode) hwnode::onNode(); }

// ---- the background writer ----------------------------------------------------------------
// The firmware's own (src/store_writer.h) on the simulated store. Its task is a call: what
// may be written now is written before the caller goes on, unless a test says to wait.
#define FILESYSTEM fs::FS
static bool inwStoreStep();
void inwStoreTick();
static bool s_drop();
bool hwnode::writeAtOnce = true;
static bool simStoreGo() {
  if (!hw::active()) return s_drop();
  bool any = false;
  static bool in = false;
  if (in) return false;
  in = true;
  while (inwStoreStep()) any = true;
  in = false;
  inwStoreTick();
  return any;
}
static int simStoreTask(TaskHandle_t* h) { *h = (TaskHandle_t)1; return pdPASS; }
extern "C" int inwTidyBlock(void) { return 0; }
struct SimOut { File f; std::string path; size_t want = 0; };
static SimOut s_out[2];
static int inwOpen(const char* path, int flags) {
  int i = s_out[0].f ? 1 : 0;
  SimOut& o = s_out[i];
  o.f = SPIFFS.open(path, flags & O_APPEND ? "a" : "w", true);
  if (!o.f) return -1;
  o.path = path; o.want = o.f.size();
  return i;
}
static bool inwWrite(int fd, const uint8_t* p, size_t n) { s_out[fd].want += n; return s_out[fd].f.write(p, n) == n; }
static long inwSize(const char* path) { if (!SPIFFS.exists(path)) return -1; File f = SPIFFS.open(path); return f ? (long)f.size() : -1; }
static bool inwClose(int fd) { s_out[fd].f.close(); s_out[fd].f = File(); return inwSize(s_out[fd].path.c_str()) == (long)s_out[fd].want; }    // as ::close says it
static bool inwRemove(const char* path) { return SPIFFS.remove(path); }
static bool inwRename(const char* a, const char* b) { return SPIFFS.rename(a, b); }
#define xTaskCreatePinnedToCore(fn, name, stack, arg, prio, h, core) simStoreTask(h)
#undef ulTaskNotifyTake
#define ulTaskNotifyTake(a, b) 0
#define xTaskNotifyGive(t) (hwnode::writeAtOnce ? simStoreGo() : false)
#define xTaskGetCurrentTaskHandle() ((TaskHandle_t)1)
#include "store_writer.h"
static bool s_drop() {                 // no store behind it (the screen modes): taken, and forgotten
  for (auto& q : inw_q) { free(q.buf); q = InwJob{}; }
  inw_app_len = 0;
  return false;
}
bool hwnode::writerTurn() { return simStoreGo(); }
int hwnode::writesWaiting() { int n = inw_app_len ? 1 : 0; for (auto& q : inw_q) n += q.buf != nullptr; return n; }

// ---- the node's files (MeshCore's DataStore formats) ----------------------------------------
void InwNode::saveContactsNow() {
  if (!hw::active()) return;
  InwBufFile b("/contacts3");
  auto put = [&b](const void* p, size_t n) { b.write((const uint8_t*)p, n); };
  const uint8_t unused = 0;
  for (int i = 0; i < num_contacts; i++) {
    const ContactInfo& c = contacts[i];
    put(c.id.pub_key, 32); put(c.name, 32); put(&c.type, 1); put(&c.flags, 1); put(&unused, 1);
    put(&c.sync_since, 4); put(&c.out_path_len, 1); put(&c.last_advert_timestamp, 4); put(c.out_path, 64);
    put(&c.lastmod, 4); put(&c.gps_lat, 4); put(&c.gps_lon, 4);
  }
  b.submit(true);
}
// Every slot, the empty ones too, as MeshCore writes it.
void InwNode::saveChannelsNow() {
  if (!hw::active()) return;
  std::vector<uint8_t> b;
  for (const ChannelDetails& c : channels) {
    b.insert(b.end(), 4, 0);
    b.insert(b.end(), (const uint8_t*)c.name, (const uint8_t*)c.name + 32);
    b.insert(b.end(), c.channel.secret, c.channel.secret + 32);
  }
  inwQueueReplace("/channels2", b.data(), b.size());
}
// Not MeshCore's JSON: nothing outside the node looks inside this file.
void InwNode::savePrefsNow() {
  if (!hw::active()) return;
  char b[128];
  const int n = snprintf(b, sizeof(b), "{\"sim_freq\":%.3f,\"sim_name\":\"%s\"}", _prefs.freq, _prefs.node_name);
  inwQueueReplace("/prefs.json", (const uint8_t*)b, n);
}
bool g_simChannels = false;            // the paste mode: they are really added
bool InwNode::addChannelNamed(const char* name, const uint8_t* secret16) {
  if (!hw::active() && !g_simChannels) return true;
  for (ChannelDetails& c : channels) {
    if (c.name[0]) { if (!memcmp(c.channel.secret, secret16, 16)) return false; continue; }
    memset(&c, 0, sizeof(c));
    strlcpy(c.name, name, sizeof(c.name));
    memcpy(c.channel.secret, secret16, 16);
    saveChannelsNow();
    return true;
  }
  return false;
}

static void nodeStart() {
  InwNode& n = *g_node;
  n.num_contacts = 0;
  memset(n.channels, 0, sizeof(n.channels));
  IdentityStore store(SPIFFS, "/identity");
  if (!store.load("_main", n.self_id)) {
    for (auto& b : n.self_id.prv_key) b = (uint8_t)host::trueRandom();
    for (auto& b : n.self_id.pub_key) b = (uint8_t)host::trueRandom();
    n.self_id.pub_key[0] = 0x42;
    store.save("_main", n.self_id);
    Serial.println("[node] no key: a new one made");
  }
  char hex[10];
  mesh::Utils::toHex(hex, n.self_id.pub_key, 4);
  strlcpy(n._prefs.node_name, hex, sizeof(n._prefs.node_name));
  if (File f = SPIFFS.open("/prefs.json")) {
    const String s = f.readStringUntil('\0');
    const char* p = strstr(s.c_str(), "\"sim_name\":\"");
    if (p) { strlcpy(n._prefs.node_name, p + 12, sizeof(n._prefs.node_name)); if (char* q = strchr(n._prefs.node_name, '"')) *q = 0; }
  }
  if (File f = SPIFFS.open("/contacts3")) {
    uint8_t r[152];
    while (n.num_contacts < 64 && f.read(r, 152) == 152) {
      ContactInfo& c = n.contacts[n.num_contacts++];
      memset(&c, 0, sizeof(c));
      memcpy(c.id.pub_key, r, 32); memcpy(c.name, r + 32, 32); c.type = r[64]; c.flags = r[65];
      memcpy(&c.sync_since, r + 67, 4); c.out_path_len = r[71]; memcpy(&c.last_advert_timestamp, r + 72, 4);
      memcpy(c.out_path, r + 76, 64); memcpy(&c.lastmod, r + 140, 4); memcpy(&c.gps_lat, r + 144, 4); memcpy(&c.gps_lon, r + 148, 4);
    }
  }
  static const uint8_t PUBLIC[16] = {0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a, 0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72};
  strlcpy(n.channels[0].name, "Public", 32);
  memcpy(n.channels[0].channel.secret, PUBLIC, 16);
  if (File f = SPIFFS.open("/channels2")) {
    uint8_t r[68];
    for (int i = 0; i < MAX_GROUP_CHANNELS && f.read(r, 68) == 68; i++) {
      memcpy(n.channels[i].name, r + 4, 32);
      memcpy(n.channels[i].channel.secret, r + 36, 32);
    }
  }
}

// main.cpp's setup(), its storage steps in its order.
void hwnode::boot() {
  ui_settings.load();
  if (!SPIFFS.begin(false) && !SPIFFS.begin(true)) Serial.println("[boot] storage FAILED");
  const bool sdOk = sdMount();
  if (!ui_settings.cameFromNvs()) {
    const char* from = ui_settings.restoreIfWiped(sdOk);
    Serial.printf("[boot] settings %s\n", from ? from : "defaults (no copy to restore)");
  }
  if (const uint8_t wipe = wipePending()) {
    wipeNow(wipe, nullptr);
    Serial.println("[wipe] done, restarting");
    hw::restart();
  }
  char report[96];
  importBeforeNode(report, sizeof(report));
  Serial.printf("[boot] restore: %s\n", report);
  history.begin();
  regions::begin();
  nodeStart();
  storeListingOver();
  keepEssentials();
  importPrefsAfterNode(report, sizeof(report));
  Serial.printf("[boot] import: %s\n", report);
}

void app::rebootDiscard() {
  if (!hw::active()) return;
  inwStoreFlush(10000);
  ui_settings.save();
  hw::restart();
}
void app::reboot() {
  if (!hw::active()) return;
  g_node->saveContactsNow();
  g_node->savePrefsNow();
  ui_settings.save();
  hw::restart();
}

