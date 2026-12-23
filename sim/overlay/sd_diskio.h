// The SD card below its file system, for the simulator (sim/hw_fs.cpp).
#pragma once
#include <Arduino.h>
#include "SPI.h"
uint8_t sdcard_init(uint8_t cs, SPIClass* spi, int hz);
uint8_t sdcard_uninit(uint8_t pdrv);
bool sd_read_raw(uint8_t pdrv, uint8_t* buffer, uint32_t sector);
bool sd_write_raw(uint8_t pdrv, uint8_t* buffer, uint32_t sector);
