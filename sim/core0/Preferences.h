#pragma once
#include <stddef.h>
#include <stdint.h>
struct Preferences {
  bool begin(const char*, bool) { return true; }
  void end() {}
  size_t getBytes(const char*, void*, size_t) { return 0; }
  size_t putBytes(const char*, const void*, size_t n) { return n; }
  void putBool(const char*, bool) {}
  void putString(const char*, const char*) {}
  bool isKey(const char*) { return false; }
  bool remove(const char*) { return true; }
};
