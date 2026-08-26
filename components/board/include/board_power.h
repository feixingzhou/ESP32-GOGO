#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_sleep.h"
#include "esp_system.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    esp_reset_reason_t reset_reason;
    uint32_t wakeup_causes;
    uint32_t boot_count;
    uint32_t deep_sleep_count;
} board_boot_info_t;

board_boot_info_t board_power_init(void);
esp_err_t board_power_wait_for_button_release(uint32_t timeout_ms);
esp_err_t board_power_prepare_deep_sleep(void);
void board_power_enter_deep_sleep(void) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
