// Problem reports (bugreport.h).
#include "bugreport.h"
#include <SPIFFS.h>
#include "tls_client.h"   // WiFiClientSecure without its stray close(0)
#include <HTTPClient.h>
#include <esp_ota_ops.h>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_core_dump.h>
#include <esp_random.h>
#include "crashnote.h"
#include "logstore.h"
#include "app.h"
#include "settings.h"      // the theme: it says which start-up tune played
#include "netwifi.h"
#include "ota.h"           // ota::checking()
#include "backlight.h"     // dimmer.idleFor(): send in a gap, not mid-scroll
#include "node.h"          // bleConnected()
#include "board_pins.h"    // REPORT_BOARD

#ifndef REPORT_BOARD
#define REPORT_BOARD "t-lora-pager"
#endif

extern LogStore logs;

namespace report {

static const char* URL = "https://squatchmesh.com/api/help/report";
static const char* COUNT_URL = "https://squatchmesh.com/api/help/count";
static const char* DIR = "/rpt";
static constexpr uint8_t MAX_WAITING = 4;
static constexpr uint8_t MAX_PER_BOOT = 6;          // a crash loop can't flood the inbox
static constexpr uint8_t ERRORS_PER_BOOT = 2;       // LOG_ERROR lines that file a report

// ---- the last run's log, kept through a crash --------------------------------------------
// RTC memory that a restart (but not a power cut) leaves alone. Every log line is
// copied here as it's written, so after a crash the lines leading up to it survive.
static constexpr uint32_t MAGIC = 0x52505431;       // "RPT1"
static constexpr uint8_t  LINES = 40, W = 52;
struct Mirror { uint32_t magic; uint8_t head, count; char line[LINES][W]; };
RTC_NOINIT_ATTR static Mirror s_m;
// Set while the core dump is being read at boot. If it is still set at the next boot,
// reading that dump crashed the device (ESP-IDF's parser falls over on a dump another
// firmware left that still passes its checksum): throw the dump away, don't read it again.
static constexpr uint32_t READING = 0x52445250;     // "PRDR"
RTC_NOINIT_ATTR static uint32_t s_reading;

static String s_prev;          // the last run's lines, oldest first, read at capture()
static int8_t s_on = -1;
static uint8_t s_sent = 0, s_errors = 0;
static bool s_mounted = false;
static char s_errWhy[40] = "";   // a LOG_ERROR waiting for tick() to file it

// Lines that could carry something personal are cut to what's useful for a bug.
static void scrub(const char* in, char* out, size_t n) {
  if (!strncmp(in, "wifi ", 5) && strcmp(in, "wifi on") && strcmp(in, "wifi off") && strncmp(in, "wifi scan", 9)) {
    const char* why = strstr(in, ": ");                // "wifi <name>: wrong password (reason 15)"
    snprintf(out, n, "wifi%s%s", why ? ":" : " joined", why ? why + 1 : "");
    return;
  }
  if (!strncmp(in, "sos sent", 8)) {                   // "sos sent (3) on <channel>"
    const char* on = strstr(in, " on ");
    snprintf(out, n, "%.*s", on ? (int)(on - in) : (int)strlen(in), in);
    return;
  }
  if (!strncmp(in, "trail started: ", 15)) { strlcpy(out, "trail started (sd)", n); return; }
  const char* gap = strstr(in, "  ");                  // "<node name>  812 contacts" at boot
  const size_t len = strlen(in);
  if (gap && len > 9 && !strcmp(in + len - 9, " contacts")) { snprintf(out, n, "node up, %s", gap + 2); return; }
  strlcpy(out, in, n);
}

static void onLog(LogLevel lv, const char* text) {
  char clean[W - 12];
  scrub(text, clean, sizeof(clean));
  snprintf(s_m.line[s_m.head], W, "%6lu %c %s", (unsigned long)(millis() / 1000), "IWE"[lv], clean);
  s_m.head = (s_m.head + 1) % LINES;
  if (s_m.count < LINES) s_m.count++;
  // A real error (the radio failing to start, an SOS with nowhere to go) files a
  // report too - twice a boot at most, and not while a crash report is the story.
  // (Filed from tick(): a log line can be written from anywhere, mid-save included.)
  if (lv == LOG_ERROR && s_errors < ERRORS_PER_BOOT && !s_errWhy[0]) {
    s_errors++;
    strlcpy(s_errWhy, clean, sizeof(s_errWhy));
  }
}

static void recentLines(String& out, const Mirror& m) {
  for (uint8_t i = 0; i < m.count; i++) {
    const uint8_t idx = (m.head + LINES - m.count + i) % LINES;
    char l[W];
    memcpy(l, m.line[idx], W);
    l[W - 1] = 0;
    out += l; out += '\n';
  }
}

void capture() {
  if (s_m.magic == MAGIC && s_m.count <= LINES && s_m.head < LINES) recentLines(s_prev, s_m);
  memset(&s_m, 0, sizeof(s_m));
  s_m.magic = MAGIC;
  logs.onAdd = onLog;
}

// ---- settings ------------------------------------------------------------------------------
bool enabled() {
  if (s_on < 0) {
    Preferences p;
    s_on = 1;                                          // on for the beta
    if (p.begin("inw-rpt", true)) { s_on = p.getBool("on", true) ? 1 : 0; p.end(); }
  }
  return s_on == 1;
}

void setEnabled(bool on) {
  s_on = on ? 1 : 0;
  Preferences p;
  if (p.begin("inw-rpt", false)) { p.putBool("on", on); p.end(); }
}

// A random id for this device: what the daily check-in is counted by, and what ties
// a device's reports together if its name changes.
static String deviceId() {
  Preferences p;
  String id;
  if (p.begin("inw-rpt", false)) {
    id = p.getString("id", "");
    if (id.length() != 8) {
      char b[9];
      snprintf(b, sizeof(b), "%08lx", (unsigned long)esp_random());
      id = b;
      p.putString("id", id);
    }
    p.end();
  }
  return id;
}

// ---- the store ---------------------------------------------------------------------------
// How many reports are waiting to go. Counted from the store once, then kept: SPIFFS
// has no real folders, so finding ours means listing every file there is, and with a
// thousand contacts' worth of files that takes over a second. tick() used to do that
// every minute, and the whole device stood still for it each time.
static int16_t s_waiting = -1;              // -1: not counted yet
static volatile uint8_t s_bg = 0;           // 0 idle, 1 posting, 2 landed, 3 didn't
static bool s_savedMeanwhile = false;       // one was filed while the task was out: what it counted is out of date
uint8_t waiting() {
  if (!s_mounted) return 0;
  // Not counted yet: the sending task counts them (tick). Counting here meant listing
  // the whole store from the loop.
  return s_waiting < 0 ? 0 : (uint8_t)min<int16_t>(s_waiting, 255);
}

static bool save(const String& json) {
  if (!s_mounted) return false;
  if (s_waiting < 0) {
    // A crash filed at start-up, before the sending task has counted: a device that keeps
    // crashing away from Wi-Fi added a file each time, without end.
    int16_t n = 0;
    File root = SPIFFS.open("/");
    for (File f = root.openNextFile(); f; f = root.openNextFile()) if (!strncmp(f.path(), DIR, strlen(DIR))) n++;
    s_waiting = n;
  }
  if (waiting() >= MAX_WAITING) return false;
  char path[24];
  snprintf(path, sizeof(path), "%s%08lx.json", DIR, (unsigned long)esp_random());
  File f = SPIFFS.open(path, FILE_WRITE);
  if (!f) return false;
  const bool ok = f.print(json) == json.length();
  f.close();
  if (!ok) SPIFFS.remove(path);
  else if (s_waiting >= 0) s_waiting++;
  if (ok && s_bg) s_savedMeanwhile = true;
  return ok;
}

static void jsonEscape(String& out, const String& in) {
  for (size_t i = 0; i < in.length(); i++) {
    const char c = in[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if ((uint8_t)c < 0x20) out += ' ';
    else out += c;
  }
}

static const char* resetName(int r) {
  switch (r) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    default: return "unknown";
  }
}

// Everything but the log: what it's running and how it's doing.
static String header(const char* kind, const char* why) {
  String j = "{\"kind\":\"";
  j += kind;
  j += "\",\"board\":\"" REPORT_BOARD "\",\"version\":\"" FW_VERSION "\",\"device\":\"";
  j += deviceId();
  j += "\",\"why\":\"";
  jsonEscape(j, String(why ? why : ""));
  j += "\",\"reset\":\"";
  j += resetName((int)esp_reset_reason());
  char b[200];
  snprintf(b, sizeof(b), "\",\"uptime_s\":%lu,\"heap_free\":%u,\"heap_min\":%u,\"psram_free\":%u,"
           "\"battery\":%u,\"charging\":%s,\"radio\":%s",
           (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
           (unsigned)ESP.getFreePsram(), (unsigned)app::batteryPct(), app::pluggedIn() ? "true" : "false",
           app::radioOk() ? "true" : "false");
  j += b;
  return j;
}

bool sendLog(const char* why, const String& note) {
  Mirror m;
  memcpy(&m, &s_m, sizeof(m));
  String lines;
  recentLines(lines, m);
  String j = header("log", why);
  if (note.length()) {
    j += ",\"note\":\"";
    jsonEscape(j, note);
    j += "\"";
  }
  j += ",\"log\":\"";
  jsonEscape(j, lines);
  j += "\"}";
  return save(j);
}

// A restart that came from a crash, a watchdog or the power sagging: file what the
// core dump knows, with the lines the last run wrote before it went.
void begin() {
  s_mounted = true;
  const int rr = (int)esp_reset_reason();
  const bool crashed = rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT ||
                       rr == ESP_RST_WDT || rr == ESP_RST_BROWNOUT;
  bool dump = esp_core_dump_image_check() == ESP_OK;
  // A dump with no crash behind this restart isn't from the last run (we file and erase
  // our own at the first boot after the crash): it was left by another firmware, often
  // a launcher handing over with a software reset. Don't parse it - that can crash.
  // The same goes for a dump whose reading crashed the last boot.
  if (dump && (!crashed || s_reading == READING)) { esp_core_dump_image_erase(); dump = false; }
  s_reading = 0;
  if (!crashed && !dump) return;
  if (!enabled()) { if (dump) esp_core_dump_image_erase(); return; }
  esp_core_dump_summary_t* s = dump ? (esp_core_dump_summary_t*)calloc(1, sizeof(esp_core_dump_summary_t)) : nullptr;
  s_reading = READING;
  const bool read = s && esp_core_dump_get_summary(s) == ESP_OK;
  s_reading = 0;
  // Whose crash is it? The dump sits in a partition every firmware on the device
  // shares, so one left by another firmware (a multi-boot launcher, or whatever was on
  // here before this was installed) was being reported as ours, under our version,
  // with addresses that mean nothing in our build. It says which build wrote it:
  // anything but this one is thrown away.
  if (read) {
    char own[17] = "";
    esp_ota_get_app_elf_sha256(own, sizeof(own));
    if (strncmp((const char*)s->app_elf_sha256, own, 16) != 0) {
      free(s);
      s = nullptr;
      esp_core_dump_image_erase();
      dump = false;
      if (!crashed) return;
    }
  }
  // A restart with nothing to show for it - no dump, and the last run's lines gone -
  // is what the installer's own reset looks like. There is nothing in it to act on.
  // (The panic handler's own few lines, crashnote.h, are something to act on.)
  const CrashNote* note = crashed ? crashnote::last() : nullptr;
  const bool noted = note && note->noted;
  if (!dump && !noted && !s_prev.length()) { free(s); return; }
  char why[80], at[48] = "";
  if (note) note->where(at, sizeof(at));
  snprintf(why, sizeof(why), "%s%s%s", resetName(rr), at[0] ? " " : "", at);
  String j = header("crash", why);
  if (dump) {
    if (read && s) {
      char b[96];
      String task;
      jsonEscape(task, String(s->exc_task));
      snprintf(b, sizeof(b), ",\"task\":\"%s\",\"pc\":\"0x%08lx\",\"cause\":%lu,\"vaddr\":\"0x%08lx\"",
               task.c_str(), (unsigned long)s->exc_pc, (unsigned long)s->ex_info.exc_cause,
               (unsigned long)s->ex_info.exc_vaddr);
      j += b;
      j += ",\"backtrace\":\"";
      for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 16; i++) {
        snprintf(b, sizeof(b), "%s0x%08lx", i ? " " : "", (unsigned long)s->exc_bt_info.bt[i]);
        j += b;
      }
      if (s->exc_bt_info.corrupted) j += " |corrupted";
      j += "\",\"elf_sha\":\"";
      j += String((const char*)s->app_elf_sha256).substring(0, 16);
      j += "\"";
    }
    esp_core_dump_image_erase();             // one report per crash
  }
  // No dump, or one that couldn't be read: what the panic handler kept.
  if (noted && !(read && s)) {
    char b[96];
    String task;
    jsonEscape(task, String(note->task));
    snprintf(b, sizeof(b), ",\"task\":\"%s\",\"pc\":\"0x%08lx\",\"cause\":%lu,\"vaddr\":\"0x%08lx\"",
             task.c_str(), (unsigned long)note->pc, (unsigned long)note->cause, (unsigned long)note->vaddr);
    j += b;
    j += ",\"backtrace\":\"";
    for (int i = 0; i < note->calls; i++) {
      snprintf(b, sizeof(b), "%s0x%08lx", i ? " " : "", (unsigned long)note->call[i]);
      j += b;
    }
    char own[17] = "";
    esp_ota_get_app_elf_sha256(own, sizeof(own));
    j += "\",\"elf_sha\":\"";
    j += own;
    j += "\"";
  }
  free(s);
  j += ",\"log\":\"";
  if (noted) {
    char b[240], stacks[80];
    note->stacks(stacks, sizeof(stacks));
    snprintf(b, sizeof(b), "[%s, core %u%s, %lu s after start%s, theme %u]\n", note->reason, note->core,
             note->inInterrupt ? ", in an interrupt" : "", (unsigned long)note->atS, stacks, (unsigned)ui_settings.themeId);
    jsonEscape(j, String(b));
  }
  jsonEscape(j, s_prev.length() ? s_prev : String("(the log didn't survive: the power was cut)"));
  j += "\"}";
  save(j);
  s_prev = String();
}

// ---- sending -----------------------------------------------------------------------------
static bool post(const String& body, const char* url = URL) {
  TlsClient tls;
  tls.setInsecure();                          // nothing secret in it; the server checks the shape
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(tls, url)) return false;
  http.addHeader("Content-Type", "application/json");
  wifi::Use use;
  const int code = http.POST(body);
  use.went(code);
  http.end();
  // 2xx: it landed. 4xx: the server won't ever take this one (too big, rate limit
  // for today): drop it rather than retry forever. Anything else: try later.
  return code >= 200 && code < 500;
}

// A post is seconds of waiting on the network (the secure handshake alone is most of
// ten at the speed the chip idles at with the screen dark), and from the loop that was
// the screen and the radio frozen for it. It runs in a task of its own; tick() picks
// the result up.
static String s_bgBody, s_bgPath;           // what is being posted; the stored report it is ("" for the check-in)
static const char* s_bgUrl = URL;
bool posting() { return s_bg == 1; }
static void postTask(void*) {
  const uint8_t r = post(s_bgBody, s_bgUrl) ? 2 : 3;
  __sync_synchronize();
  s_bg = r;
  crashnote::ending();
  vTaskDelete(nullptr);
}
// The next waiting report, start to finish: 2 sent (and removed), 3 not sent, 4 there
// was none, 5 an empty one cleared away. s_bgCount: how many were waiting when it looked.
static volatile int16_t s_bgCount = 0;
static String withName(const String& body);
static uint8_t sendNext() {
  String path;
  int16_t n = 0;
  File root = SPIFFS.open("/");
  for (File f = root.openNextFile(); f; f = root.openNextFile())
    if (!strncmp(f.path(), DIR, 4)) { if (!n) path = f.path(); n++; }
  root.close();
  s_bgCount = n;
  s_bgPath = path.length() ? path : String("-");
  uint8_t result = 4;
  if (n) {
    File f = SPIFFS.open(path, FILE_READ);
    const String body = f ? f.readString() : String();
    if (f) f.close();
    if (!body.length()) { SPIFFS.remove(path); result = 5; }
    else if (post(withName(body), URL)) { SPIFFS.remove(path); result = 2; }
    else result = 3;
  }
  return result;
}
static void sendNextTask(void*) {
  const uint8_t r = sendNext();              // everything it holds is let go in there: a deleted task runs no destructors
  __sync_synchronize();
  s_bg = r;
  crashnote::ending();
  vTaskDelete(nullptr);
}

static void postInBackground(const String& body, const char* url, const String& path) {
  s_bgBody = body; s_bgUrl = url; s_bgPath = path;
  s_bg = 1;
  if (xTaskCreatePinnedToCore(postTask, "report", 10240, nullptr, 1, nullptr, 0) != pdPASS) s_bg = 3;      // no room: not sent this time. Never on the loop
}

// Once a day (by the clock, or once a boot until the clock is set): "a device on
// this version is in use". Board, version, the random id - nothing else.
static bool s_checkedThisBoot = false;
static bool checkInDue() {
  if (!app::timeValid()) return !s_checkedThisBoot;
  Preferences p;
  uint32_t last = 0;
  if (p.begin("inw-rpt", true)) { last = p.getUInt("chk", 0); p.end(); }
  const uint32_t now = app::now();
  return now < last || now - last >= 86400UL;
}

static void checkIn() {
  const String body = String("{\"event\":\"checkin\",\"board\":\"" REPORT_BOARD "\",\"version\":\"" FW_VERSION
                             "\",\"device\":\"") + deviceId() + "\"}";
  postInBackground(body, COUNT_URL, String());   // tick() notes the day once it's back
}

// Whose report it is: the name the device goes by on the mesh, so the developer can
// tell who to ask about it. Put on as it is sent (the node isn't up yet when a crash
// is filed). The daily check-in never carries it.
static String withName(const String& body) {
  if (!g_node || body.length() < 2 || body[0] != '{') return body;
  String j = "{\"name\":\"";
  jsonEscape(j, String(g_node->name()));
  j += "\",";
  j += body.substring(1);
  return j;
}

void tick() {
  static uint32_t lastTry = 0, connectedAt = 0, lastLook = 0;
  if (s_bg == 1) return;                                // a post is out
  if (s_bg >= 2) {
    const bool landed = s_bg == 2;
    const uint8_t s_bgResult = s_bg;
    s_bg = 0;
    if (!s_bgPath.length()) {                           // the check-in: whatever it answered, one try a day is plenty
      s_checkedThisBoot = true;
      Preferences p;
      if (app::timeValid() && p.begin("inw-rpt", false)) { p.putUInt("chk", app::now()); p.end(); }
    } else {                                            // a stored report: the task has dealt with the file
      const uint8_t r = landed ? 2 : s_bgResult;
      if (r == 2) { s_sent++; Serial.printf("[report] sent %s\n", s_bgPath.c_str()); }
      s_waiting = s_savedMeanwhile ? (int16_t)-1 : r == 3 ? s_bgCount : (int16_t)max(0, (int)s_bgCount - 1);
      s_savedMeanwhile = false;
    }
    s_bgBody = String();
    return;
  }
  if (!s_mounted || !enabled()) { s_errWhy[0] = 0; return; }
  if (s_errWhy[0]) { sendLog(s_errWhy); s_errWhy[0] = 0; }
  if (!wifi::connected()) { connectedAt = 0; return; }
  if (!connectedAt) { connectedAt = millis(); return; }
  if (millis() - connectedAt < 30000) return;           // after the update check has had its go
  if (lastTry && millis() - lastTry < 60000) return;
  if (dimmer.idleFor() < 4000 || bleConnected()) return;    // a blocking second: not mid-scroll
  if (ota::checking()) return;                              // one job on the network at a time
  if (!lastLook || millis() - lastLook > 3600000UL) {   // looked at hourly, sent daily
    lastLook = millis();
    if (checkInDue()) { lastTry = millis(); checkIn(); return; }
  }
  if (s_sent >= MAX_PER_BOOT) return;
  lastTry = millis();
  if (s_waiting == 0) return;                           // known: nothing to send
  // Looking for a report means listing the whole store - two to six seconds with a
  // thousand contacts' files in it - and that used to happen here, on the loop, half a
  // minute after every start: the screen and the radio stood still for it. The task
  // does the looking, the reading, the sending and the clearing away.
  s_bg = 1;
  if (xTaskCreatePinnedToCore(sendNextTask, "report", 10240, nullptr, 1, nullptr, 0) != pdPASS) s_bg = 0;
}

}  // namespace report

// For ota.cpp: the two take turns on the network.
bool reportPosting() { return report::posting(); }
