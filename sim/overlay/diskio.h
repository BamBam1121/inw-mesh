#pragma once
#include <stdint.h>
#define STA_NOINIT 0x01
extern "C" uint8_t disk_initialize(uint8_t pdrv);
extern "C" uint8_t disk_status(uint8_t pdrv);      // asks the card
