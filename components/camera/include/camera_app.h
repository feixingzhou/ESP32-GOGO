#pragma once

#include "app_types.h"
#include "esp_err.h"

// The camera is initialized only while its application is open. This keeps
// the parallel camera peripheral and PSRAM frame buffer out of normal use.
esp_err_t camera_app_init(const Settings& settings);
void camera_app_set_settings(const Settings& settings);
esp_err_t camera_app_start(const Settings& settings);
void camera_app_stop();
bool camera_app_active();
