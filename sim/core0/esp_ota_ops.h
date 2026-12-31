#pragma once
#include <stddef.h>
#include <stdint.h>
#define ESP_OK 0
struct esp_partition_t { size_t size; };
struct esp_app_desc_t { char version[32]; uint8_t app_elf_sha256[32]; };
const esp_app_desc_t* esp_ota_get_app_description();
const esp_partition_t* esp_ota_get_running_partition();
const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*);
int esp_ota_get_partition_description(const esp_partition_t*, esp_app_desc_t*);
int esp_ota_set_boot_partition(const esp_partition_t*);
int esp_partition_read(const esp_partition_t*, size_t, void*, size_t);
