#pragma once

#include <cstdint>
#include "app_types.h"
#include "esp_err.h"

esp_err_t gps_init(uint8_t update_hz);
esp_err_t gps_start();
void gps_stop();
void gps_set_update_rate(uint8_t update_hz);
void gps_reset_trip();
GpsState gps_state_copy();
uint32_t gps_state_revision();
bool gps_is_running();
