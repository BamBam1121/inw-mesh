// Serial for the simulator: printed to the console, reads only what simFeed() put there.
#pragma once
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string>
#include "Print.h"

class Stream : public Print {
public:
  virtual int available() { return 0; }
  virtual int read() { return -1; }
  virtual int peek() { return -1; }
  size_t readBytes(uint8_t* b, size_t n) { size_t k = 0; for (int c; k < n && (c = read()) >= 0;) b[k++] = (uint8_t)c; return k; }
  virtual size_t readBytes(char* b, size_t n) { return readBytes((uint8_t*)b, n); }
  void setTimeout(unsigned long) {}
};

class HardwareSerial : public Stream {
public:
  size_t write(uint8_t c) override { return fputc(c, stdout) == EOF ? 0 : 1; }
  size_t write(const uint8_t* b, size_t n) override { return fwrite(b, 1, n, stdout); }
  int available() override { return (int)_rx.size(); }
  int read() override { uint8_t c; return read(&c, 1) ? c : -1; }
  size_t read(uint8_t* b, size_t n) { if (n > _rx.size()) n = _rx.size(); memcpy(b, _rx.data(), n); _rx.erase(0, n); return n; }
  void simFeed(const char* s) { _rx += s; }        // what the other end sends
  void begin(unsigned long, uint32_t = 0, int8_t = -1, int8_t = -1) {}
  void updateBaudRate(unsigned long) {}
  void end() {}
  operator bool() const { return true; }
  void setRxBufferSize(size_t) {}
  void flush() override { fflush(stdout); }
private:
  std::string _rx;
};

#define SERIAL_8N1 0x800001c
extern HardwareSerial Serial;
extern HardwareSerial Serial1;
