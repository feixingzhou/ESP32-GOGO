#pragma once

#include "app_types.h"
#include "esp_err.h"

esp_err_t app_storage_init();
esp_err_t app_storage_load(Settings& settings);
esp_err_t app_storage_save(const Settings& settings);
// Atomically merge fields changed from base, persist, then publish pending
// runtime configuration. Unrelated edits made since base are preserved.
esp_err_t app_storage_apply_patch(const Settings& base, const Settings& settings,
                                  bool network_changed = false);
esp_err_t app_storage_unmount();

const char* app_storage_mount_path();
