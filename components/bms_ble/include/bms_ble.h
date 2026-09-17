#pragma once

#include <cstdint>

#include "app_types.h"
#include "esp_err.h"

esp_err_t bms_ble_init(const char* name_prefix);
// With no explicit MAC, exclude the other saved board during name discovery.
void bms_ble_set_target(const char* name, const char* mac, const char* excluded_mac = nullptr);
// Registered once before enabling BLE. Runs on the parser task, never the
// NimBLE callback; the sink must enqueue without doing Flash/network I/O.
using BmsSampleSink = void (*)(const BmsData&, const uint8_t[6], uint64_t);
void bms_ble_set_sample_sink(BmsSampleSink sink);
void bms_ble_start();
void bms_ble_stop();
bool bms_ble_connected();
bool bms_ble_has_device_info();
// Copies the Bluetooth identity address of the currently connected BMS.
// It is stable for the usual JK_BMS advertisements and is suitable as an
// InfluxDB history-series identity.
bool bms_ble_peer_address_copy(uint8_t output[6]);
bool bms_ble_data_copy(BmsData& output, uint32_t* revision = nullptr);
uint32_t bms_ble_data_revision();
