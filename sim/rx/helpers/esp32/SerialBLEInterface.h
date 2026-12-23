// The phone, for the packet test: connected or not, and never a frame longer than its buffer.
#pragma once
#include <helpers/BaseSerialInterface.h>
struct SerialBLEInterface : BaseSerialInterface {
  static bool phone, tooLong;
  void begin(const char*, char*, uint32_t) {}
  void enable() override {}
  void disable() override {}
  bool isEnabled() const override { return true; }
  bool isConnected() const override { return phone; }
  bool isWriteBusy() const override { return false; }
  size_t writeFrame(const uint8_t*, size_t len) override { if (len > MAX_FRAME_SIZE + 1) tooLong = true; return len; }   // MyMesh's has one byte more; the real one drops such a frame
  size_t checkRecvFrame(uint8_t*) override { return 0; }
};
