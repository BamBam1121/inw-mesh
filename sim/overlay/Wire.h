// I2C for the simulator: nothing answers, except the ThinkNode M9's key controller
// when that is the board, so its real driver (src/m9/keyboard.h) runs.
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef INW_M9
namespace sim {
// The M9's keyboard controller, as src/m9/keyboard.h describes it: write a register
// number, read a byte. 0x00 version, 0x01 the waiting key (0: none; reading takes it),
// 0x02 the key light.
struct M9KeyController {
  uint8_t addr = 0x6D;                 // hardware v1.1 (v1.0 is 0x6C)
  uint8_t keys[64] = {0};
  uint8_t head = 0, tail = 0, reg = 0, light = 0;
  bool down = false;                   // the interrupt line: a key is down
  void push(uint8_t code) { keys[head++ & 63] = code; }
  void take(const uint8_t* b, size_t n) { if (n) reg = b[0]; if (n > 1 && reg == 0x02) light = b[1]; }
  uint8_t give() {
    if (reg == 0x00) return 0x03;
    if (reg == 0x01) return head == tail ? 0 : keys[tail++ & 63];
    return reg == 0x02 ? light : 0;
  }
};
extern M9KeyController m9keys;         // sim_stubs.cpp
}
class TwoWire {
public:
  bool begin(int = -1, int = -1, uint32_t = 0) { return true; }
  void setClock(uint32_t) {}
  void beginTransmission(uint8_t a) { _to = a; _n = 0; }
  uint8_t endTransmission(bool = true) {
    if (_to != sim::m9keys.addr) return 2;             // NACK: no device
    sim::m9keys.take(_b, _n);
    return 0;
  }
  size_t write(uint8_t v) { if (_n < sizeof(_b)) _b[_n++] = v; return 1; }
  size_t write(const uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) write(p[i]); return n; }
  uint8_t requestFrom(uint8_t a, uint8_t n, bool = true) { _have = a == sim::m9keys.addr ? n : 0; return _have; }
  uint8_t requestFrom(int a, int n) { return requestFrom((uint8_t)a, (uint8_t)n); }
  int available() { return _have; }
  int read() { if (!_have) return -1; _have--; return sim::m9keys.give(); }
private:
  uint8_t _to = 0, _have = 0, _b[8] = {0};
  size_t _n = 0;
};
#else
class TwoWire {
public:
  bool begin(int = -1, int = -1, uint32_t = 0) { return true; }
  void setClock(uint32_t) {}
  void beginTransmission(uint8_t) {}
  uint8_t endTransmission(bool = true) { return 2; }   // NACK: no device
  size_t write(uint8_t) { return 1; }
  size_t write(const uint8_t*, size_t n) { return n; }
  uint8_t requestFrom(uint8_t, uint8_t, bool = true) { return 0; }
  uint8_t requestFrom(int, int) { return 0; }
  int available() { return 0; }
  int read() { return -1; }
};
#endif
extern TwoWire Wire;
