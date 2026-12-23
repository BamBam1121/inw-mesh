// The simulated settings storage (NVS): namespaces of typed values, held in memory and,
// with a data folder, one small file each. Storing one value is all or nothing on the
// device, and here (the file is written beside and swapped in).
#include <Arduino.h>
#include <Preferences.h>
#include <nvs_flash.h>
#include <map>
#include <vector>
#include "hw.h"
#include "hw_host.h"

typedef std::map<std::string, std::string> Space;
static std::map<std::string, Space>& all() { static std::map<std::string, Space> s; return s; }   // used before main()

static std::string fileOf(const std::string& ns, const std::string& k) { return hw::rel("nvs") + "/" + host::enc(ns) + "/" + host::enc(k); }

namespace hw {
bool nvsLoad() {
  all().clear();
  std::vector<std::string> spaces, keys;
  host::list(rel("nvs"), spaces);
  for (auto& s : spaces) {
    Space& sp = all()[host::dec(s)];
    host::list(rel("nvs") + "/" + s, keys);
    for (auto& k : keys) {
      if (k.size() > 4 && k.substr(k.size() - 4) == "%new") { host::remove(rel("nvs") + "/" + s + "/" + k); continue; }
      std::string v;
      if (host::readAll(rel("nvs") + "/" + s + "/" + k, v) && !v.empty()) sp[host::dec(k)] = v;
    }
  }
  return true;
}
}

bool Preferences::begin(const char* ns, bool ro, const char*) {
  if (_open || !ns || strlen(ns) > 15) return false;
  if (!all().count(ns)) {
    if (ro && hw::active()) return false;      // NVS: not found
    if (!ro) {
      if (hw::active() && (!hw::change(hw::NVS, "namespace", ns) || !host::mkdirs(hw::rel("nvs") + "/" + host::enc(ns)))) return false;
      all()[ns];
    }
  }
  _ns = ns; _ro = ro; _open = true;
  return true;
}
const std::string* Preferences::find(const char* k) {
  if (!_open) return nullptr;
  auto s = all().find(_ns);
  if (s == all().end()) return nullptr;
  auto v = s->second.find(k);
  return v == s->second.end() ? nullptr : &v->second;
}
bool Preferences::put(char type, const char* k, const void* v, size_t n) {
  if (!_open || _ro || !k || !v || !n || strlen(k) > 15) return false;
  std::string s(1, type);
  s.append((const char*)v, n);
  if (hw::active()) {
    const std::string* was = find(k);
    if (was && *was == s) return true;         // the same again: NVS writes nothing
    const std::string f = fileOf(_ns, k);
    if (!hw::change(hw::NVS, "store", (_ns + "/" + k).c_str())) return false;
    if (!host::writeAll(f + "%new", s)) return false;
    host::remove(f);
    if (!host::rename(f + "%new", f)) return false;
  }
  all()[_ns][k] = s;
  return true;
}
bool Preferences::remove(const char* k) {
  if (!_open || _ro || !find(k)) return false;
  if (hw::active() && (!hw::change(hw::NVS, "forget", (_ns + "/" + k).c_str()) || !host::remove(fileOf(_ns, k)))) return false;
  all()[_ns].erase(k);
  return true;
}
bool Preferences::clear() {
  if (!_open || _ro) return false;
  std::vector<std::string> keys;
  for (auto& k : all()[_ns]) keys.push_back(k.first);
  for (auto& k : keys) if (!remove(k.c_str())) return false;
  return true;
}
size_t Preferences::getBytesLength(const char* k) {
  const std::string* s = find(k);
  return s && (*s)[0] == 'b' ? s->size() - 1 : 0;
}
size_t Preferences::getBytes(const char* k, void* v, size_t n) {
  const size_t len = getBytesLength(k);
  if (!len || !v || !n) return len;
  if (len > n) return 0;
  memcpy(v, find(k)->data() + 1, len);
  return len;
}
String Preferences::getString(const char* k, const String& d) {
  const std::string* s = find(k);
  return s && (*s)[0] == 's' ? String(s->c_str() + 1) : d;
}

// The whole partition. The erase goes page by page, so a cut leaves some of it: which
// part depends on where things sat, so either order can be asked for (Faults).
int nvs_flash_erase() {
  if (!hw::active()) { all().clear(); return 0; }
  std::vector<std::string> spaces;
  for (auto& s : all()) spaces.push_back(s.first);
  if (hw::faults.eraseHighFirst) std::reverse(spaces.begin(), spaces.end());
  for (auto& s : spaces) {
    if (!hw::change(hw::NVS, "erase", s.c_str())) return -1;
    host::removeTree(hw::rel("nvs") + "/" + host::enc(s));
    all().erase(s);
  }
  return 0;
}
int nvs_flash_init() { return 0; }
