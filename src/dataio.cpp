#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "dataio.h"
#include <SD.h>
#include <sd_diskio.h>
extern "C" {
#include <ff.h>
#include <diskio.h>      // disk_initialize: start the card without mounting anything
}
#include <functional>
#include <esp_rom_crc.h>
#include <SPIFFS.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <algorithm>
#include <vector>
#include <esp_heap_caps.h>
#include <nvs_flash.h>
#include <helpers/IdentityStore.h>
#include "board_pins.h"
#include "app.h"
#include "node.h"
#include "settings.h"
#include "crashnote.h"
#include "logstore.h"
#include "store_reader.h"
#include "since.h"

#if __has_include("identity_seed.h")
#include "identity_seed.h"   // gitignored: this device's own key, never committed
#endif

extern LogStore logs;

static bool s_sd = false;
static const size_t CONTACT_REC = 152;   // DataStore's /contacts3 record
static const size_t CHANNEL_REC = 68;    // DataStore's /channels2 record
static const char* JSON_PATH = "/meshcore-backup.json";

// ---- the card ----------------------------------------------------------------------------------
// The pager reads FAT32 (or FAT16), with or without an ordinary partition table. A card a
// computer reads happily can still not be one of those: exFAT (what cards over 32 GB come
// as), or a Mac's "GUID Partition Map".
//
// A mount that fails is never tried. The SD library's way out of a failed mount frees
// the file system object and only then tells FatFs to forget it, and FatFs writes to it
// and deletes its lock on the way: a use of freed memory, harmless if nothing else took
// that memory in between, a crash or a corrupted byte somewhere if something did. With
// no card in, the map used to ask for a mount for every tile. So the card is looked at
// first, below the file system: does one answer, and does its first block lead to a FAT
// volume? Only then is it mounted.
static SdState s_state = SD_NONE;
static uint32_t s_hz = 4000000;       // lower for a card that can only be read slower (sdLook)
static bool s_deaf = false;           // the last look: it answered, and its first block would not come
static bool s_slowed = false;         // the slower speeds have been tried on this card
static void sdNewCard() { s_hz = 4000000; s_slowed = false; }   // the next one starts at full speed

static void sdLetGo() {
  // The radio and the screen are on these wires too. Deselect the card and clock it a
  // few bytes, which is what makes a card release the data line.
  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);
  inw_spi.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  for (int i = 0; i < 16; i++) inw_spi.transfer(0xFF);
  inw_spi.endTransaction();
}

// With the card not mounted: start it without a file system and run fn(pdrv) on it.
// False if no card answers (or fn says so).
static bool sdRaw(const std::function<bool(uint8_t)>& fn) {
  if (s_sd) return false;
  inw_spi.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, -1);   // no-op if the radio already did
  const uint8_t pdrv = sdcard_init(PIN_SD_CS, &inw_spi, s_hz);
  if (pdrv == 0xFF) return false;
  bool ok = false;
  if (!(disk_initialize(pdrv) & STA_NOINIT)) ok = fn ? fn(pdrv) : true;
  sdcard_uninit(pdrv);
  sdLetGo();
  return ok;
}

static bool fatVolume(const uint8_t* b) {
  return b[510] == 0x55 && b[511] == 0xAA && (b[0] == 0xEB || b[0] == 0xE9 || b[0] == 0xE8) &&
         (!memcmp(b + 54, "FAT", 3) || !memcmp(b + 82, "FAT32", 5));
}

// What is in the slot: nothing, a card FatFs won't mount, or one it will (SD_MOUNTED
// here means "will mount").
static SdState sdProbe() {
  static uint8_t blk[512], vol[512];
  SdState st = SD_NONE;
  s_deaf = false;
  sdRaw([&st](uint8_t pdrv) {
    st = SD_UNREADABLE;
    if (!sd_read_raw(pdrv, blk, 0)) { s_deaf = true; return true; }
    if (blk[510] != 0x55 || blk[511] != 0xAA) return true;
    if (fatVolume(blk)) { st = SD_MOUNTED; return true; }          // no partition table: the volume starts here
    for (int i = 0; i < 4; i++) {
      const uint8_t* e = blk + 446 + i * 16;
      const uint32_t lba = (uint32_t)e[8] | ((uint32_t)e[9] << 8) | ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
      if (!e[4] || e[4] == 0xEE || !lba) continue;                   // empty, or a GUID card's stand-in entry
      if (sd_read_raw(pdrv, vol, lba) && fatVolume(vol)) { st = SD_MOUNTED; break; }
    }
    return true;
  });
  return st;
}

// A card that is in the slot (the slot has a switch) and does not answer gets its power
// taken away and given back, then is asked again. Once for each time a card goes in: it
// takes a second. (Help desk 2026-12-25: a card another firmware reads, "not found" here.)
// A speed makes no difference to that: the SD library starts every card at 400 kHz and only
// then goes to the one asked for. So one that is too fast shows as a card that answers and
// can't be read, and that is the one asked again slower, once too.
static SdState sdLook() {
  static bool tried = false;
  const bool in = sdCardInSlot();
  SdState st = sdProbe();
  if (st == SD_NONE && in && !tried) {
    tried = true;
    sdPowerCycle();
    st = sdProbe();
    logs.add(LOG_WARN, st != SD_NONE ? "sd answered after power off" : "sd card in the slot but not answering");
  }
  if (st == SD_NONE) {
    if (!in) { tried = false; sdNewCard(); }
    return st;
  }
  tried = false;                       // it answered: a later silence gets its own go
  if (!s_deaf) { s_slowed = false; return st; }
  if (s_slowed) return st;
  s_slowed = true;
  for (uint32_t hz : {1000000u, 400000u}) {
    s_hz = hz;
    st = sdProbe();
    if (st != SD_NONE && !s_deaf) {
      logs.add(LOG_WARN, "sd card read at %u kHz only", (unsigned)(hz / 1000));
      return st;
    }
  }
  s_hz = 4000000;
  return SD_UNREADABLE;
}

// After a look that found nothing to mount, the next one waits 10 s: a look is a whole
// card start-up, a good part of a second with no card in, and callers ask often.
static uint32_t s_lookedAt = 0;
// A card that stops answering while mounted (2026-11-18: "Card Failed! cmd: 0x00" on every
// command, "0 MB free") costs about 0.3 s per command, on the bus the radio and screen
// share, and the message archive tried again on every loop pass while the screen was
// dark: the mesh loop ran at a second a pass. After a failed write the card is let go
// and left alone for 5 minutes; asking for it on purpose (formatting) tries at once.
static uint32_t s_failedAt = 0;
static constexpr uint32_t SD_REST_MS = 300000;
static void sdLookAgain() { s_lookedAt = 0; s_failedAt = 0; }
static bool sdAnswers();

void sdWriteFailed(const char* what) {
  if (!s_sd) return;
  SD.end();
  s_sd = false;
  sdLetGo();
  s_state = SD_UNREADABLE;
  s_failedAt = millis() | 1;
  logs.add(LOG_WARN, "sd card failed (%s), resting 5 min", what);   // log lines hold 44 characters
}

// Something on the card wasn't there or couldn't be read: is the card? Asked only then, as it
// is a command to it (well under a millisecond while it is in). One taken out while mounted
// went unnoticed until something was written: each tile the map looked for cost a second or
// so of waiting, for as long as it was open. Let go, it is found again when it is put back.
bool sdStillIn() {
  if (!s_sd) return false;
  if (!(disk_status(0) & STA_NOINIT)) return true;      // the only FAT volume here is number 0
  SD.end();
  s_sd = false;
  sdLetGo();
  s_state = SD_NONE;
  s_lookedAt = millis() | 1;
  if (sdAnswers()) { s_state = SD_UNREADABLE; s_failedAt = millis() | 1; }   // in, but not working: rests
  else sdNewCard();
  logs.add(LOG_WARN, s_state == SD_NONE ? "sd card taken out" : "sd card failed (reading), resting 5 min");
  return false;
}

bool sdMount() {
  if (s_sd) return true;
  if (s_failedAt && sinceNoted(millis(), s_failedAt) < SD_REST_MS) return false;
  s_failedAt = 0;
  if (s_lookedAt && sinceNoted(millis(), s_lookedAt) < 10000) return false;
  s_state = sdLook();
  s_lookedAt = millis() | 1;
  if (s_state != SD_MOUNTED) return false;
  inw_spi.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, -1);
  s_sd = SD.begin(PIN_SD_CS, inw_spi, s_hz, "/sd", 5, false);
  if (!s_sd) { s_state = SD_UNREADABLE; sdLetGo(); }               // looked like FAT, didn't mount
  else {
    // A copy replaces a file by way of <name>.old (copyFileImpl). Cut short in between,
    // the good copy is still under that name: put it back.
    char m[48], o[56];
    for (const char* n : {"contacts3", "channels2", "identity/_main.id", "prefs.json", "ui.bin", "hist.log", "hist_read.bin", "chregion.bin", "regions.bin"}) {
      snprintf(m, sizeof(m), "/inw/%s", n);
      if (SD.exists(m)) continue;
      snprintf(o, sizeof(o), "%s.old", m);
      if (SD.exists(o)) SD.rename(o, m);
    }
  }
  return s_sd;
}
bool sdMounted() { return s_sd; }

// Does a card answer? Told to start over (CMD0) one says 1 within a few bytes, an empty slot
// says nothing. A look (sdProbe) takes half a second to be sure of that; this takes one
// thousandth, so it can be asked with the screen in use.
static bool sdAnswers() {
  static const uint8_t GO_IDLE[] = {0xFF, 0x40, 0, 0, 0, 0, 0x95};
  inw_spi.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, -1);   // no-op if the radio already did
  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);
  inw_spi.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  for (int i = 0; i < 10; i++) inw_spi.transfer(0xFF);
  digitalWrite(PIN_SD_CS, LOW);
  for (uint8_t b : GO_IDLE) inw_spi.transfer(b);
  uint8_t r = 0xFF;
  for (int i = 0; i < 9 && (r & 0x80); i++) r = inw_spi.transfer(0xFF);
  digitalWrite(PIN_SD_CS, HIGH);
  inw_spi.transfer(0xFF);
  inw_spi.endTransaction();
  return r == 1;
}
// Has a card been put in since? It is mounted then, once: one that will not be is left alone
// until it has been out of the slot.
bool sdPutIn() {
  static bool refused = false, out = false;
  if (s_sd) return true;
  if (!sdAnswers()) { out = true; return false; }
  if (out) { out = refused = false; s_failedAt = 0; sdNewCard(); } // another one, or the same put back
  if (refused || (s_failedAt && sinceNoted(millis(), s_failedAt) < SD_REST_MS)) return false;
  s_lookedAt = 0;
  refused = !sdMount();
  return s_sd;
}
uint64_t sdFreeBytes() { return s_sd ? SD.totalBytes() - SD.usedBytes() : 0; }

SdState sdState() {
  if (s_sd) return SD_MOUNTED;
  sdMount();                                   // looks again only when the last look is 10 s old
  return s_sd ? SD_MOUNTED : s_state;
}

// Make an unreadable card one the pager reads: FAT32, one ordinary partition. Everything
// on it is erased. Only ever for a card that does not mount: a card that mounts is never
// formatted, so backups and maps on a working card can't be lost this way.
const char* sdFormat() {
  sdLookAgain();
  if (s_sd || sdMount()) return "this card works: not formatting it";
  if (s_state != SD_UNREADABLE) return "no sd card";
  inw_spi.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, -1);
  s_sd = SD.begin(PIN_SD_CS, inw_spi, s_hz, "/sd", 5, true);   // true: no file system found -> make one
  if (!s_sd) { sdLetGo(); logs.add(LOG_WARN, "sd format failed"); return "couldn't format it"; }
  s_state = SD_MOUNTED;
  logs.add(LOG_INFO, "sd card formatted, %llu MB", (unsigned long long)(SD.totalBytes() / 1048576ULL));
  return "formatted";
}

// Any card, readable or not (Settings > Backups, behind a confirm): the first block is
// cleared so the card no longer mounts, then sdFormat() makes it FAT32 as above.
const char* sdFormatAny() {
  sdLookAgain();
  if (s_sd || sdMount()) {
    SD.end(); s_sd = false; sdLetGo();
    static uint8_t zero[512];
    memset(zero, 0, sizeof(zero));
    if (!sdRaw([](uint8_t pdrv) { return sd_write_raw(pdrv, zero, 0); })) { sdLookAgain(); return "couldn't format it"; }
    sdLookAgain();
    s_state = SD_UNREADABLE;
  }
  return sdFormat();
}

static void removeTree(const char* path) {
  File d = SD.open(path);
  if (!d) return;
  if (!d.isDirectory()) { d.close(); SD.remove(path); return; }
  std::vector<String> kids;
  for (File e = d.openNextFile(); e; e = d.openNextFile()) {
    String n = e.name();
    kids.push_back(String(path) + "/" + n.substring(n.lastIndexOf('/') + 1));
    e.close();
  }
  d.close();
  for (auto& k : kids) removeTree(k.c_str());
  SD.rmdir(path);
}

// Every backup a start could restore from: our /inw folder (mirror, dated copies,
// archived messages), a Wadamesh store and the MeshCore JSON export. Maps,
// screenshots and anything else on the card stay.
const char* sdEraseBackups() {
  if (!sdMount()) return "no sd card";
  static const char* const GONE[] = {"/inw", "/meshcomod", JSON_PATH};
  int n = 0;
  for (const char* g : GONE) if (SD.exists(g)) { removeTree(g); n++; }
  for (const char* g : GONE) if (!s_sd || SD.exists(g)) { logs.add(LOG_WARN, "sd backups: couldn't erase all"); return SD_ERASE_FAILED; }
  if (n) logs.add(LOG_INFO, "sd backups erased");
  return n ? "sd backups erased" : "no backups on the card";
}

#if INW_DEV
// For testing the above on a card with things on it, without losing them: the card's
// first block (its partition table) is kept, swapped for one a Mac's "GUID Partition
// Map" card starts with, and put back. Nothing else on the card is touched.
static const char* SD0_KEEP = "/sd0.bak";
const char* sdTest(const char* what) {
  static uint8_t blk[512];
  static char msg[96];
  if (!strcmp(what, "info")) {
    sdLookAgain();
    const SdState st = sdState();
    if (st == SD_MOUNTED) snprintf(msg, sizeof(msg), "mounted, type %d, %llu MB, %llu MB free", (int)SD.cardType(), (unsigned long long)(SD.cardSize() / 1048576ULL), (unsigned long long)(sdFreeBytes() / 1048576ULL));
    else snprintf(msg, sizeof(msg), "%s", st == SD_UNREADABLE ? "a card answers but can't be read" : "no card");
    return msg;
  }
  if (!strcmp(what, "keep")) {                     // the first block, into the pager's own store
    if (!sdMount()) return "not mounted";
    if (!SD.readRAW(blk, 0)) return "couldn't read block 0";
    File f = SPIFFS.open(SD0_KEEP, "w");
    if (!f || f.write(blk, 512) != 512) return "couldn't keep it";
    f.close();
    for (int i = 0; i < 512; i++) Serial.printf("%02x", blk[i]);
    Serial.println();
    snprintf(msg, sizeof(msg), "kept, ends %02x%02x, partition type %02x", blk[510], blk[511], blk[450]);
    return msg;
  }
  if (!strcmp(what, "gpt")) {                      // as a GUID card starts: one "protective" entry
    if (!SPIFFS.exists(SD0_KEEP)) return "keep it first";
    if (!sdMount()) return "not mounted";
    memset(blk, 0, 512);
    blk[446 + 2] = 0x02; blk[446 + 4] = 0xEE;        // type EE, from block 1 to the end
    blk[446 + 5] = 0xFF; blk[446 + 6] = 0xFF; blk[446 + 7] = 0xFF;
    blk[446 + 8] = 1;
    blk[446 + 12] = 0xFF; blk[446 + 13] = 0xFF; blk[446 + 14] = 0xFF; blk[446 + 15] = 0xFF;
    blk[510] = 0x55; blk[511] = 0xAA;
    const bool ok = SD.writeRAW(blk, 0);
    SD.end(); s_sd = false; sdLetGo(); sdLookAgain();
    return ok ? "block 0 is now a GUID card's; not mounted" : "write failed";
  }
  if (!strcmp(what, "back")) {                     // the kept block, put back
    File f = SPIFFS.open(SD0_KEEP, "r");
    if (!f || f.read(blk, 512) != 512) return "nothing kept";
    f.close();
    if (blk[510] != 0x55 || blk[511] != 0xAA) return "what was kept is not a first block";
    bool ok;
    if (s_sd) ok = SD.writeRAW(blk, 0);
    else ok = sdRaw([](uint8_t pdrv) { return sd_write_raw(pdrv, blk, 0); });
    if (s_sd) { SD.end(); s_sd = false; sdLetGo(); }
    sdLookAgain();
    if (!ok) return "couldn't write it back";
    snprintf(msg, sizeof(msg), "put back; %s", sdMount() ? "mounted again" : "NOT mounting");
    return msg;
  }
  if (!strcmp(what, "format")) return sdFormat();
  if (!strcmp(what, "ls")) {                       // what's on it, with sizes
    if (!sdMount()) return "not mounted";
    uint32_t files = 0; uint64_t bytes = 0;
    std::function<void(const char*, int)> walk = [&](const char* dir, int depth) {
      File d = SD.open(dir);
      if (!d) return;
      uint32_t n = 0; uint64_t b = 0;
      for (File f = d.openNextFile(); f; f = d.openNextFile()) {
        if (f.isDirectory()) { if (depth < 6) { String p = f.path(); f.close(); walk(p.c_str(), depth + 1); } }
        else { n++; b += f.size(); if (depth < 2) Serial.printf("[sd]   %s %u\n", f.path(), (unsigned)f.size()); }
      }
      Serial.printf("[sd] %s: %u files, %llu bytes\n", dir, (unsigned)n, (unsigned long long)b);
      files += n; bytes += b;
    };
    walk("/", 0);
    snprintf(msg, sizeof(msg), "%u files, %llu bytes in all", (unsigned)files, (unsigned long long)bytes);
    return msg;
  }
  if (!strcmp(what, "find")) {                     // every file, with its size: "[sdf] SIZE PATH"
    if (!sdMount()) return "not mounted";
    uint32_t files = 0; uint64_t bytes = 0;
    std::function<void(const char*, int)> walk = [&](const char* dir, int depth) {
      File d = SD.open(dir);
      if (!d) return;
      for (File f = d.openNextFile(); f; f = d.openNextFile()) {
        if (f.isDirectory()) { if (depth < 8) { String p = f.path(); f.close(); walk(p.c_str(), depth + 1); } }
        else { files++; bytes += f.size(); Serial.printf("[sdf] %u %s\n", (unsigned)f.size(), f.path()); }
      }
    };
    walk("/", 0);
    snprintf(msg, sizeof(msg), "%u files, %llu bytes", (unsigned)files, (unsigned long long)bytes);
    return msg;
  }
  if (!strncmp(what, "get ", 4)) {                 // a file out over USB, as hex, 192 bytes a line
    if (!sdMount()) return "not mounted";
    File f = SD.open(what + 4);
    if (!f || f.isDirectory()) return "no such file";
    Serial.printf("[sdget] %u\n", (unsigned)f.size());
    uint32_t crc = 0; int n;
    while ((n = f.read(blk, 192)) > 0) {
      crc = esp_rom_crc32_le(crc, blk, n);
      for (int i = 0; i < n; i++) Serial.printf("%02x", blk[i]);
      Serial.println();
    }
    snprintf(msg, sizeof(msg), "end %08x", (unsigned)crc);
    return msg;
  }
  if (!strncmp(what, "put ", 4)) {                 // "put SIZE PATH", then hex lines; "." after each one taken
    if (!sdMount()) return "not mounted";
    char* end;
    const uint32_t size = strtoul(what + 4, &end, 10);
    while (*end == ' ') end++;
    String path = end;
    for (int i = 1; i < (int)path.length(); i++)   // the folders it sits in
      if (path[i] == '/') { const String dir = path.substring(0, i); if (!SD.exists(dir)) SD.mkdir(dir); }
    File f = SD.open(path, "w");
    if (!f) return "couldn't create it";
    Serial.println("[sdput] go");
    // Each line: 8 hex digits of where it goes, the bytes in hex, 2 hex digits of their
    // sum. A line that arrives whole and in turn is written and answered "."; one that
    // was already taken is answered "." again; anything else "!", and the sender repeats.
    // (Bytes do go missing on the way in now and then; without this a file stalled.)
    uint32_t got = 0, idle = millis();
    static char ln[260];
    int len = 0;
    auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    while (got < size && millis() - idle < 15000) {
      const int c = Serial.read();
      if (c < 0) { delay(1); continue; }
      idle = millis();
      if (c != '\n') { if (c != '\r' && len < (int)sizeof(ln) - 1) ln[len++] = (char)c; continue; }
      bool good = len >= 12 && (len % 2) == 0;
      for (int i = 0; good && i < len; i++) good = hex(ln[i]) >= 0;
      uint32_t at = 0;
      int n = 0;
      if (good) {
        for (int i = 0; i < 8; i++) at = at << 4 | (uint32_t)hex(ln[i]);
        n = (len - 10) / 2;
        uint8_t sum = 0;
        for (int i = 0; i < n; i++) { blk[i] = (uint8_t)(hex(ln[8 + i * 2]) << 4 | hex(ln[9 + i * 2])); sum += blk[i]; }
        good = sum == (uint8_t)(hex(ln[len - 2]) << 4 | hex(ln[len - 1]));
      }
      len = 0;
      // Answered with how much has been taken, so the sender always knows where to go on from.
      if (good && at == got) { f.write(blk, n); got += n; }
      if (got < size) Serial.printf("@%u\n", (unsigned)got);
    }
    f.close();
    // What the card now holds, read back.
    File r = SD.open(path);
    uint32_t crc = 0, back = 0; int n;
    while (r && (n = r.read(blk, 512)) > 0) { crc = esp_rom_crc32_le(crc, blk, n); back += n; }
    snprintf(msg, sizeof(msg), "%s %u of %u, on the card %u, %08x", got == size && back == size ? "ok" : "SHORT", (unsigned)got, (unsigned)size, (unsigned)back, (unsigned)crc);
    return msg;
  }
  return "info | ls | find | get PATH | put SIZE PATH | keep | gpt | back | format";
}
#endif

void inwProgress(const char* what, uint32_t done, uint32_t total);   // main.cpp
static const char* s_progress = nullptr;   // set while a backup runs: copies show a progress screen
// The automatic backup runs with the screen off and gives way to any press (main.cpp).
bool inwInputPending();
bool inwCanSaveNow();
void nodeLoop();
void inwStoreHold(bool on);                 // store_writer.h
static bool s_autoBackup = false, s_autoStopped = false;

static size_t copyFileImpl(fs::FS& from, const char* src, fs::FS& to, const char* dst);
static bool s_copyFailed = false;          // a file that was there didn't get across (sdBackupNow looks)
static const char* const HIST_KEEP = "/inw/hist.keep.log";   // the card's messages, set aside (sdBackupNow)
static size_t fileSize(fs::FS& fs, const char* p);
static size_t copyFile(fs::FS& from, const char* src, fs::FS& to, const char* dst) {
  const uint32_t t0 = millis();
  const size_t n = copyFileImpl(from, src, to, dst);
  if (!n && fileSize(from, src)) s_copyFailed = true;
  if (millis() - t0 > 500) Serial.printf("[copy] %s -> %s: %u kB in %lums\n", src, dst, (unsigned)(n / 1024), (unsigned long)(millis() - t0));
  return n;
}

static size_t copyFileImpl(fs::FS& from, const char* src, fs::FS& to, const char* dst) {
  File in = from.open(src, FILE_READ);
  if (!in) return 0;
  const size_t size = in.size();
  // Write beside the target and swap, so a cut mid-copy never leaves a torn file.
  char tmp[64];
  snprintf(tmp, sizeof(tmp), "%s.new", dst);
  File out = to.open(tmp, FILE_WRITE);
  if (!out) { in.close(); if (&to == &SD) sdWriteFailed("copy"); return 0; }
  static uint8_t buf[2048];
  size_t total = 0;
  bool failed = false;
  int n;
  bool stopped = false;
  while ((n = in.read(buf, sizeof(buf))) > 0) {
    if (s_autoBackup) {
      // The radio goes on: a copy is up to a minute, and a packet not fetched is written over by
      // the next one. A press ends it, and so does whatever lit the screen.
      static uint32_t served = 0;
      if (millis() - served >= 15) { nodeLoop(); served = millis(); }
      if (s_autoStopped || inwInputPending() || !inwCanSaveNow()) { stopped = s_autoStopped = true; break; }
    }
    if (out.write(buf, n) != (size_t)n) { total = 0; failed = true; break; }
    total += n;
    if (s_progress && size) inwProgress(s_progress, total, size);
  }
  in.close(); out.close();
  if (stopped) { to.remove(tmp); return 0; }   // the old copy stays as it was
  // The end of a file is only written at close(), which reports nothing; and a read that
  // failed half way looks like the end of the file. Look at what is really there before
  // the good copy goes.
  if (!failed && total) {
    File chk = to.open(tmp, FILE_READ);
    const size_t got = chk ? chk.size() : 0;
    if (chk) chk.close();
    if (total != size || got != size) { total = 0; failed = got != size; }
  }
  if (failed && &to == &SD) { sdWriteFailed("copy"); return 0; }   // the card went: not worth a remove
  if (!total) { to.remove(tmp); return 0; }
  // The old copy goes only when the new one has its name: a cut or a failed write in
  // between leaves <name>.old, which goes back here or at the next mount.
  char old[64];
  snprintf(old, sizeof(old), "%s.old", dst);
  const bool had = to.exists(dst);
  if (had) { to.remove(old); if (!to.rename(dst, old)) return 0; }
  if (!to.rename(tmp, dst)) { if (had) to.rename(old, dst); return 0; }
  if (had && !to.remove(old)) s_copyFailed = true;
  return total;
}

static size_t fileSize(fs::FS& fs, const char* p) {
  if (!fs.exists(p)) return 0;
  File f = fs.open(p, FILE_READ);
  if (!f) return 0;
  const size_t s = f.size();
  f.close();
  return s;
}

static bool validStore(fs::FS& fs, const char* p, size_t rec) {
  const size_t s = fileSize(fs, p);
  return s >= rec && s % rec == 0;
}

// The card's contacts can really be restored: a whole number of records, readable now.
bool sdMirrorGood() { return sdMount() && validStore(SD, "/inw/contacts3", CONTACT_REC); }

// ---- starting afresh ------------------------------------------------------------
// See dataio.h. NVS "inw-fresh" holds the marks:
//   wipe   a wipe is wanted on the next start (1 keys kept, 2 everything)
//   fresh  one was done, and the store is still empty on purpose: until contacts and
//          channels are back on flash, nothing is put back from a backup
//   noimp  an export on the card is never imported by itself again (Settings >
//          Backups still imports it when asked)
//   card   the card wasn't there, or wouldn't be erased, when that was done. 1: what is on
//          a card is from before, nothing comes back from it by itself. 2: this device has
//          backed up to a card since, so its mirror is ours; older messages still stay out
//   key    1: the card holds this device's key but it couldn't be read, and a new one was
//          made. The next start tries again, and no backup writes over the one on the card
// NVS is erased half way through "everything", marks and all: WIPE_MARK on flash stands
// in for them until they are written again.
static uint8_t s_fresh = 0;
static const char* const WIPE_MARK = "/wipe.now";
static uint8_t freshMark(const char* k) {
  Preferences p;
  if (!p.begin("inw-fresh", true)) return 0;
  const uint8_t v = p.getUChar(k, 0);
  p.end();
  return v;
}
static void setFreshMark(const char* k, uint8_t v) {
  Preferences p;
  if (!p.begin("inw-fresh", false)) return;
  if (v) p.putUChar(k, v); else p.remove(k);
  p.end();
}
uint8_t cardFromBefore() { return freshMark("card"); }

// What goes when the keys are kept, besides MeshCore's /bl/<key> files (each
// contact's last advert, one file per contact). Everything takes the whole store.
static const char* const WIPE_DATA[] = {
  "/contacts3", "/contacts3.bak", "/contacts3.tmp", "/channels2", "/channels2.bak", "/channels2.tmp",
  "/hist.log", "/hist.tmp", "/hist.keep.log", "/hist_read.bin", "/hist_route.bin", "/hist_region.bin", "/regions.bin", "/chregion.bin"};
static const char* const WIPE_REST[] = {"/prefs.json", "/identity/_main.id", "/ui.bin"};

static bool wipedAtLevel1(const char* path) {
  if (!strncmp(path, "/bl/", 4)) return true;
  for (const char* d : WIPE_DATA) if (!strcmp(path, d)) return true;
  return false;
}

bool wipeRequest(bool everything) {
  Preferences p;
  if (!p.begin("inw-fresh", false)) return false;
  const bool ok = p.putUChar("wipe", everything ? 2 : 1) == 1;
  p.end();
  return ok;
}

// ---- one listing of the store for the whole start ----------------------------------
// Asking for a file by name is a scan of the whole store (0.15 s with a file per contact,
// twice that for Arduino's open), and a start used to ask some thirty times. One pass gives
// every name, size and first page: files are then opened by that page (src/store_tidy.c),
// and one that isn't listed isn't asked for. Over once the node has read its files.
struct StoreFile { char name[33]; uint32_t size; uint16_t page; };
static std::vector<StoreFile> s_listed;      // all but /bl: MeshCore's file per contact
static bool s_scanned = false;               // s_listed is every file there was
static bool s_listedOk = false;              // ...and all is in place: nothing will be restored
#if ARDUINO_ARCH_ESP32 && !defined(INW_SIM)
extern "C" int inwStoreList(void (*fn)(const char* name, uint32_t size, uint16_t page));
extern "C" int inwStoreOpen(const char* name, uint16_t page, uint32_t* size);
extern "C" int inwStoreRead(int fh, void* buf, int len);
extern "C" void inwStoreClose(int fh);
#endif
static void noteFile(const char* name, uint32_t size, uint16_t page) {
  if (!strncmp(name, "/bl", 3) && (!name[3] || name[3] == '/')) return;
  StoreFile f;
  snprintf(f.name, sizeof(f.name), "%s%s", name[0] == '/' ? "" : "/", name);
  f.size = size;
  f.page = page;
  s_listed.push_back(f);
}
static void storeScan() {
  s_listed.clear();
  s_listedOk = false;
#if ARDUINO_ARCH_ESP32 && !defined(INW_SIM)
  s_scanned = inwStoreList(noteFile) != 0;
#else
  File root = SPIFFS.open("/");
  for (File f = root.openNextFile(); f; f = root.openNextFile()) noteFile(f.path(), f.size(), 0);
  s_scanned = true;
#endif
}
static const StoreFile* listed(const char* path) {
  for (const auto& f : s_listed) if (!strcmp(f.name, path)) return &f;
  return nullptr;
}
bool storeMayHave(const char* path) { return s_listedOk ? listed(path) != nullptr : SPIFFS.exists(path); }
bool storeMissing(const char* path) { return s_listedOk && !listed(path); }
void storeListingOver() {
  s_listedOk = s_scanned = false;
  std::vector<StoreFile>().swap(s_listed);
}

uint8_t wipePending() {
  Preferences p;
  if (!p.begin("inw-fresh", true) || !p.isKey("wipe")) {
    p.end();
    // No marks at all: a new device, or one whose power went right after NVS was erased.
    storeScan();
    if (s_scanned && !listed(WIPE_MARK)) return 0;
    File f = SPIFFS.open(WIPE_MARK, FILE_READ);
    const int v = f ? f.read() : 0;
    if (f) f.close();
    return v == 1 || v == 2 ? v : 0;
  }
  const uint8_t v = p.getUChar("wipe", 0);
  p.end();
  return v;
}

void wipeDryRun(bool everything) {
  Serial.printf("[wipe] dry run, %s: nothing is touched\n", everything ? "everything" : "keys kept");
  int adverts = 0, others = 0;
  {
    File root = SPIFFS.open("/");
    for (File f = root.openNextFile(); f; f = root.openNextFile()) {
      const char* path = f.path();
      if (!strncmp(path, "/bl/", 4)) { adverts++; continue; }      // a thousand of these on a busy mesh
      others++;
      Serial.printf("[wipe]   flash %-26s %7u bytes  %s\n", path, (unsigned)f.size(),
                    everything || wipedAtLevel1(path) ? "REMOVE" : "keep");
    }
  }
  Serial.printf("[wipe]   flash /bl/ (contacts' saved adverts): %d files  REMOVE\n", adverts);
  if (everything) Serial.printf("[wipe]   flash: the store is formatted (%d files in all)\n", adverts + others);
  if (sdMount()) {
    char m[48];
    for (const char* d : WIPE_DATA) { snprintf(m, sizeof(m), "/inw%s", d); if (SD.exists(m)) Serial.printf("[wipe]   sd    %-26s REMOVE\n", m); }
    for (const char* d : WIPE_REST) { snprintf(m, sizeof(m), "/inw%s", d); if (SD.exists(m)) Serial.printf("[wipe]   sd    %-26s %s\n", m, everything ? "REMOVE" : "keep"); }
    Serial.println("[wipe]   sd    exports, dated backups, other firmware's folders: left alone");
  } else Serial.println("[wipe]   no sd card");
  Serial.println(everything ? "[wipe]   settings storage: all of it (saved wi-fi, settings, the safety copies)"
                            : "[wipe]   settings storage: the channels' safety copy and the per-chat notification rules");
}

// Removes the store's files one at a time: all of them, or only what "start fresh"
// clears. Names are collected a batch at a time first, because removing while
// listing skips entries. Returns how many went.
static int wipeFiles(bool all, void (*progress)(int done, int total)) {
  int total = 0;
  {
    File root = SPIFFS.open("/");
    for (File f = root.openNextFile(); f; f = root.openNextFile()) if (all || wipedAtLevel1(f.path())) total++;
  }
  static char names[64][40];
  int gone = 0;
  for (int pass = 0; pass < 200 && gone < total; pass++) {
    int n = 0;
    {
      File root = SPIFFS.open("/");
      for (File f = root.openNextFile(); f && n < 64; f = root.openNextFile())
        if (all || wipedAtLevel1(f.path())) strlcpy(names[n++], f.path(), sizeof(names[0]));
    }
    int removed = 0;
    for (int i = 0; i < n; i++) {
      if (SPIFFS.remove(names[i])) removed++;
      if (progress && (gone + removed) % 10 == 0) progress(gone + removed, total);
    }
    gone += removed;
    if (!removed) break;             // nothing would come off: don't go round forever
  }
  return gone;
}

void wipeNow(uint8_t level, void (*progress)(int done, int total)) {
  const uint32_t t0 = millis();
  int gone = 0;
  // Everything: a format leaves nothing behind, whatever it was called. Keys kept:
  // file by file, which with a thousand contacts is a thousand small files and a
  // few minutes on this SPIFFS.
  if (level >= 2 && SPIFFS.format()) gone = -1;
  else gone = wipeFiles(level >= 2, progress);
  // Our own mirror of the same things on the card: left there, the next start would
  // put them straight back.
  bool cardClean = false;
  if (sdMount()) {
    cardClean = true;
    auto drop = [&](const char* d) {
      char m[56];
      for (const char* end : {"", ".old", ".new"}) {      // and what a cut-short copy leaves
        snprintf(m, sizeof(m), "/inw%s%s", d, end);
        if (SD.exists(m)) { SD.remove(m); if (SD.exists(m)) cardClean = false; }
      }
    };
    for (const char* d : WIPE_DATA) drop(d);
    if (level >= 2) for (const char* d : WIPE_REST) drop(d);
    if (!sdMounted()) cardClean = false;
  }
  Preferences p;
  if (level >= 2) {
    File f = SPIFFS.open(WIPE_MARK, FILE_WRITE);
    if (f) { f.write(level); f.close(); }
    nvs_flash_erase();               // settings, saved Wi-Fi, phone pairings, the safety copies
    nvs_flash_init();
  } else {
    if (p.begin("inw-keep", false)) { p.remove("ch"); p.end(); }        // the channels' safety copy
    if (p.begin("inw-notify", false)) { p.clear(); p.end(); }            // rules for chats that are gone
    if (p.begin("inw-match", false)) { p.clear(); p.end(); }             // games with contacts that are gone
    if (p.begin("inw-field", false)) { p.remove("sosch"); p.remove("sossec"); p.end(); }     // the SOS channel was one of them
  }
  // Last, so a wipe cut short by the power is simply done again on the next start.
  if (p.begin("inw-fresh", false)) {
    p.putUChar("fresh", level);
    p.putUChar("noimp", 1);
    p.putUChar("card", cardClean ? 0 : 1);
    if (level >= 2) SPIFFS.remove(WIPE_MARK);
    p.putUChar("wipe", 0);
    p.end();
  }
  if (gone < 0) Serial.printf("[wipe] everything: store formatted in %lums\n", (unsigned long)(millis() - t0));
  else Serial.printf("[wipe] %s: %d files removed in %lums\n", level >= 2 ? "everything" : "contacts, channels and messages (keys kept)",
                     gone, (unsigned long)(millis() - t0));
}

static bool s_cardOld = false;     // the card's backups are from before a reset ("card" above)

// Restore order for a store file: our own flash copy, our SD mirror, then
// Wadamesh's store on the card. Returns a label for what was used, or null.
// backups false (the store was emptied on purpose): a save that was cut short is
// still finished, but nothing is brought back.
static const char* restoreStore(const char* name, size_t rec, bool backups = true) {
  char live[32], bak[40], mine[40], wada[48];
  snprintf(live, sizeof(live), "/%s", name);
  // A save writes <name>.tmp and then swaps it in. With the live file present the
  // .tmp is a save that never finished; without it, the swap was cut short.
  char tmp[40];
  snprintf(tmp, sizeof(tmp), "/%s.tmp", name);
  if (SPIFFS.exists(tmp)) {
    if (!SPIFFS.exists(live) && validStore(SPIFFS, tmp, rec)) {
      SPIFFS.rename(tmp, live);
      return "finished save";
    }
    SPIFFS.remove(tmp);
  }
  if (validStore(SPIFFS, live, rec) || !backups) return nullptr;
  snprintf(bak, sizeof(bak), "/%s.bak", name);
  if (validStore(SPIFFS, bak, rec) && copyFile(SPIFFS, bak, SPIFFS, live)) return "flash backup";
  if (s_cardOld || !sdMount()) return nullptr;
  snprintf(mine, sizeof(mine), "/inw/%s", name);
  if (validStore(SD, mine, rec) && copyFile(SD, mine, SPIFFS, live)) return "sd mirror";
  snprintf(wada, sizeof(wada), "/meshcomod/%s", name);
  if (validStore(SD, wada, rec) && copyFile(SD, wada, SPIFFS, live)) return "wadamesh sd";
  return nullptr;
}

static bool identityFromHex(const char* prvHex, const char* pubHex) {
  if (!prvHex || strlen(prvHex) != 128 || !pubHex || strlen(pubHex) != 64) return false;
  uint8_t buf[96];
  if (!mesh::Utils::fromHex(buf, 64, prvHex) || !mesh::Utils::fromHex(buf + 64, 32, pubHex)) return false;
  mesh::LocalIdentity id;
  id.readFrom(buf, sizeof(buf));
  memset(buf, 0, sizeof(buf));
  IdentityStore store(SPIFFS, "/identity");
  return store.save("_main", id);
}

struct PsramAllocator : ArduinoJson::Allocator {
  void* allocate(size_t n) override {
    void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
  }
  void deallocate(void* p) override { free(p); }
  void* reallocate(void* p, size_t n) override {
    void* q = heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return q ? q : realloc(p, n);
  }
};
static PsramAllocator s_alloc;

// ---- NVS safety copy ------------------------------------------------------------
// NVS sits where it is in every partition layout this firmware has used, so the
// small essentials kept there survive a layout change even with no SD card:
// the identity (keys), channels and mesh prefs. Contacts are too big for NVS;
// they come back from SD or refill from adverts.
static const struct { const char* key; const char* path; size_t max; } KEEP[] = {
  {"id", "/identity/_main.id", 256},
  {"ch", "/channels2", 40 * CHANNEL_REC},
  {"pr", "/prefs.json", 4096},
};

static SemaphoreHandle_t s_keepMx = nullptr;      // one at a time: a backup calls this too
void keepEssentials() {
  if (!s_keepMx) s_keepMx = xSemaphoreCreateMutex();
  xSemaphoreTake(s_keepMx, portMAX_DELAY);
  struct Give { ~Give() { xSemaphoreGive(s_keepMx); } } give;
  Preferences p;
  if (!p.begin("inw-keep", false)) return;
  static uint8_t buf[4096], old[4096];
  for (const auto& k : KEEP) {
    File f = SPIFFS.open(k.path, FILE_READ);
    if (!f) continue;
    const size_t n = f.size();
    if (!n || n > k.max || n > sizeof(buf)) { f.close(); continue; }
    const size_t got = f.read(buf, n);
    f.close();
    if (got != n) continue;
    // Only write when it changed: NVS is flash too.
    if (p.getBytesLength(k.key) == n && p.getBytes(k.key, old, n) == n && !memcmp(old, buf, n)) continue;
    p.putBytes(k.key, buf, n);
  }
  p.end();
}

// A save the background writer gave up on (flash full, or it wouldn't write): MeshCore
// takes it as done, so what changed stayed in memory only until the next change. Said in
// the log, and tried again after 3 minutes.
static uint8_t s_failed = 0;             // 1 contacts, 2 channels, 4 settings, 8 the copy of the screen's settings
static uint8_t s_fails[4] = {0};         // failures in a row, a file at a time: small files still fit where contacts don't
static uint8_t s_failTell = 0;           // the ones to say out loud, same bits
static uint32_t s_saveFailedAt = 0;
static int savedFile(const char* path) {
  return !strcmp(path, "/contacts3") ? 0 : !strcmp(path, "/channels2") ? 1 : !strcmp(path, "/prefs.json") ? 2 : !strcmp(path, "/ui.bin") ? 3 : -1;
}
void inwStoreFailed(const char* path) {
  logs.add(LOG_WARN, "not saved: %s, trying again", path);
  const int f = savedFile(path);
  if (f < 0) return;
  s_failed |= 1 << f;
  if (f == 3) UiSettings::mirrorFailed();
  s_saveFailedAt = millis();
  // Once is tried again without a word. Twice, and whoever carries it should know: a pager
  // went on for days with its contacts not being saved, and only the log said so.
  if (s_fails[f] < 255) s_fails[f]++;
  if (s_fails[f] >= 2) s_failTell |= 1 << f;
}
static void retryFailedSaves() {
  if (s_failTell && app::animationsOk()) {     // the screen is on
    const uint8_t f = s_failTell;
    s_failTell = 0;
    nav.toast(f & 1 ? "contacts could not be saved: storage is full" : f & 2 ? "channels could not be saved: storage is full"
                                                                            : "settings could not be saved: storage is full", 6000);
  }
  if (!s_failed || !g_node || millis() - s_saveFailedAt < 180000) return;
  const uint8_t f = s_failed;
  s_failed = 0;
  if (f & 1) g_node->saveContactsNow();
  if (f & 2) g_node->saveChannelsNow();
  if (f & 4) g_node->savePrefsNow();
  if (f & 8) ui_settings.saveMirror();
}

static volatile bool s_keepDue = false;
static volatile bool s_keepRunning = false;
static volatile uint8_t s_mirrorCheck = 0;   // /ui.bin: 1 to be looked at, 2 to be written
static void keepTask(void*) {
  const uint32_t t0 = millis();
  keepEssentials();
  static bool told = false;               // here, not at start-up: counting takes 0.8 s
  if (!told) {
    told = true;
    logs.add(LOG_INFO, "flash store %u/%u kB", (unsigned)(SPIFFS.usedBytes() / 1024), (unsigned)(SPIFFS.totalBytes() / 1024));
  }
  if (s_mirrorCheck == 1) s_mirrorCheck = ui_settings.mirrorSame() ? 0 : 2;
  if (millis() - t0 > 1000) Serial.printf("[keep] safety copy took %lums (background)\n", (unsigned long)(millis() - t0));
  s_keepRunning = false;
  crashnote::ending();
  vTaskDelete(nullptr);
}
void keepEssentialsSoon() { s_keepDue = true; }
void keepEssentialsIfDue() {
  retryFailedSaves();
  if (s_mirrorCheck == 2) { s_mirrorCheck = 0; ui_settings.saveMirror(); }
  // In a task: opening three files waits for whatever the background writer is doing, and
  // from the loop that stood the whole device still (17 s, measured on a T-Deck with a
  // full store). Not in the first half minute, when the first screens are being drawn.
  if (!s_keepDue || s_keepRunning || millis() < 30000) return;
  if (!s_keepMx) s_keepMx = xSemaphoreCreateMutex();
  s_keepDue = false;
  s_keepRunning = true;
  if (xTaskCreatePinnedToCore(keepTask, "keep", 5120, nullptr, 1, nullptr, 0) != pdPASS) { s_keepRunning = false; s_keepDue = true; }
}

static bool restoreFromKeep(const char* key, const char* path) {
  Preferences p;
  if (!p.begin("inw-keep", true)) return false;
  const size_t n = p.getBytesLength(key);
  static uint8_t buf[4096];
  bool ok = false;
  if (n && n <= sizeof(buf) && p.getBytes(key, buf, n) == n) {
    if (!strncmp(path, "/identity/", 10) && !SPIFFS.exists("/identity")) SPIFFS.mkdir("/identity");
    File f = SPIFFS.open(path, FILE_WRITE);
    if (f) { ok = f.write(buf, n) == n; f.close(); }
  }
  p.end();
  return ok;
}

// The name of a file of the store for the C library.
void inwStoreFull(char* out, size_t cap, const char* path) { snprintf(out, cap, "/spiffs%s", path); }

uint8_t* storeSlurp(const char* path, size_t& len) {
  len = 0;
#if ARDUINO_ARCH_ESP32 && !defined(INW_SIM)
  // By the page the listing gave; a file that has moved since is looked up by name below.
  if (const StoreFile* e = listed(path)) {
    uint32_t n = 0;
    if (const int fh = inwStoreOpen(path, e->page, &n)) {
      uint8_t* b = (uint8_t*)ps_malloc(n);
      size_t got = 0;
      while (b && got < n) {
        const int r = inwStoreRead(fh, b + got, (int)min((size_t)n - got, (size_t)16384));
        if (r <= 0) break;
        got += r;
      }
      inwStoreClose(fh);
      if (b && got == n) { len = n; return b; }
      free(b);
    }
  }
  if (storeMissing(path)) return nullptr;
  char full[80];
  inwStoreFull(full, sizeof(full), path);
  const int fd = ::open(full, O_RDONLY);
  if (fd < 0) return nullptr;
  struct stat st;
  const size_t n = fstat(fd, &st) == 0 && st.st_size > 0 ? (size_t)st.st_size : 0;
  uint8_t* b = n ? (uint8_t*)ps_malloc(n) : nullptr;
  size_t got = 0;
  while (b && got < n) {
    const ssize_t r = ::read(fd, b + got, min(n - got, (size_t)16384));
    if (r <= 0) break;
    got += r;
  }
  ::close(fd);
  if (b && got == n) { len = n; return b; }
  free(b);
#endif
  return nullptr;
}

// Two records with the same secret are the same channel, whatever they're
// named; old restores can bring copies back. Keep the first of each.
static uint8_t dedupeChannels() {
  static uint8_t recs[MAX_GROUP_CHANNELS * CHANNEL_REC];
  StoreReader f("/channels2");
  if (!f || f.size() % CHANNEL_REC) return 0;
  const size_t n = f.size() / CHANNEL_REC;
  if (!n || n > MAX_GROUP_CHANNELS) return 0;
  const size_t got = f.read(recs, n * CHANNEL_REC);
  f.close();
  if (got != n * CHANNEL_REC) return 0;

  const size_t SECRET = 36;            // 4 unused + 32 name, then the 32-byte secret
  static const uint8_t EMPTY[32] = {};
  size_t keep = 0;
  uint8_t dropped = 0, empty = 0;
  for (size_t i = 0; i < n; i++) {
    const uint8_t* rec = recs + i * CHANNEL_REC;
    bool dup = false;
    for (size_t k = 0; k < keep && !dup; k++) dup = !memcmp(recs + k * CHANNEL_REC + SECRET, rec + SECRET, 32);
    // MeshCore saves its unused slots too. They are no reason to rewrite the file, which
    // used to happen after every channel save.
    if (!memcmp(rec + SECRET, EMPTY, 32)) { empty++; continue; }
    if (dup) { dropped++; continue; }
    if (keep != i) memmove(recs + keep * CHANNEL_REC, rec, CHANNEL_REC);
    keep++;
  }
  if (!dropped) return 0;
  // Beside it and swapped in, as every other save: written in place, a power cut here lost
  // channels. restoreStore() finishes a swap that was cut short.
  if (!keep) return 0;
  File w = SPIFFS.open("/channels2.tmp", FILE_WRITE);
  if (!w) return 0;
  bool ok = w.write(recs, keep * CHANNEL_REC) == keep * CHANNEL_REC;
  w.close();
  ok = ok && fileSize(SPIFFS, "/channels2.tmp") == keep * CHANNEL_REC;
  if (!ok) { SPIFFS.remove("/channels2.tmp"); return 0; }
  SPIFFS.remove("/channels2");
  ok = SPIFFS.rename("/channels2.tmp", "/channels2");
  logs.add(LOG_WARN, "channels: removed %u duplicate%s", dropped, dropped == 1 ? "" : "s");
  return ok ? dropped : 0;
}

void importBeforeNode(char* report, size_t cap) {
  report[0] = 0;
  size_t w = 0;
  // One pass over the store. On this 8 MB SPIFFS every exists()/open() by name
  // scans the whole partition, and a normal boot used to ask a dozen of them
  // (~2.6 s) only to find everything already in place. If this listing shows
  // every store present and whole, with no half-finished save, skip all of it.
  // Anything missing or odd falls through to the full restore below, unchanged.
  long szContacts = -1, szChannels = -1, szPrefs = -1, szHist = -1, szId = -1;
  bool leftovers = false, uiWins = false;
  const uint32_t t0 = millis();
  char sideTmp[6][40];                        // five of them there are
  int nSide = 0;
  if (!s_scanned) storeScan();                 // wipePending() has usually just done it
  for (const auto& f : s_listed) {
    const char* p = f.name;
    const long sz = (long)f.size;
    if (sz > 16384) Serial.printf("[store] %s %u kB\n", p, (unsigned)(sz / 1024));
    if (!strcmp(p, "/contacts3")) szContacts = sz;
    else if (!strcmp(p, "/channels2")) szChannels = sz;
    else if (!strcmp(p, "/prefs.json")) szPrefs = sz;
    else if (!strcmp(p, "/hist.log")) szHist = sz;
    else if (!strcmp(p, "/identity/_main.id")) szId = sz;
    else if (!strcmp(p, "/ui.win")) uiWins = true;
    else if (strstr(p, ".tmp")) {
      // A history side file (read marks, routes, regions) left half-swapped by the
      // background writer is not damage: it used to force the full restore check on
      // EVERY boot (~4 s on a T-Deck with 2000 contacts, 2026-12-03). Settle it here:
      // the old copy still there = the new one never landed, drop it; old copy gone =
      // the writer had finished it and only the rename was missed, swap it in.
      // These files are only written after history.begin(), so nothing is mid-write.
      const bool side = !strncmp(p, "/hist_", 6) || !strcmp(p, "/regions.bin.tmp") || !strcmp(p, "/chregion.bin.tmp");
      if (side && nSide < 6) strlcpy(sideTmp[nSide++], p, sizeof(sideTmp[0]));
      else leftovers = true;
    }
  }
  for (int i = 0; i < nSide; i++) {
    char base[40];
    strlcpy(base, sideTmp[i], sizeof(base));
    char* dot = strstr(base, ".tmp");
    if (dot) *dot = 0;
    const bool settled = SPIFFS.exists(base) ? SPIFFS.remove(sideTmp[i]) : SPIFFS.rename(sideTmp[i], base);
    Serial.printf("[store] leftover %s %s\n", sideTmp[i], settled ? "settled" : "would not settle");
    if (!settled) leftovers = true;
  }
  if (nSide) storeScan();                      // those have moved: the listing again
  // Only now, not right after load(): with NVS stuck on older settings (/ui.win) the copy
  // on flash is the good one, and writing NVS's over it lost the change (GitHub #17).
  if (uiWins && ui_settings.adoptMirror()) logs.add(LOG_WARN, "settings: nvs is stuck, flash copy used");
  else if (ui_settings.cameFromNvs()) s_mirrorCheck = 1;   // later, in the background (keepTask)
  // The key sits in /identity/; if the listing shows that as a folder rather
  // than the file, ask for the one file by name.
  if (szId < 0) szId = (long)fileSize(SPIFFS, "/identity/_main.id");
  const bool filled =
      szContacts >= (long)CONTACT_REC && szContacts % CONTACT_REC == 0 &&
      szChannels >= (long)CHANNEL_REC && szChannels % CHANNEL_REC == 0 &&
      szPrefs > 0 && szId >= 96;
  const bool whole = !leftovers && filled && szHist >= 0;
  // Emptied on purpose by the installer (dataio.h): until there are contacts and
  // channels on flash again, an empty store is not damage and nothing is put back.
  {
    Preferences p;
    if (p.begin("inw-fresh", true)) { s_fresh = p.getUChar("fresh", 0); p.end(); }
    if (s_fresh && filled) {
      if (p.begin("inw-fresh", false)) { p.putUChar("fresh", 0); p.end(); }
      s_fresh = 0;
    }
  }
  const bool backups = !s_fresh;
  s_cardOld = freshMark("card") == 1;
  // The key on the card couldn't be read last time: once more, now.
  if (backups && !s_cardOld && freshMark("key") && sdMount()) {
    const bool there = SD.exists("/inw/identity/_main.id");
    const bool got = there && copyFile(SD, "/inw/identity/_main.id", SPIFFS, "/identity/_main.id") >= 96;
    if (got) logs.add(LOG_WARN, "identity restored from the sd card");
    if (got) setFreshMark("key", 0);
  }
  s_listedOk = whole && s_scanned;
  if (whole) {
    uint8_t d = dedupeChannels();
    Serial.printf("[store] all present, restore skipped (%lums)\n", (unsigned long)(millis() - t0));
    if (d) { snprintf(report, cap, "channels<-duplicates removed "); logs.add(LOG_INFO, "channels restored from duplicates removed"); }
    return;
  }
  storeListingOver();                          // files are about to be put back
  Serial.printf("[store] something missing or unfinished, full restore check (%lums)\n", (unsigned long)(millis() - t0));
  auto note = [&](const char* what, const char* from) {
    if (from && w < cap) w += snprintf(report + w, cap - w, "%s<-%s ", what, from);
    if (from) logs.add(LOG_INFO, "%s restored from %s", what, from);
  };
  if (!backups) {
    Serial.printf("[store] started fresh (%s): nothing is restored from backups\n", s_fresh >= 2 ? "everything" : "keys kept");
    if (w < cap) w += snprintf(report + w, cap - w, "started fresh ");
  }
  note("contacts", restoreStore("contacts3", CONTACT_REC, backups));
  // The copy in NVS follows every save; the ones on flash and card are from the last backup.
  const char* chFrom = nullptr;
  if (backups && !validStore(SPIFFS, "/channels2", CHANNEL_REC) && !validStore(SPIFFS, "/channels2.tmp", CHANNEL_REC) &&
      restoreFromKeep("ch", "/channels2")) chFrom = "safety copy";
  if (!chFrom) chFrom = restoreStore("channels2", CHANNEL_REC, backups);
  if (backups && !chFrom && !validStore(SPIFFS, "/channels2", CHANNEL_REC) && restoreFromKeep("ch", "/channels2")) chFrom = "safety copy";
  note("channels", chFrom);
  if (dedupeChannels()) note("channels", "duplicates removed");

  // Mesh prefs, message history: from the SD mirror, then (prefs only) NVS.
  // After "reset everything" the old name and radio settings stay gone.
  if (s_fresh < 2 && !SPIFFS.exists("/prefs.json")) {
    const char* from = nullptr;
    if (fileSize(SPIFFS, "/prefs.json.tmp") > 2 && SPIFFS.rename("/prefs.json.tmp", "/prefs.json")) from = "finished save";
    else if (restoreFromKeep("pr", "/prefs.json")) from = "safety copy";
    else if (!s_cardOld && sdMount() && fileSize(SD, "/inw/prefs.json") && copyFile(SD, "/inw/prefs.json", SPIFFS, "/prefs.json")) from = "sd mirror";
    note("settings", from);
  }
  // Channels' region scopes (regions.h): read after this, so restored first.
  if (backups && !s_cardOld && !SPIFFS.exists("/chregion.bin") && sdMount() && fileSize(SD, "/inw/chregion.bin") &&
      copyFile(SD, "/inw/chregion.bin", SPIFFS, "/chregion.bin")) note("channel regions", "sd mirror");
  if (backups && !s_cardOld && !SPIFFS.exists("/regions.bin") && sdMount() && fileSize(SD, "/inw/regions.bin"))
    copyFile(SD, "/inw/regions.bin", SPIFFS, "/regions.bin");
  if (backups && !s_cardOld && !SPIFFS.exists("/hist.log") && sdMount() && fileSize(SD, "/inw/hist.log")) {
    if (copyFile(SD, "/inw/hist.log", SPIFFS, "/hist.log")) note("messages", "sd mirror");
    if (fileSize(SD, "/inw/hist_read.bin")) copyFile(SD, "/inw/hist_read.bin", SPIFFS, "/hist_read.bin");
  }

  // After "reset everything" no old key comes back from anywhere: the node makes a new one.
  if (s_fresh < 2 && !SPIFFS.exists("/identity/_main.id")) {
    const char* from = nullptr;
    // Our own copy first: a card from another device would bring that one's key.
    if (restoreFromKeep("id", "/identity/_main.id") && fileSize(SPIFFS, "/identity/_main.id") >= 96) from = "safety copy";
    const bool onCard = !from && !s_cardOld && sdMount() && SD.exists("/inw/identity/_main.id");
    for (int i = 0; onCard && !from && i < 3; i++)
      if (sdMount() && copyFile(SD, "/inw/identity/_main.id", SPIFFS, "/identity/_main.id") >= 96) from = "sd mirror";
#if defined(SEED_PRV64_HEX)
    if (!from && identityFromHex(SEED_PRV64_HEX, SEED_PUB_HEX)) from = "built-in key";
#endif
    if (!from && !s_cardOld && sdMount() && fileSize(SD, "/meshcomod/identity/_main.id") >= 96 &&
        copyFile(SD, "/meshcomod/identity/_main.id", SPIFFS, "/identity/_main.id")) from = "wadamesh sd";
    if (!from && !s_cardOld && sdMount() && SD.exists(JSON_PATH)) {
      File f = SD.open(JSON_PATH, FILE_READ);
      JsonDocument filter;
      filter["public_key"] = true; filter["private_key"] = true;
      JsonDocument doc(&s_alloc);
      if (f && !deserializeJson(doc, f, DeserializationOption::Filter(filter)) &&
          identityFromHex(doc["private_key"] | "", doc["public_key"] | "")) from = "json export";
      if (f) f.close();
    }
    // A card is in but gave no key: it may only have failed to read. Looked at again on
    // every start until a backup finds there really is none on it.
    if (!from && !s_cardOld && s_state != SD_NONE) { setFreshMark("key", 1); logs.add(LOG_INFO, "no key on the sd card, or it won't read"); }
    note("identity", from);
  }
}

static bool isDefaultName(const char* name, const uint8_t* pub) {
  char hex[10];
  mesh::Utils::toHex(hex, pub, 4);
  return !strcmp(name, hex) || !strcmp(name, "NONAME") || !name[0];
}

static int32_t coord(JsonVariantConst v) {
  if (v.is<const char*>()) return (int32_t)lround(atof(v.as<const char*>()) * 1e6);
  if (v.is<double>()) return (int32_t)lround(v.as<double>() * 1e6);
  return 0;
}

// Pull contacts/channels out of a MeshCore JSON export into the live node.
// Existing entries are left alone; returns how many were added.
static uint16_t mergeJson(JsonDocument& doc, uint16_t& chans) {
  uint16_t added = 0;
  chans = 0;
  for (JsonObjectConst ch : doc["channels"].as<JsonArrayConst>()) {
    const char* name = ch["name"] | "";
    const char* sec = ch["secret"] | "";
    uint8_t s[16];
    if (!name[0] || strlen(sec) != 32 || !mesh::Utils::fromHex(s, 16, sec)) continue;
    if (g_node->addChannelNamed(name, s)) chans++;
  }
  for (JsonObjectConst c : doc["contacts"].as<JsonArrayConst>()) {
    const char* pk = c["public_key"] | "";
    uint8_t pub[32];
    if (strlen(pk) != 64 || !mesh::Utils::fromHex(pub, 32, pk)) continue;
    if (g_node->contact(pub)) continue;
    ContactInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.id = mesh::Identity(pub);
    strlcpy(ci.name, c["name"] | "", sizeof(ci.name));
    ci.type = c["type"] | 1;
    ci.flags = c["flags"] | 0;
    ci.out_path_len = OUT_PATH_UNKNOWN;
    ci.last_advert_timestamp = c["last_advert"] | 0;
    ci.lastmod = c["last_modified"] | 0;
    ci.gps_lat = coord(c["latitude"]);
    ci.gps_lon = coord(c["longitude"]);
    if (!ci.type || !ci.name[0]) continue;
    if (!g_node->addContact(ci)) break;          // table full
    added++;
  }
  if (added) g_node->saveContactsNow();
  return added;
}

void importPrefsAfterNode(char* report, size_t cap) {
  report[0] = 0;
  if (!g_node) return;
  NodePrefs& p = g_node->prefs();
  const bool needPrefs = !(ui_settings.importDone & 2) && isDefaultName(p.node_name, g_node->self_id.pub_key);
  bool needChans = true;
  {
    int named = 0;
    for (int i = 0; i < MAX_GROUP_CHANNELS; i++) { ChannelDetails ch; if (g_node->getChannel(i, ch) && ch.name[0]) named++; }
    needChans = named <= 1;
  }
  const bool needContacts = g_node->getNumContacts() == 0;
  if (!needPrefs && !needChans && !needContacts) return;
  // Started fresh from the installer: an export on the card would bring straight back
  // what was just cleared. Settings > Backups still imports it when asked.
  {
    Preferences np;
    bool noimp = false;
    if (np.begin("inw-fresh", true)) { noimp = np.getUChar("noimp", 0); np.end(); }
    if (noimp) return;
  }

  size_t w = 0;
  if (sdMount() && SD.exists(JSON_PATH)) {
    File f = SD.open(JSON_PATH, FILE_READ);
    JsonDocument doc(&s_alloc);
    if (f && !deserializeJson(doc, f)) {
      // Only take a file that is this device's own export.
      uint8_t pub[32];
      const char* pk = doc["public_key"] | "";
      const bool mine = strlen(pk) == 64 && mesh::Utils::fromHex(pub, 32, pk) &&
                        !memcmp(pub, g_node->self_id.pub_key, 32);
      if (mine && needPrefs) {
        strlcpy(p.node_name, doc["name"] | p.node_name, sizeof(p.node_name));
        JsonObjectConst r = doc["radio_settings"];
        if (!r.isNull()) {
          const float fq = r["frequency"] | 0.0f;
          const float bw = r["bandwidth"] | 0.0f;
          // Exports disagree on units (MHz vs kHz, kHz vs Hz); normalise.
          if (fq > 100 && fq < 1100) p.freq = fq; else if (fq > 100000) p.freq = fq / 1000.0f;
          if (bw > 5 && bw <= 500) p.bw = bw; else if (bw > 5000) p.bw = bw / 1000.0f;
          p.sf = constrain((int)(r["spreading_factor"] | p.sf), 5, 12);
          p.cr = constrain((int)(r["coding_rate"] | p.cr), 5, 8);
          p.tx_power_dbm = constrain((int)(r["tx_power"] | p.tx_power_dbm), -9, 22);
        }
        JsonObjectConst pos = doc["position_settings"];
        if (!pos.isNull()) {
          p.node_lat = coord(pos["latitude"]) / 1e6;
          p.node_lon = coord(pos["longitude"]) / 1e6;
          sensors.node_lat = p.node_lat; sensors.node_lon = p.node_lon;
        }
        g_node->savePrefsNow();
        g_node->applyRadio();
        w += snprintf(report + w, cap - w, "prefs<-json ");
      }
      if (mine && (needChans || needContacts)) {
        uint16_t ch = 0;
        const uint16_t n = mergeJson(doc, ch);
        if (w < cap) w += snprintf(report + w, cap - w, "+%u contacts +%u chans ", n, ch);
      }
    }
    if (f) f.close();
  }
#if defined(SEED_NAME)
  if (needPrefs && isDefaultName(p.node_name, g_node->self_id.pub_key)) {
    strlcpy(p.node_name, SEED_NAME, sizeof(p.node_name));
    g_node->savePrefsNow();
  }
#endif
  ui_settings.importDone |= 3;
  ui_settings.save();
  if (report[0]) logs.add(LOG_INFO, "import: %s", report);
}

const char* importJsonNow() {
  static char msg[48];
  if (!g_node) return "node not running";
  if (!sdMount()) return "no sd card";
  if (!SD.exists(JSON_PATH)) return "no meshcore-backup.json on sd";
  File f = SD.open(JSON_PATH, FILE_READ);
  JsonDocument doc(&s_alloc);
  const bool ok = f && !deserializeJson(doc, f);
  if (f) f.close();
  if (!ok) return "export file unreadable";
  uint16_t ch = 0;
  const uint16_t n = mergeJson(doc, ch);
  snprintf(msg, sizeof(msg), "added %u contacts, %u channels", n, ch);
  return msg;
}

// ---- recovering contacts ---------------------------------------------------------------
// Adds every contact in a store-format file (152-byte /contacts3 records) that the
// node doesn't already have. Nothing is removed or overwritten, so it is safe to run
// against any backup, old or new.
static uint16_t mergeStoreFile(fs::FS& fs, const char* path, uint16_t& seen) {
  seen = 0;
  if (!g_node || !validStore(fs, path, CONTACT_REC)) return 0;
  File f = fs.open(path, FILE_READ);
  if (!f) return 0;
  uint8_t r[CONTACT_REC];
  uint16_t added = 0;
  while (f.read(r, CONTACT_REC) == CONTACT_REC) {
    seen++;
    if (g_node->contact(r)) continue;
    ContactInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.id = mesh::Identity(r);
    memcpy(ci.name, r + 32, sizeof(ci.name));
    ci.name[sizeof(ci.name) - 1] = 0;
    ci.type = r[64];
    ci.flags = r[65];
    memcpy(&ci.sync_since, r + 67, 4);
    ci.out_path_len = r[71];
    memcpy(&ci.last_advert_timestamp, r + 72, 4);
    memcpy(ci.out_path, r + 76, 64);
    memcpy(&ci.lastmod, r + 140, 4);
    memcpy(&ci.gps_lat, r + 144, 4);
    memcpy(&ci.gps_lon, r + 148, 4);
    if (!ci.type) continue;
    if (!g_node->addContact(ci)) break;          // table full
    added++;
  }
  f.close();
  return added;
}

static void listDaily(std::vector<String>& out) {
  out.clear();
  File dir = SD.open("/inw/daily");
  if (!dir) return;
  for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
    const String n = e.name();
    if (!e.isDirectory() && n.indexOf("contacts3-") >= 0) out.push_back(String("/inw/daily/") + n.substring(n.lastIndexOf('/') + 1));
    e.close();
  }
  std::sort(out.begin(), out.end());
}

const char* recoverMissingContacts() {
  static char msg[64];
  if (!g_node) return "node not running";
  const int before = g_node->getNumContacts();
  uint16_t added = 0, seen = 0;
  added += mergeStoreFile(SPIFFS, "/contacts3.bak", seen);
  if (sdMount()) {
    added += mergeStoreFile(SD, "/inw/contacts3", seen);
    std::vector<String> daily;
    listDaily(daily);
    for (const String& p : daily) added += mergeStoreFile(SD, p.c_str(), seen);
    added += mergeStoreFile(SD, "/meshcomod/contacts3", seen);
  }
  if (added) g_node->saveContactsNow();
  logs.add(LOG_INFO, "recover contacts: %d -> %d (+%u from backups)", before, g_node->getNumContacts(), added);
  snprintf(msg, sizeof(msg), added ? "recovered %u contacts" : "nothing missing from backups", added);
  return msg;
}

void storeReport() {
  auto line = [](const char* what, fs::FS& fs, const char* p) {
    const size_t s = fileSize(fs, p);
    Serial.printf("[stores] %-24s %7u bytes  %5u records%s\n", what, (unsigned)s, (unsigned)(s / CONTACT_REC),
                  s && s % CONTACT_REC ? "  (NOT a whole number of records)" : "");
  };
  Serial.printf("[stores] contacts in memory: %d\n", g_node ? g_node->getNumContacts() : -1);
  line("flash /contacts3", SPIFFS, "/contacts3");
  line("flash /contacts3.bak", SPIFFS, "/contacts3.bak");
  if (sdMount()) {
    line("sd /inw/contacts3", SD, "/inw/contacts3");
    line("sd /meshcomod/contacts3", SD, "/meshcomod/contacts3");
    std::vector<String> daily;
    listDaily(daily);
    for (const String& p : daily) line(p.c_str() + 11, SD, p.c_str());
  } else {
    Serial.println("[stores] no sd card");
  }
  Serial.printf("[stores] last sd backup: %lu\n", (unsigned long)ui_settings.lastSdBackup);
}

// Called after every successful store save. A contact list that shrinks without
// anyone forgetting contacts is how the 2026-09-16 loss looked, so a drop is logged
// loudly with both counts; small drops (forgetting a few) are normal.
// The channels, the mesh settings or the key changed on flash: bring the NVS safety
// copy up to date soon (keepEssentialsIfDue, from the loop). It used to be refreshed
// only at start-up and at the daily backup, so channels added since the last start
// were not in it - and another firmware started from a multi-boot launcher can wipe
// the store: coming back restored the channels as they were at that start.
void inwStoreSaved(const char* path, size_t bytes) {
  if (!strcmp(path, "/channels2") || !strcmp(path, "/prefs.json") || !strncmp(path, "/identity/", 10)) s_keepDue = true;
  const int f = savedFile(path);
  if (f >= 0) { s_fails[f] = 0; s_failTell &= ~(1 << f); s_failed &= ~(1 << f); }   // nothing left to say, or to try again
  if (strcmp(path, "/contacts3") != 0) return;
  static long last = -1;
  const long n = (long)(bytes / CONTACT_REC);
  if (last >= 0 && n + 5 < last) logs.add(LOG_WARN, "contacts saved: %ld, was %ld - %ld fewer", n, last, last - n);
  last = n;
}

// ---- backups -------------------------------------------------------------------
// Copies a store file over its backup unless that would throw away a lot of
// records. A torn save looks exactly like that, and the backup is the way back.
static bool mirrorStore(const char* src, fs::FS& to, const char* dst, size_t rec, bool force) {
  if (!validStore(SPIFFS, src, rec)) return false;
  const size_t have = fileSize(SPIFFS, src) / rec, kept = fileSize(to, dst) / rec;
  if (!force && kept > 10 && have < kept * 9 / 10) {
    logs.add(LOG_WARN, "kept %s backup: %u records, store has only %u", dst, (unsigned)kept, (unsigned)have);
    return false;
  }
  return copyFile(SPIFFS, src, to, dst) > 0;
}

// Flash-side last-good copies, then the SD mirror. Each step names itself on the
// progress screen.
const char* sdBackupNow(bool force) {
  if (!s_autoBackup) {               // that one has seen to it, and the safety copy has its own task
    inwStoreFlush(10000);            // copy what's on flash only once queued saves have landed
    keepEssentials();
  }
  s_copyFailed = false;
  s_progress = "backing up contacts";
  mirrorStore("/contacts3", SPIFFS, "/contacts3.bak", CONTACT_REC, force);
  s_progress = "backing up channels";
  mirrorStore("/channels2", SPIFFS, "/channels2.bak", CHANNEL_REC, force);
  uint8_t n = 0;
  const bool sd = sdMount();
  if (sd) {
    if (!SD.exists("/inw")) SD.mkdir("/inw");
    if (!SD.exists("/inw/identity")) SD.mkdir("/inw/identity");
    s_progress = "copying contacts to sd";
    if (mirrorStore("/contacts3", SD, "/inw/contacts3", CONTACT_REC, force)) n++;
    // A dated copy too, newest 7 kept. The mirror above can be replaced by a list
    // that quietly lost a few percent; a dated copy from before never is.
    if (validStore(SPIFFS, "/contacts3", CONTACT_REC)) {
      if (!SD.exists("/inw/daily")) SD.mkdir("/inw/daily");
      const time_t now = rtc_clock.getCurrentTime();
      struct tm tm;
      gmtime_r(&now, &tm);
      char dated[48];
      snprintf(dated, sizeof(dated), "/inw/daily/contacts3-%04d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
      copyFile(SPIFFS, "/contacts3", SD, dated);
      std::vector<String> daily;
      listDaily(daily);
      for (size_t i = 0; daily.size() > 7 && i < daily.size() - 7; i++) SD.remove(daily[i].c_str());
    }
    s_progress = "copying channels to sd";
    if (mirrorStore("/channels2", SD, "/inw/channels2", CHANNEL_REC, force)) n++;
    s_progress = "copying identity to sd";
    const bool older = freshMark("key") && SD.exists("/inw/identity/_main.id");
    if (freshMark("key") && !older && sdMounted()) setFreshMark("key", 0);
    if (older) n++;                   // the card's is the older, real one: left alone
    else if (fileSize(SPIFFS, "/identity/_main.id") >= 96 &&
        copyFile(SPIFFS, "/identity/_main.id", SD, "/inw/identity/_main.id")) n++;
    s_progress = "copying settings to sd";
    if (copyFile(SPIFFS, "/prefs.json", SD, "/inw/prefs.json")) n++;
    if (copyFile(SPIFFS, "/ui.bin", SD, "/inw/ui.bin")) n++;      // theme, brightness, the rest of the UI
    if (SPIFFS.exists("/chregion.bin")) copyFile(SPIFFS, "/chregion.bin", SD, "/inw/chregion.bin");   // channels' region scopes
    if (SPIFFS.exists("/regions.bin")) copyFile(SPIFFS, "/regions.bin", SD, "/inw/regions.bin");      // the regions added
    s_progress = "copying messages to sd";
    // Far fewer messages on the device than on the card: something lost them (or they
    // were cleared). The card's copy may be the only one left, so it is set aside, not
    // written over (Settings > Backups > restore messages from sd card takes the bigger).
    {
      const size_t had = fileSize(SD, "/inw/hist.log"), now = fileSize(SPIFFS, "/hist.log");
      if (had > 8192 && now < had / 2 && fileSize(SD, HIST_KEEP) < had) {
        SD.remove(HIST_KEEP);
        if (SD.rename("/inw/hist.log", HIST_KEEP))
          logs.add(LOG_WARN, "messages: %u kB on the card, %u kB here: the card's kept as hist.keep.log",
                   (unsigned)(had / 1024), (unsigned)(now / 1024));
      }
    }
    if (copyFile(SPIFFS, "/hist.log", SD, "/inw/hist.log")) n++;
    copyFile(SPIFFS, "/hist_read.bin", SD, "/inw/hist_read.bin");
  }
  s_progress = nullptr;
  inwProgress(nullptr, 0, 0);
  if (!sd) return "flash copy done, no sd card";
  if (s_autoStopped) return "stopped";        // not done: it runs again within the hour
  // Not written down as a backup: "last sd backup" stays at the last good one, and the
  // automatic one tries again in an hour.
  if (s_copyFailed || !sdMounted()) return "backup failed - sd card full?";
  if (freshMark("card") == 1) setFreshMark("card", 2);
  ui_settings.lastSdBackup = rtc_clock.getCurrentTime();
  ui_settings.save();
  static char msg[32];
  snprintf(msg, sizeof(msg), n >= 3 ? "backed up to sd (%u files)" : "backup incomplete (%u)", n);
  return msg;
}

// Once a day. Checked every few minutes so a clock that only becomes valid
// later (wifi, gps) is still honoured; without one, every 24 h of uptime.
bool inwCanSaveNow();
// How often the automatic backup runs, in hours (Settings > Backups): once a day unless
// changed. Its own NVS key, the settings blob untouched.
static int16_t s_backupHours = -1;           // -1: not read yet
uint8_t sdBackupHours() {
  if (s_backupHours < 0) {
    Preferences p;
    s_backupHours = 24;
    if (p.begin("inw-fx", true)) { s_backupHours = p.getUChar("bkhrs", 24); p.end(); }
    if (s_backupHours < 1 || s_backupHours > 24) s_backupHours = 24;
  }
  return (uint8_t)s_backupHours;
}
void setSdBackupHours(uint8_t h) {
  s_backupHours = h < 1 ? 1 : h > 24 ? 24 : h;
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putUChar("bkhrs", (uint8_t)s_backupHours); p.end(); }
}

void sdBackupTick() {
  const uint32_t EVERY = sdBackupHours() * 3600UL;
  static uint32_t next = 5UL * 60UL * 1000UL, lastRun = 0;
  if ((int32_t)(millis() - next) < 0) return;
  next = millis() + 5UL * 60UL * 1000UL;
  if (!g_node || !inwCanSaveNow()) return;   // only with the screen off, never mid-use
  const uint32_t now = rtc_clock.getCurrentTime();
  const bool clockOk = now > 1700000000UL;
  const bool due = clockOk ? (now - ui_settings.lastSdBackup >= EVERY)
                           : (!lastRun || millis() - lastRun >= EVERY * 1000UL);
  if (!due) return;
  if (lastRun && millis() - lastRun < 3600000UL) return;   // failed recently (no card): hourly at most
  if (!inwStoreFlush(0)) { next = millis() + 5000; return; }     // something is being saved: not on top of that
  lastRun = millis();
  // No card: nothing to back up to. The flash-side copy of 2000 contacts took ~2 minutes and
  // held the pager the whole time, so a key press woke the keyboard light over a blank screen.
  if (!sdMount()) return;
  s_autoBackup = true;
  inwStoreHold(true);
  const char* r = sdBackupNow(false);
  inwStoreHold(false);
  const bool stopped = s_autoStopped;
  s_autoBackup = s_autoStopped = false;
  if (stopped) { lastRun = 0; next = millis() + 15UL * 60UL * 1000UL; }
  if (stopped) logs.add(LOG_INFO, "auto backup: the screen was wanted, tries again later");
  else logs.add(LOG_INFO, "auto backup: %s", r);
}

// ---- export ----------------------------------------------------------------------
static void jsonString(File& f, const char* s) {
  f.print('"');
  for (; *s; s++) {
    const char c = *s;
    if (c == '"' || c == '\\') { f.print('\\'); f.print(c); }
    else if ((uint8_t)c < 0x20) f.printf("\\u%04x", (uint8_t)c);
    else f.print(c);
  }
  f.print('"');
}

// Is all of it there? The end of a file is only written at close(), which reports nothing.
static bool endsWith(const char* path, const char* tail) {
  const size_t n = strlen(tail);
  char got[16] = "";
  File f = SD.open(path, FILE_READ);
  const bool ok = f && n < sizeof(got) && f.size() >= n && f.seek(f.size() - n) && f.read((uint8_t*)got, n) == n && !memcmp(got, tail, n);
  if (f) f.close();
  return ok;
}

const char* exportJson() {
  static char msg[48];
  if (!g_node) return "node not running";
  if (!sdMount()) return "no sd card";
  if (!SD.exists("/inw")) SD.mkdir("/inw");
  NodePrefs& p = g_node->prefs();
  char path[80], safe[24];
  size_t k = 0;
  for (const char* s = p.node_name; *s && k < sizeof(safe) - 1; s++)
    safe[k++] = isalnum((unsigned char)*s) ? *s : '_';
  safe[k] = 0;
  snprintf(path, sizeof(path), "/inw/%s_meshcore_config_%lu.json", safe, (unsigned long)rtc_clock.getCurrentTime());
  File f = SD.open(path, FILE_WRITE);
  if (!f) return "could not write sd";

  uint8_t key[96];
  g_node->self_id.writeTo(key, sizeof(key));
  char hex[129];
  f.print("{\n  \"name\": "); jsonString(f, p.node_name);
  mesh::Utils::toHex(hex, g_node->self_id.pub_key, 32);
  f.printf(",\n  \"public_key\": \"%s\",\n", hex);
  mesh::Utils::toHex(hex, key, 64);
  memset(key, 0, sizeof(key));
  f.printf("  \"private_key\": \"%s\",\n", hex);
  memset(hex, 0, sizeof(hex));
  f.printf("  \"radio_settings\": {\"frequency\": %.4f, \"bandwidth\": %.2f, \"spreading_factor\": %u, "
           "\"coding_rate\": %u, \"tx_power\": %d},\n", p.freq, p.bw, p.sf, p.cr, p.tx_power_dbm);
  f.printf("  \"position_settings\": {\"latitude\": %.6f, \"longitude\": %.6f},\n", p.node_lat, p.node_lon);
  f.printf("  \"other_settings\": {\"manual_add_contacts\": %u, \"advert_location_policy\": %u},\n",
           p.manual_add_contacts, p.advert_loc_policy);
  f.print("  \"channels\": [");
  bool first = true;
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
    ChannelDetails ch;
    if (!g_node->getChannel(i, ch) || !ch.name[0]) continue;
    mesh::Utils::toHex(hex, ch.channel.secret, 16);
    f.print(first ? "\n    {\"name\": " : ",\n    {\"name\": ");
    jsonString(f, ch.name);
    f.printf(", \"secret\": \"%s\"}", hex);
    first = false;
  }
  f.print("\n  ],\n  \"contacts\": [");
  first = true;
  uint16_t n = 0;
  ContactsIterator it = g_node->startContactsIterator();
  ContactInfo c;
  while (it.hasNext(g_node, c)) {
    if (!c.type) continue;
    mesh::Utils::toHex(hex, c.id.pub_key, 32);
    f.print(first ? "\n    {\"type\": " : ",\n    {\"type\": ");
    f.printf("%u, \"name\": ", c.type);
    jsonString(f, c.name);
    f.printf(", \"custom_name\": null, \"public_key\": \"%s\", \"flags\": %u, \"latitude\": \"%.6f\", "
             "\"longitude\": \"%.6f\", \"last_advert\": %lu, \"last_modified\": %lu, \"out_path\": null}",
             hex, c.flags, c.gps_lat / 1e6, c.gps_lon / 1e6,
             (unsigned long)c.last_advert_timestamp, (unsigned long)c.lastmod);
    first = false;
    n++;
  }
  static const char END[] = "\n  ]\n}\n";
  f.print(END);
  f.close();
  if (!endsWith(path, END)) { SD.remove(path); return "export failed - sd card full?"; }
  snprintf(msg, sizeof(msg), "exported %u contacts to sd", n);
  return msg;
}
