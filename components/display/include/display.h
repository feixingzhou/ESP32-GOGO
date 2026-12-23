#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t display_init(void);
lv_display_t* display_lvgl_handle(void);
esp_err_t display_set_brightness(uint8_t percent);
esp_err_t display_sleep(void);
esp_err_t display_wake(void);
esp_err_t display_set_rotation(lv_display_rotation_t rotation);
lv_display_rotation_t display_get_rotation(void);
int display_width(void);
int display_height(void);
esp_err_t display_draw_rgb565(int x, int y, int width, int height,
                              const uint16_t* pixels, bool swap_bytes);
esp_err_t display_clear(void);
esp_err_t display_prepare_deep_sleep(void);
void display_pause_ui(void);
void display_resume_ui(void);

#ifdef __cplusplus
}
#endif
