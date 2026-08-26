#pragma once

#include "app_types.h"
#include "esp_err.h"

esp_err_t weather_init(const Settings& settings);
void weather_set_location(double latitude, double longitude, const char* district);
void weather_request_refresh();
WeatherState weather_state_copy();
uint32_t weather_state_revision();
// Increments after every HTTP attempt, including failures.  The page-level
// wireless policy uses it to power Wi-Fi down after a refresh window ends.
uint32_t weather_fetch_revision();
void weather_stop();
