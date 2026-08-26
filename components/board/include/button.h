#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BUTTON_EVENT_SHORT,
    BUTTON_EVENT_LONG,
    BUTTON_EVENT_DOUBLE,
    BUTTON_EVENT_VERY_LONG,
} button_event_t;

esp_err_t button_init(void);
bool button_get_event(button_event_t* event, uint32_t timeout_ms);
bool button_is_pressed(void);
uint32_t button_pressed_ms(void);

#ifdef __cplusplus
}
#endif
