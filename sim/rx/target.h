// The board as MeshCore sees it, for the packet test (rx_test.cpp): a radio that hears what
// it is given and sends into nothing, a clock that stands where it is put.
#pragma once
#include <Arduino.h>
#include <Mesh.h>
#include <helpers/SensorManager.h>
#include <deque>
#include <string>

typedef int esp_err_t;
#define ESP_OK 0

class RadioLibWrapper : public mesh::Radio {
public:
  std::deque<std::string> air;           // what comes in, in order
  uint32_t n = 0, sent = 0;
  std::string last;                      // what went out last
  bool ok = true;
  int recvRaw(uint8_t* b, int sz) override {
    if (air.empty()) return 0;
    const int len = std::min((int)air.front().size(), sz);
    memcpy(b, air.front().data(), len);
    air.pop_front(); n++;
    return len;
  }
  uint32_t getEstAirtimeFor(int) override { return 1; }
  float packetScore(float, int) override { return 1; }
  bool startSendRaw(const uint8_t* b, int len) override { last.assign((const char*)b, len); sent++; if (len > MAX_TRANS_UNIT) ok = false; return true; }
  bool isSendComplete() override { return true; }
  void onSendFinished() override {}
  bool isInRecvMode() const override { return true; }
  float getLastRSSI() const override { return -90; }
  float getLastSNR() const override { return 5; }
  void setParams(float, float, uint8_t, uint8_t) {}
  void setTxPower(int8_t) {}
  bool setRxBoostedGainMode(bool) { return true; }
  bool getRxBoostedGainMode() const { return false; }
  uint32_t getRngSeed() { return 1; }
  uint32_t getPacketsRecv() const { return n; }
  uint32_t getPacketsSent() const { return sent; }
  uint32_t getPacketsRecvErrors() const { return 0; }
};
class RxBoard : public mesh::MainBoard {
public:
  uint16_t getBattMilliVolts() override { return 4000; }
  float getMCUTemperature() override { return 30; }
  const char* getManufacturerName() const override { return "test"; }
  void reboot() override {}
  uint8_t getStartupReason() const override { return 0; }
};
class InwRTCClock : public mesh::RTCClock {
public:
  uint32_t t = 1766000000;
  uint32_t getCurrentTime() override { return t; }
  void setCurrentTime(uint32_t v) override { t = v; }
};
class InwSensors : public SensorManager {
public:
  bool hasFix = false;
  bool querySensors(uint8_t, CayenneLPP& t) override { t.addGPS(1, 47.6f, -117.4f, 600.0f); return true; }
};
extern RxBoard board;
extern RadioLibWrapper& radio_driver;
extern InwRTCClock rtc_clock;
extern InwSensors sensors;
bool radio_init();
mesh::LocalIdentity radio_new_identity();
void inwLocShare(double& lat, double& lon);
