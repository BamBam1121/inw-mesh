#pragma once
#include <stdint.h>
inline uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t* b, uint32_t n) {
  crc = ~crc;
  while (n--) { crc ^= *b++; for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1))); }
  return ~crc;
}
