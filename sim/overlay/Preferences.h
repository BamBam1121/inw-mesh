// Preferences (NVS) for the simulator: kept in the data folder if there is one
// (sim/hw_nvs.cpp), else in memory, gone when it exits.
#pragma once
#include <string>
#include "WString.h"
class Preferences {
public:
  ~Preferences() { end(); }
  bool begin(const char* ns, bool readOnly = false, const char* = nullptr);
  void end() { _open = false; }
  bool clear();
  bool remove(const char* k);
  bool isKey(const char* k) { return find(k) != nullptr; }
  size_t putBytes(const char* k, const void* v, size_t n) { return put('b', k, v, n) ? n : 0; }
  size_t getBytes(const char* k, void* v, size_t n);
  size_t getBytesLength(const char* k);
  size_t putUChar(const char* k, uint8_t v) { return num('1', k, v); }
  uint8_t getUChar(const char* k, uint8_t d = 0) { return get('1', k, d); }
  size_t putUShort(const char* k, uint16_t v) { return num('2', k, v); }
  uint16_t getUShort(const char* k, uint16_t d = 0) { return get('2', k, d); }
  size_t putUInt(const char* k, uint32_t v) { return num('4', k, v); }
  uint32_t getUInt(const char* k, uint32_t d = 0) { return get('4', k, d); }
  size_t putInt(const char* k, int32_t v) { return num('i', k, v); }
  int32_t getInt(const char* k, int32_t d = 0) { return get('i', k, d); }
  size_t putULong(const char* k, uint32_t v) { return putUInt(k, v); }
  uint32_t getULong(const char* k, uint32_t d = 0) { return getUInt(k, d); }
  size_t putFloat(const char* k, float v) { return num('b', k, v); }
  float getFloat(const char* k, float d = 0) { return get('b', k, d); }
  size_t putBool(const char* k, bool v) { return putUChar(k, v); }
  bool getBool(const char* k, bool d = false) { return getUChar(k, d) == 1; }
  size_t putString(const char* k, const char* v) { return put('s', k, v, strlen(v) + 1) ? strlen(v) : 0; }
  size_t putString(const char* k, const String& v) { return putString(k, v.c_str()); }
  String getString(const char* k, const String& d = String());
  size_t freeEntries() { return 400; }
private:
  // Stored values start with a letter for their type: NVS doesn't hand a number back as another kind.
  const std::string* find(const char* k);
  bool put(char type, const char* k, const void* v, size_t n);
  template <typename T> size_t num(char t, const char* k, T v) { return put(t, k, &v, sizeof(v)) ? sizeof(v) : 0; }
  template <typename T> T get(char t, const char* k, T d) {
    const std::string* s = find(k);
    if (!s || (*s)[0] != t || s->size() != 1 + sizeof(T)) return d;
    T v;
    memcpy(&v, s->data() + 1, sizeof(T));
    return v;
  }
  bool _open = false, _ro = false;
  std::string _ns;
};
