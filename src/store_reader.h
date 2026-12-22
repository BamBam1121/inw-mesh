// A store file read into PSRAM in one go. Opening by name is a scan of the whole flash store,
// and Arduino's open does it twice (stat, then open): a third of a second a file at start-up.
#pragma once
#include <FS.h>
#include <SPIFFS.h>

// dataio.cpp. nullptr: not there, empty or not read whole. free() it.
uint8_t* storeSlurp(const char* path, size_t& len);
bool storeMissing(const char* path);       // the start's one listing shows it isn't there

struct StoreReader {
  uint8_t* buf = nullptr;
  size_t len = 0, pos = 0;
  File f;                                  // the old way, when that didn't work
  explicit StoreReader(const char* path) {
    buf = storeSlurp(path, len);
    if (!buf && !storeMissing(path)) f = SPIFFS.open(path, FILE_READ);
  }
  ~StoreReader() { close(); }
  StoreReader(const StoreReader&) = delete;
  StoreReader& operator=(const StoreReader&) = delete;
  explicit operator bool() { return buf || (bool)f; }
  size_t size() { return buf ? len : f.size(); }
  size_t position() { return buf ? pos : f.position(); }
  int available() { return buf ? (int)(len - pos) : f.available(); }
  size_t read(uint8_t* p, size_t n) {
    if (!buf) return f.read(p, n);
    if (n > len - pos) n = len - pos;
    memcpy(p, buf + pos, n);
    pos += n;
    return n;
  }
  void close() { free(buf); buf = nullptr; if (f) f.close(); }
};
