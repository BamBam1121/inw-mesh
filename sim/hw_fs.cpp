// The simulated flash store and SD card: arduino-esp32 2.x's FS/SPIFFS/SD behaviour on
// files in the data folder (hw.h). Kept from the real ones, because code depends on it:
//  - SPIFFS has no folders: names are flat ("/bl/ab" is one name), at most 31 characters,
//    and opening a name that isn't there for reading gives a *folder* that is true.
//  - neither renames onto a name that exists; FAT won't create a file in a missing folder.
//  - File::write goes through a 4 kB buffer. A failed write of the last piece only shows
//    when the file is closed, and Arduino's close() doesn't report it.
//  - a cut while a FAT file is open leaves the size it had when opened (0 if it was
//    being rewritten): FatFs writes the size on close. On SPIFFS what was flushed stays.
#include <Arduino.h>
#include <SPIFFS.h>
#include <SD.h>
#include <sd_diskio.h>
#include <diskio.h>
#include <unistd.h>
#include <vector>
#include "hw.h"
#include "hw_host.h"
#include "dataio.h"

extern SdState g_simSd;          // sim_stubs.cpp: what the slot holds when there is no data folder

namespace hw {
Faults faults;
static std::string s_dev;
static uint32_t s_changes = 0, s_card = 0, s_flash = 0, s_nvs = 0, s_reads = 0;
bool nvsLoad();                  // hw_nvs.cpp

bool active() { return !s_dev.empty(); }
std::string rel(const char* sub) { return s_dev + (sub[0] ? "/" : "") + sub; }
uint32_t changes() { return s_changes; }
uint32_t cardChanges() { return s_card; }

bool begin(const char* dir, const char* dev) {
  std::string err;
  if (!host::setRoot(dir, err)) { printf("[hw] %s\n", err.c_str()); return false; }
  const std::string d = host::enc(dev);
  if (!host::safe(d) || !host::mkdirs(d + "/flash") || !host::mkdirs(d + "/sd") || !host::mkdirs(d + "/nvs")) return false;
  s_dev = d;
  return nvsLoad();
}

bool setFault(const char* kv) {
  const char* eq = strchr(kv, '=');
  if (!eq) return false;
  const std::string k(kv, eq - kv);
  const long v = atol(eq + 1);
  if (k == "cut") faults.cutAt = v;
  else if (k == "sdfail") faults.sdFailAt = v;
  else if (k == "sddead") faults.sdDeadAt = v;
  else if (k == "flashfail") faults.flashFailAt = v;
  else if (k == "flashfailn") faults.flashFailN = v;
  else if (k == "sdreadfail") faults.sdReadFailAt = v;
  else if (k == "nvsfail") faults.nvsFailAt = v;
  else if (k == "sdfree") faults.sdFree = v;
  else if (k == "flashfree") faults.flashFree = v;
  else if (k == "erase") faults.eraseHighFirst = !strcmp(eq + 1, "high");
  else if (k == "card" && !strcmp(eq + 1, "out")) faults.cardOut = true;
  else if (k == "card" && !strcmp(eq + 1, "dead")) faults.cardDead = true;
  else return false;
  return true;
}

static bool cardGone() { return faults.sdDeadAt && s_card >= faults.sdDeadAt; }

bool readable(Store s) {
  if (s != CARD) return true;
  s_reads++;
  if (faults.cardOut) { cardWaits++; return false; }        // taken out while mounted
  return !faults.cardDead && !cardGone() && !(faults.sdReadFailAt && s_reads >= faults.sdReadFailAt);
}

bool change(Store s, const char* what, const char* path) {
  s_changes++;
  static const bool trace = getenv("HW_TRACE") != nullptr;
  if (trace) printf("[hw] %u %s %s %s\n", (unsigned)s_changes, s == FLASH ? "flash" : s == CARD ? "card" : "nvs", what, path);
  if (s_changes > 200000) { printf("[hw] 200000 changes: a loop?\n"); fflush(stdout); _exit(RUNAWAY); }
  bool ok = true;
  if (s == CARD) {
    s_card++;
    ok = !faults.cardDead && !cardGone() && !(faults.sdFailAt && s_card >= faults.sdFailAt);
  } else if (s == FLASH) {
    s_flash++;
    ok = !(faults.flashFailAt && s_flash >= faults.flashFailAt && (!faults.flashFailN || s_flash < faults.flashFailAt + faults.flashFailN));
  } else if (s == NVS) {
    s_nvs++;
    ok = !(faults.nvsFailAt && s_nvs >= faults.nvsFailAt);
  }
  if (faults.cutAt && s_changes == faults.cutAt) {
    printf("[hw] power cut at change %u: %s %s\n", (unsigned)s_changes, what, path);
    // A write leaves half of itself first: FileImpl::put() asks before it writes.
    if (strcmp(what, "write")) powerCut();
    return false;
  }
  return ok;
}
static bool cutNow() { return faults.cutAt && s_changes == faults.cutAt; }

void restart() { printf("[hw] restart after %u changes\n", (unsigned)s_changes); fflush(stdout); _exit(RESTART); }

// ---- names ----------------------------------------------------------------------------------
static bool where(uint8_t store, const char* path, std::string& out) {
  if (!active() || !path || path[0] != '/') return false;
  if (store == FLASH) {
    if (strlen(path) >= 32) { printf("[hw] flash name too long: %s\n", path); return false; }
    out = rel("flash");
    if (path[1]) out += "/" + host::enc(path + 1);
    return true;
  }
  out = rel("sd/files");
  for (const char* p = path + 1; *p;) {
    const char* e = strchr(p, '/');
    const std::string n = e ? std::string(p, e - p) : std::string(p);
    if (!n.empty()) {
      if (n == "." || n == ".." || n.find_first_of("\\:*?\"<>|") != std::string::npos) { printf("[hw] REFUSED %s\n", path); return false; }
      out += "/" + host::enc(n);
    }
    p = e ? e + 1 : p + n.size();
  }
  return true;
}

static int64_t room(uint8_t store) {
  const int64_t f = store == CARD ? faults.sdFree : faults.flashFree;
  if (f < 0) return -1;
  static int64_t start[3] = {-1, -1, -1};           // what was used when the limit was first asked about
  const int64_t used = (int64_t)host::treeBytes(rel(store == CARD ? "sd/files" : "flash"));
  if (start[store] < 0) start[store] = used;
  const int64_t left = start[store] + f - used;
  return left > 0 ? left : 0;
}
}  // namespace hw

// ---- files -------------------------------------------------------------------------------------
namespace fs {
static std::vector<FileImpl*> s_writers;
struct FileImpl {
  uint8_t store = 0;
  bool dir = false, writing = false;
  std::string path, name, host;
  FILE* f = nullptr;
  std::vector<std::string> kids;
  size_t next = 0, size = 0, pos = 0;
  long atOpen = 0;               // the size a cut leaves on FAT
  std::vector<uint8_t> buf;
  static constexpr size_t BUF = 4096;

  ~FileImpl() { close(); }
  // Straight to storage. How many bytes got there.
  size_t put(const uint8_t* p, size_t n) {
    if (!n) return 0;
    if (!hw::change((hw::Store)store, "write", path.c_str())) {
      if (hw::cutNow()) { fwrite(p, 1, n / 2, f); fflush(f); hw::powerCut(); }
      return 0;
    }
    const int64_t left = hw::room(store);
    if (left >= 0 && (int64_t)n > left) n = (size_t)left;
    const size_t w = n ? fwrite(p, 1, n, f) : 0;
    fflush(f);
    size += w;
    return w;
  }
  size_t write(const uint8_t* p, size_t n) {
    size_t done = 0;
    while (n) {
      if (buf.empty() && n >= BUF) {
        const size_t c = n / BUF * BUF, w = put(p, c);
        done += w;
        if (w != c) return done;
        p += c; n -= c;
      } else {
        const size_t c = min(BUF - buf.size(), n);
        buf.insert(buf.end(), p, p + c);
        if (buf.size() == BUF && !drain()) return done;
        done += c; p += c; n -= c;
      }
    }
    return done;
  }
  bool drain() {
    if (buf.empty()) return true;
    const size_t n = buf.size(), w = put(buf.data(), n);
    buf.clear();
    return w == n;
  }
  void close() {
    if (writing) {
      if (!drain()) printf("[hw] %s: the last piece did not get written; close() says nothing\n", path.c_str());
      s_writers.erase(std::remove(s_writers.begin(), s_writers.end(), this), s_writers.end());
      writing = false;
    }
    if (f) fclose(f);
    f = nullptr;
    dir = false;
    path.clear(); name.clear();
  }
};

static std::string baseName(const std::string& p) { const size_t s = p.rfind('/'); return s == std::string::npos ? p : p.substr(s + 1); }

File FS::open(const char* path, const char* mode, bool create) {
  std::string h;
  if (!_mounted || !hw::where(_store, path, h)) return File();
  if (!hw::readable((hw::Store)_store)) return File();
  auto p = std::make_shared<FileImpl>();
  p->store = _store; p->path = path; p->name = baseName(path); p->host = h;
  const bool rd = !mode || mode[0] == 'r';
  host::Kind k = host::kind(h);
  if (_store == hw::FLASH && (k == host::NONE && rd)) k = host::IS_DIR;     // SPIFFS: any name opens as a folder
  if (k == host::IS_DIR) {
    if (!rd && _store == hw::FLASH && !path[1]) return File();
    p->dir = true;
    std::vector<std::string> names;
    if (_store == hw::CARD) { host::list(h, names); for (auto& n : names) p->kids.push_back(host::dec(n)); }
    else {
      const std::string pre = path[1] ? std::string(path + 1) + "/" : "";
      host::list(hw::rel("flash"), names);
      for (auto& n : names) { const std::string d = host::dec(n); if (d.compare(0, pre.size(), pre) == 0) p->kids.push_back(d.substr(pre.size())); }
    }
    return File(p);
  }
  if (rd) {
    if (k == host::NONE) return File();
    p->f = host::open(h, "rb");
    p->size = (size_t)host::size(h);
    return p->f ? File(p) : File();
  }
  if (_store == hw::CARD && create)
    for (const char* s = strchr(path + 1, '/'); s; s = strchr(s + 1, '/')) if (!mkdir(std::string(path, s - path).c_str())) return File();
  const bool app = mode[0] == 'a';
  // Creating or emptying it is a change; opening an existing file to add to it is not.
  if (k == host::NONE || !app) {
    if (!hw::change((hw::Store)_store, k == host::NONE ? "create" : "empty", path)) return File();
  }
  p->f = host::open(h, app ? "ab" : "wb");
  if (!p->f) return File();
  if (app && k == host::IS_FILE) p->size = (size_t)host::size(h);
  p->pos = p->size;
  p->atOpen = (long)p->size;
  p->writing = true;
  s_writers.push_back(p.get());
  return File(p);
}

bool FS::exists(const char* path) {
  std::string h;
  if (!_mounted || !hw::where(_store, path, h) || !hw::readable((hw::Store)_store)) return false;
  const host::Kind k = host::kind(h);
  return k == host::IS_FILE || (k == host::IS_DIR && _store == hw::CARD);
}
bool FS::remove(const char* path) {
  std::string h;
  if (!_mounted || !hw::where(_store, path, h) || !hw::readable((hw::Store)_store) || host::kind(h) != host::IS_FILE) return false;
  return hw::change((hw::Store)_store, "remove", path) && host::remove(h);
}
bool FS::rename(const char* a, const char* b) {
  std::string p, q;
  if (!_mounted || !hw::where(_store, a, p) || !hw::where(_store, b, q) || !hw::readable((hw::Store)_store)) return false;
  if (host::kind(p) == host::NONE || host::kind(q) != host::NONE) return false;
  return hw::change((hw::Store)_store, "rename", a) && host::rename(p, q);
}
bool FS::mkdir(const char* path) {
  std::string h;
  if (!_mounted || !hw::where(_store, path, h)) return false;
  if (_store == hw::FLASH) return host::kind(h) != host::IS_FILE;        // nothing to do, says yes
  if (!hw::readable(hw::CARD)) return false;
  const host::Kind k = host::kind(h);
  if (k != host::NONE) return k == host::IS_DIR;
  return hw::change(hw::CARD, "mkdir", path) && host::mkdir(h);
}
bool FS::rmdir(const char* path) {
  std::string h;
  if (!_mounted || _store == hw::FLASH || !hw::where(_store, path, h) || !hw::readable(hw::CARD) || host::kind(h) != host::IS_DIR) return false;
  std::vector<std::string> n;
  if (!path[1] || (host::list(h, n) && !n.empty())) return false;
  return hw::change(hw::CARD, "rmdir", path) && host::rmdir(h);
}

size_t File::write(const uint8_t* b, size_t n) { return _p && _p->writing && b ? _p->write(b, n) : 0; }
size_t File::read(uint8_t* b, size_t n) {
  if (!_p || !_p->f || _p->writing || !b || !n || !hw::readable((hw::Store)_p->store)) return 0;
  const size_t r = fread(b, 1, n, _p->f);
  _p->pos += r;
  return r;
}
int File::read() { uint8_t c; return read(&c, 1) == 1 ? c : -1; }
int File::peek() {
  if (!_p || !_p->f || _p->writing) return -1;
  const int c = fgetc(_p->f);
  if (c != EOF) ungetc(c, _p->f);
  return c;
}
int File::available() { return _p && _p->f && !_p->writing ? (int)(_p->size - _p->pos) : 0; }
void File::flush() {
  if (!_p || !_p->writing) return;
  _p->drain();
  _p->atOpen = (long)_p->size;       // fsync: the size is on the card now
}
String File::readStringUntil(char end) {
  std::string s;
  int c;
  while ((c = read()) >= 0 && c != end) s += (char)c;
  return String(s);
}
bool File::seek(uint32_t pos, SeekMode m) {
  if (!_p || !_p->f || _p->writing || fseek(_p->f, (long)pos, m == SeekSet ? SEEK_SET : m == SeekCur ? SEEK_CUR : SEEK_END)) return false;
  _p->pos = (size_t)ftell(_p->f);
  return true;
}
size_t File::position() const { return !_p ? 0 : _p->writing ? _p->size + _p->buf.size() : _p->pos; }
size_t File::size() const { return _p && _p->f ? _p->size : 0; }
void File::close() { if (_p) _p->close(); }
File::operator bool() const { return _p && (_p->dir || _p->f); }
const char* File::name() const { return _p ? _p->name.c_str() : ""; }
const char* File::path() const { return _p ? _p->path.c_str() : ""; }
bool File::isDirectory() const { return _p && _p->dir; }
void File::rewindDirectory() { if (_p) _p->next = 0; }
File File::openNextFile(const char*) {
  if (!_p || !_p->dir || _p->next >= _p->kids.size()) return File();
  const std::string p = (_p->path.size() > 1 ? _p->path + "/" : std::string("/")) + _p->kids[_p->next++];
  return _p->store == hw::CARD ? (static_cast<FS&>(SD)).open(p.c_str()) : (static_cast<FS&>(SPIFFS)).open(p.c_str());
}
}  // namespace fs

void hw::powerCut() {
  for (auto* w : fs::s_writers) {
    fclose(w->f);
    if (w->store == CARD) host::truncate(w->host, w->atOpen);
  }
  fflush(stdout);
  _exit(CUT);
}

// ---- the flash store ------------------------------------------------------------------------------
// A format cut short leaves a store that doesn't mount, as on the device.
bool SPIFFSFS::begin(bool formatOnFail, const char*, uint8_t, const char*) {
  if (!hw::active()) return true;
  if (host::kind(hw::rel("flash.half-formatted")) == host::NONE) return _mounted = true;
  return formatOnFail && format();
}
bool SPIFFSFS::format() {
  if (!hw::active()) return true;
  if (!hw::change(hw::FLASH, "format", "/")) return false;
  host::writeAll(hw::rel("flash.half-formatted"), "");
  host::removeTree(hw::rel("flash"));
  host::mkdirs(hw::rel("flash"));
  if (!hw::change(hw::FLASH, "format-end", "/")) return false;
  host::remove(hw::rel("flash.half-formatted"));
  return _mounted = true;
}
size_t SPIFFSFS::totalBytes() { return hw::active() ? 0x860000 : 3u << 20; }
size_t SPIFFSFS::usedBytes() { return hw::active() ? (size_t)host::treeBytes(hw::rel("flash")) : 512u << 10; }

// ---- the card, below its file system ------------------------------------------------------------------
// Two sectors are kept as they are (0 and where the volume starts, 2048); the files are
// readable while those two still lead to a FAT volume.
static std::string sectorFile(uint32_t s) { char b[32]; snprintf(b, sizeof(b), "sd/sector%u", (unsigned)s); return hw::rel(b); }
static bool cardIn() { return hw::active() ? !hw::faults.cardOut && host::kind(sectorFile(0)) == host::IS_FILE : g_simSd != SD_NONE; }
static void vbr(uint8_t* b) { memset(b, 0, 512); b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90; memcpy(b + 82, "FAT32   ", 8); b[510] = 0x55; b[511] = 0xAA; }
static void mbr(uint8_t* b, uint8_t type, uint32_t lba) {
  memset(b, 0, 512);
  b[446 + 4] = type;
  for (int i = 0; i < 4; i++) { b[446 + 8 + i] = (uint8_t)(lba >> (8 * i)); b[446 + 12 + i] = 0x7F; }
  b[510] = 0x55; b[511] = 0xAA;
}
static bool putSector(uint32_t s, const uint8_t* b) { return host::writeAll(sectorFile(s), std::string((const char*)b, 512)); }

bool hw::insertCard(const char* kind) {
  uint8_t b[512];
  host::removeTree(rel("sd"));
  if (!host::mkdirs(rel("sd/files"))) return false;
  if (!strcmp(kind, "fat32")) { vbr(b); putSector(2048, b); mbr(b, 0x0C, 2048); }
  else if (!strcmp(kind, "exfat")) { vbr(b); memset(b + 82, 0, 8); memcpy(b + 3, "EXFAT   ", 8); putSector(2048, b); mbr(b, 0x07, 2048); }
  else if (!strcmp(kind, "gpt")) mbr(b, 0xEE, 1);
  else if (!strcmp(kind, "blank")) memset(b, 0, 512);
  else return false;
  return putSector(0, b);
}

uint32_t hw::cardCycles = 0;
static int s_hz = 0;
static bool silent() { return hw::faults.cardStuck == 1 || hw::faults.cardStuck == 3; }
// sd_diskio.cpp starts every card at 400 kHz, whatever speed was asked for: that one matters from
// the first block on.
static bool tooFast() { return hw::faults.cardStuck == 2 && s_hz > 1000000; }
bool sdCardInSlot() { return hw::active() && cardIn(); }   // main.cpp: the slot's switch and power
void sdPowerCycle() { hw::cardCycles++; if (hw::faults.cardStuck == 1) hw::faults.cardStuck = 0; }
uint32_t hw::cardLooks = 0, hw::cardAsks = 0, hw::cardWaits = 0;
// A card told to start over answers 1 after a byte or two; an empty slot is all ones.
uint8_t simCardByte(uint8_t out) {
  static int at = 0;
  static const uint8_t GO_IDLE[] = {0x40, 0, 0, 0, 0, 0x95};
  if (at < 6) { at = out == GO_IDLE[at] ? at + 1 : out == 0x40; if (at == 6) hw::cardAsks++; return 0xFF; }
  if (at++ == 6) return 0xFF;
  at = 0;
  return cardIn() && !hw::cardGone() && !silent() ? 1 : 0xFF;
}
uint8_t sdcard_init(uint8_t, SPIClass*, int hz) { s_hz = hz; hw::cardLooks++; return cardIn() ? 0 : 0xFF; }
uint8_t sdcard_uninit(uint8_t) { return 0; }
uint8_t disk_status(uint8_t) { return !hw::active() || hw::readable(hw::CARD) ? 0 : STA_NOINIT; }
uint8_t disk_initialize(uint8_t) { return cardIn() && !hw::cardGone() && !silent() ? 0 : STA_NOINIT; }
bool sd_read_raw(uint8_t, uint8_t* b, uint32_t sector) {
  if (!cardIn()) return false;
  if (!hw::active()) { if (g_simSd == SD_MOUNTED) vbr(b); else memset(b, 0, 512); return true; }
  if (!hw::readable(hw::CARD) || tooFast()) return false;
  std::string d;
  memset(b, 0, 512);
  if (host::readAll(sectorFile(sector), d) && d.size() == 512) memcpy(b, d.data(), 512);
  return true;
}
bool sd_write_raw(uint8_t, uint8_t* b, uint32_t sector) {
  if (!cardIn()) return false;
  if (!hw::active()) return true;
  return hw::change(hw::CARD, "sector", sector ? "volume" : "0") && putSector(sector, b);
}
bool SDFS::readRAW(uint8_t* b, uint32_t s) { return _mounted && sd_read_raw(0, b, s); }
bool SDFS::writeRAW(uint8_t* b, uint32_t s) { return _mounted && sd_write_raw(0, b, s); }

static bool leadsToFat() {
  uint8_t b[512];
  if (!sd_read_raw(0, b, 0)) return false;
  if (!memcmp(b + 82, "FAT32", 5)) return true;
  const uint32_t lba = b[454] | b[455] << 8 | b[456] << 16 | (uint32_t)b[457] << 24;
  return b[510] == 0x55 && b[511] == 0xAA && b[450] && b[450] != 0xEE && lba && sd_read_raw(0, b, lba) && !memcmp(b + 82, "FAT32", 5);
}
bool SDFS::begin(uint8_t, SPIClass&, uint32_t hz, const char*, uint8_t, bool formatIfEmpty) {
  if (_mounted) return true;
  if (!cardIn()) return false;
  if (!hw::active()) return _mounted = g_simSd == SD_MOUNTED;
  s_hz = (int)hz;
  if (!hw::readable(hw::CARD) || tooFast()) return false;       // a read error is not "no file system": no format
  if (!leadsToFat()) {
    if (!formatIfEmpty) return false;
    uint8_t b[512];
    if (!hw::change(hw::CARD, "mkfs", "/")) return false;
    host::removeTree(hw::rel("sd/files"));
    host::mkdirs(hw::rel("sd/files"));
    vbr(b);
    if (!sd_write_raw(0, b, 2048)) return false;
    mbr(b, 0x0C, 2048);
    if (!sd_write_raw(0, b, 0)) return false;
  }
  return _mounted = true;
}
void SDFS::end() { _mounted = false; }
uint64_t SDFS::cardSize() { return _mounted ? 31902ULL << 20 : 0; }
uint64_t SDFS::totalBytes() { return _mounted ? 31886ULL << 20 : 0; }
uint64_t SDFS::usedBytes() {
  if (!_mounted) return 0;
  if (!hw::active()) return totalBytes() - (29500ULL << 20);
  const int64_t left = hw::room(hw::CARD);
  return left >= 0 ? totalBytes() - (uint64_t)left : host::treeBytes(hw::rel("sd/files"));
}
