#pragma once

#include "app_types.h"
#include "esp_err.h"

esp_err_t app_ui_init();
bool app_ui_render(const AppSnapshot& snapshot);
void app_ui_show_message(const char* title, const char* message);
// Visual feedback for the physical key. `complete_ms` must match the board's
// very-long-press threshold so the progress reaches the end exactly at sleep.
bool app_ui_set_button_hold(bool pressed, uint32_t held_ms, uint32_t long_press_ms,
                            uint32_t complete_ms);
