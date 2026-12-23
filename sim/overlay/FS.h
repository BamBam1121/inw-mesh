// File systems for the simulator. With a data folder (sim/hw.h) files are real, in that
// folder, and behave as arduino-esp32's do on SPIFFS and on a FAT card, their oddities
// included (sim/hw_fs.cpp). Without one nothing is stored: opening fails, so the
// firmware starts every run as a fresh pager and the simulator fills in its data.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include <memory>
#include "WString.h"
#include "HardwareSerial.h"

#define FILE_READ "r"
#define FILE_WRITE "w"
#define FILE_APPEND "a"

namespace fs {
enum SeekMode { SeekSet = 0, SeekCur = 1, SeekEnd = 2 };
struct FileImpl;
class File : public Stream {
public:
  File(std::shared_ptr<FileImpl> p = nullptr) : _p(p) {}
  using Print::write;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t*, size_t) override;
  int available() override;
  int read() override;
  int peek() override;
  void flush() override;
  size_t read(uint8_t*, size_t);
  size_t readBytes(char* b, size_t n) { return read((uint8_t*)b, n); }
  size_t readBytes(uint8_t* b, size_t n) { return read(b, n); }
  String readStringUntil(char end);
  bool seek(uint32_t, SeekMode = SeekSet);
  size_t position() const;
  size_t size() const;
  void close();
  operator bool() const;
  const char* name() const;
  const char* path() const;
  bool isDirectory() const;
  File openNextFile(const char* mode = FILE_READ);
  void rewindDirectory();
  time_t getLastWrite() { return 0; }
private:
  std::shared_ptr<FileImpl> _p;
};
struct FSImpl { void mountpoint(const char*) {} };
typedef std::shared_ptr<FSImpl> FSImplPtr;
class FS {
public:
  explicit FS(uint8_t store = 0) : _store(store) {}
  bool begin(bool = false, const char* = "/", uint8_t = 10, const char* = nullptr) { return true; }
  File open(const char*, const char* = FILE_READ, bool = false);
  File open(const String& p, const char* m = FILE_READ, bool c = false) { return open(p.c_str(), m, c); }
  bool exists(const char*);
  bool exists(const String& p) { return exists(p.c_str()); }
  bool remove(const char*);
  bool remove(const String& p) { return remove(p.c_str()); }
  bool rename(const char*, const char*);
  bool rename(const String& a, const String& b) { return rename(a.c_str(), b.c_str()); }
  bool mkdir(const char*);
  bool mkdir(const String& p) { return mkdir(p.c_str()); }
  bool rmdir(const char*);
  bool rmdir(const String& p) { return rmdir(p.c_str()); }
  size_t totalBytes() { return 3u << 20; }
  size_t usedBytes() { return 512u << 10; }
  void end() {}
protected:
  uint8_t _store;          // hw::Store
  bool _mounted = false;
  FSImplPtr _impl;
};
}  // namespace fs
using fs::File;
using fs::FS;
