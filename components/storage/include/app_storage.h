#pragma once

#include "app_types.h"
#include "esp_err.h"

esp_err_t app_storage_init();
esp_err_t app_storage_load(Settings& settings);
esp_err_t app_storage_save(const Settings& settings);
esp_err_t app_storage_unmount();

const char* app_storage_mount_path();
