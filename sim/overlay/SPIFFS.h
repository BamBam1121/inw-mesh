#pragma once
#include "FS.h"
class SPIFFSFS : public fs::FS {
public:
  SPIFFSFS() : fs::FS(1) {}
  bool begin(bool formatOnFail = false, const char* = "/spiffs", uint8_t = 10, const char* = nullptr);
  bool format();
  size_t totalBytes();
  size_t usedBytes();
};
extern SPIFFSFS SPIFFS;
