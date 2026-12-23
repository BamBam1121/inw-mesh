// Access points for the firmware's own Wi-Fi code (src/netwifi.cpp) in the faults test: some
// carry what is asked through them, some only say they do.
#pragma once
#include <Arduino.h>
#include <deque>
#include <functional>
#include <string>
#include <vector>

struct FakeAp { const char* ssid; uint8_t bssid[6]; int channel; int rssi; bool carries; const char* pass; };
enum wl_status_t { WL_IDLE_STATUS = 0, WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
enum { WIFI_OFF, WIFI_STA };
enum wifi_scan_method_t { WIFI_FAST_SCAN, WIFI_ALL_CHANNEL_SCAN };
enum wifi_sort_method_t { WIFI_CONNECT_AP_BY_SIGNAL, WIFI_CONNECT_AP_BY_SECURITY };
enum { WIFI_AUTH_OPEN, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA2_ENTERPRISE };
enum { WIFI_SCAN_RUNNING = -1, WIFI_SCAN_FAILED = -2 };
enum { WIFI_REASON_UNSPECIFIED = 1, WIFI_REASON_AUTH_EXPIRE, WIFI_REASON_ASSOC_EXPIRE = 4, WIFI_REASON_ASSOC_LEAVE = 8, WIFI_REASON_MIC_FAILURE = 14,
       WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT, WIFI_REASON_802_1X_AUTH_FAILED = 23, WIFI_REASON_TIMEOUT = 39, WIFI_REASON_BEACON_TIMEOUT = 200, WIFI_REASON_NO_AP_FOUND,
       WIFI_REASON_AUTH_FAIL, WIFI_REASON_ASSOC_FAIL, WIFI_REASON_HANDSHAKE_TIMEOUT, WIFI_REASON_CONNECTION_FAIL };
enum arduino_event_id_t { ARDUINO_EVENT_WIFI_SCAN_DONE, ARDUINO_EVENT_WIFI_STA_CONNECTED, ARDUINO_EVENT_WIFI_STA_DISCONNECTED, ARDUINO_EVENT_WIFI_STA_GOT_IP };
struct arduino_event_info_t { struct { uint8_t reason; } wifi_sta_disconnected; };
struct IPAddress { String toString() const { return String("10.0.0.7"); } };

class FakeWiFi {
public:
  std::vector<FakeAp> air;                // what is there
  int joins = 0, scans = 0, leaves = 0;
  void (*onEv)(arduino_event_id_t, arduino_event_info_t) = nullptr;
  void onEvent(void (*f)(arduino_event_id_t, arduino_event_info_t)) { onEv = f; }
  void persistent(bool) {}
  void mode(int m) { if (m == WIFI_OFF) _at = _to = -1; }
  void setSleep(bool) {}
  void setAutoReconnect(bool) {}
  void setScanMethod(wifi_scan_method_t m) { _method = m; }
  void setSortMethod(wifi_sort_method_t) {}
  wl_status_t status() { return _at >= 0 ? WL_CONNECTED : WL_DISCONNECTED; }
  void disconnect(bool = false) { if (_at >= 0) leaves++; _at = _to = -1; }
  // As the chip does it: a named access point, or of one name the strongest - or, not told to
  // listen on every channel, the first.
  void begin(const char* ssid, const char* pass, int = 0, const uint8_t* bssid = nullptr) {
    _at = _to = -1; joins++; _joinAt = millis(); _why = WIFI_REASON_NO_AP_FOUND; _joining = true;
    for (int i = 0; i < (int)air.size(); i++) {
      if (strcmp(air[i].ssid, ssid) || (bssid && memcmp(bssid, air[i].bssid, 6))) continue;
      if (strcmp(air[i].pass, pass)) { _why = WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT; continue; }
      if (_to < 0 || (_method == WIFI_ALL_CHANNEL_SCAN ? air[i].rssi > air[_to].rssi : air[i].channel < air[_to].channel)) _to = i;
    }
  }
  int scanNetworks(bool) { scans++; _scanAt = millis() | 1; _found.clear(); return WIFI_SCAN_RUNNING; }
  void scanDelete() { _found.clear(); }
  int scanComplete() { return _scanAt ? WIFI_SCAN_RUNNING : (int)_found.size(); }
  void* getScanInfoByIndex(int i) { return i < (int)_found.size() ? &_found[i] : nullptr; }
  String SSID(int i) { return String(_found[i].ssid); }
  int RSSI(int i) { return _found[i].rssi; }
  int channel(int i) { return _found[i].channel; }
  uint8_t* BSSID(int i) { return _found[i].bssid; }
  String BSSIDstr(int i) { return mac(_found[i].bssid); }
  int encryptionType(int) { return WIFI_AUTH_WPA2_PSK; }
  String SSID() { return String(_at >= 0 ? air[_at].ssid : ""); }
  String BSSIDstr() { return _at >= 0 ? mac(air[_at].bssid) : String(""); }
  int RSSI() { return _at >= 0 ? air[_at].rssi : 0; }
  IPAddress localIP() { return IPAddress(); }
  // time goes on
  void pass() {
    arduino_event_info_t e; e.wifi_sta_disconnected.reason = 0;
    if (_joining && millis() - _joinAt > 1500) {
      _joining = false;
      if (_to >= 0) { _at = _to; onEv(ARDUINO_EVENT_WIFI_STA_CONNECTED, e); }
      else { e.wifi_sta_disconnected.reason = _why; onEv(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, e); }
    }
    if (_scanAt && millis() - _scanAt > 2500) { _scanAt = 0; _found = air; onEv(ARDUINO_EVENT_WIFI_SCAN_DONE, e); }
  }
  bool carries() const { return _at >= 0 && air[_at].carries; }
  int at() const { return _at; }
private:
  static String mac(const uint8_t* b) { char s[20]; snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]); return String(s); }
  int _at = -1, _to = -1, _why = 0;
  bool _joining = false;
  uint32_t _joinAt = 0, _scanAt = 0;
  wifi_scan_method_t _method = WIFI_FAST_SCAN;
  std::vector<FakeAp> _found;
};
extern FakeWiFi WiFi;

class WiFiClient {
public:
  std::string body; size_t at = 0;
  virtual ~WiFiClient() {}
  virtual void stop() {}
  int available() { return (int)(body.size() - at); }
  int read(uint8_t* b, int n) { memcpy(b, body.data() + at, n); at += n; return n; }
  bool connected() { return available() > 0; }
};
inline void configTime(long, int, const char*, const char*) {}
