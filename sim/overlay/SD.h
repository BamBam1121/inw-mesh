#pragma once
#include "FS.h"
#include "SPI.h"
class SDFS : public fs::FS {
public:
  SDFS() : fs::FS(2) {}
  bool begin(uint8_t = 0, SPIClass& = SPI, uint32_t = 4000000, const char* = "/sd", uint8_t = 5, bool formatIfEmpty = false);
  void end();
  uint64_t cardSize();
  uint64_t totalBytes();
  uint64_t usedBytes();
  uint8_t cardType() { return _mounted ? 3 : 0; }
  bool readRAW(uint8_t* b, uint32_t sector);
  bool writeRAW(uint8_t* b, uint32_t sector);
};
extern SDFS SD;
