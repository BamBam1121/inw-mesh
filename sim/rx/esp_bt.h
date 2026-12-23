#pragma once
enum { ESP_BT_CONTROLLER_STATUS_IDLE, ESP_BT_CONTROLLER_STATUS_INITED, ESP_BT_CONTROLLER_STATUS_ENABLED, ESP_BT_MODE_BLE };
inline int esp_bt_controller_get_status() { return 0; }
inline int esp_bt_controller_enable(int) { return 0; }
inline int esp_bt_controller_disable() { return 0; }
