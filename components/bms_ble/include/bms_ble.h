#pragma once

#include <cstdint>

#include "app_types.h"
#include "esp_err.h"

esp_err_t bms_ble_init(const char* name_prefix);
void bms_ble_start();
void bms_ble_stop();
bool bms_ble_connected();
bool bms_ble_has_device_info();
// Copies the Bluetooth identity address of the currently connected BMS.
// It is stable for the usual JK_BMS advertisements and is suitable as an
// InfluxDB history-series identity.
bool bms_ble_peer_address_copy(uint8_t output[6]);
bool bms_ble_data_copy(BmsData& output);
uint32_t bms_ble_data_revision();
esp_err_t bms_ble_request(uint8_t command = 0x96);
