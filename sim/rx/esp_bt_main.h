#pragma once
enum { ESP_BLUEDROID_STATUS_UNINITIALIZED, ESP_BLUEDROID_STATUS_INITIALIZED, ESP_BLUEDROID_STATUS_ENABLED };
inline int esp_bluedroid_get_status() { return 0; }
inline int esp_bluedroid_enable() { return 0; }
inline int esp_bluedroid_disable() { return 0; }
