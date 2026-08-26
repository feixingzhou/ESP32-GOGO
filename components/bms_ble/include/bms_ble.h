#pragma once

#include <cstdint>

#include "app_types.h"
#include "esp_err.h"

esp_err_t bms_ble_init(const char* name_prefix);
void bms_ble_start();
void bms_ble_stop();
bool bms_ble_connected();
bool bms_ble_has_device_info();
bool bms_ble_data_copy(BmsData& output);
uint32_t bms_ble_data_revision();
esp_err_t bms_ble_request(uint8_t command = 0x96);
