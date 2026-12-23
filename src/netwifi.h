// Wi-Fi: saved networks, NTP, and fetching map tiles while connected.
//
// The fetch task only downloads into PSRAM. The loop task writes tiles to SD,
// because the card shares its SPI bus with the panel and radio and nothing
// else may touch it.

#pragma once
#include <Arduino.h>

namespace wifi {
  constexpr uint8_t SAVED_MAX = 5;

  void begin();                 // at boot: start if enabled
  void tick();                  // from loop
  void setEnabled(bool on, bool background = false);   // background: the radio starts in a task, not in the caller
  bool enabled();
  bool switching();                              // the radio is being started or stopped
  bool connected();
  const char* statusText();     // "home-net 192.168.1.40 -61 dBm" / "joining home-net..." / "home-net: wrong password?"
  const char* shortStatus();    // for a tile: "off" / the network / "wrong password?" / "searching"
  const char* ssid();

  // Saved networks
  uint8_t savedCount();
  const char* savedSsid(uint8_t i);
  const char* savedState(uint8_t i);               // "connected" / "joining..." / how the last try failed / ""
  void save(const char* ssid, const char* pass);   // also connects
  void forget(uint8_t i);
#if INW_DEV
  void testJoin(const char* ssid, const char* pass);   // try once, nothing saved (USB "wifijoin")
#endif

  // Scanning (asynchronous)
  void startScan();
  bool scanDone();
  int  scanCount();
  const char* scanSsid(int i);
  int  scanRssi(int i);
  bool scanOpen(int i);
  bool scanEnterprise(int i);   // a username + password login (work, school): not supported

  // Tile fetching. request() is cheap and de-duplicated; pollTile() hands the
  // main loop one finished download at a time to write out.
  void requestTile(uint8_t z, int32_t x, int32_t y);
  struct TileDone { uint8_t z; int32_t x, y; bool png; uint8_t* data; size_t len; };
  bool pollTile(TileDone& out);      // caller must free(out.data)
  // Every request of the firmware's own is one of these while it lasts, and says how it went:
  // Wi-Fi that says connected with nothing getting through is found by it (wifiheal.h), and
  // the radio is left alone meanwhile.
  class Use {
  public:
    Use();
    ~Use();
    void went(int code);            // the HTTP code, or HTTPClient's error below zero
  };
  uint16_t tilesFetched();
  uint16_t tilesFailed();
  int lastHttpCode();
}
