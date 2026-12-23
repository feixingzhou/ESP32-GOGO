#include "board_power.h"

#include <inttypes.h>

#include "board_config.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "board_power";

typedef struct {
    uint32_t magic;
    uint32_t boot_count;
    uint32_t deep_sleep_count;
} rtc_boot_state_t;

RTC_NOINIT_ATTR static rtc_boot_state_t rtc_state;
static const uint32_t RTC_STATE_MAGIC = 0x474F474F;

static void release_held_outputs(void) {
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(BOARD_LCD_BL);
    gpio_hold_dis(BOARD_GPS_EN);
    gpio_hold_dis(BOARD_LCD_CS);
    gpio_hold_dis(BOARD_LCD_DC);
    gpio_hold_dis(BOARD_LCD_MOSI);
    gpio_hold_dis(BOARD_LCD_SCLK);
}

board_boot_info_t board_power_init(void) {
    release_held_outputs();

    if (rtc_state.magic != RTC_STATE_MAGIC) {
        rtc_state.magic = RTC_STATE_MAGIC;
        rtc_state.boot_count = 0;
        rtc_state.deep_sleep_count = 0;
    }
    ++rtc_state.boot_count;

    gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << BOARD_LCD_BL) | (1ULL << BOARD_GPS_EN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&outputs));
    gpio_set_level(BOARD_LCD_BL, 0);
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);

    ESP_ERROR_CHECK(rtc_gpio_deinit(BOARD_BUTTON));
    gpio_config_t wake = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&wake));

    board_boot_info_t info = {
        .reset_reason = esp_reset_reason(),
        .wakeup_causes = esp_sleep_get_wakeup_causes(),
        .boot_count = rtc_state.boot_count,
        .deep_sleep_count = rtc_state.deep_sleep_count,
    };
    ESP_LOGI(TAG, "boot=%" PRIu32 " deep_sleep=%" PRIu32 " reset=%d wake=0x%" PRIx32,
             info.boot_count, info.deep_sleep_count,
             (int)info.reset_reason, info.wakeup_causes);
    return info;
}

esp_err_t board_power_wait_for_button_release(uint32_t timeout_ms) {
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (gpio_get_level(BOARD_BUTTON) == 0) {
        if ((int32_t)(xTaskGetTickCount() - deadline) >= 0) {
            ESP_LOGW(TAG, "wake button remained low");
            return ESP_ERR_INVALID_STATE;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

esp_err_t board_power_prepare_deep_sleep(void) {
    gpio_set_level(BOARD_LCD_BL, 0);
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);

    ESP_RETURN_ON_ERROR(esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL), TAG,
                        "clear wake sources");
    // EXT0 uses the RTC pad, whose pulls are independent of the digital GPIO.
    ESP_RETURN_ON_ERROR(rtc_gpio_pullup_en(BOARD_BUTTON), TAG,
                        "enable RTC button pull-up");
    ESP_RETURN_ON_ERROR(rtc_gpio_pulldown_dis(BOARD_BUTTON), TAG,
                        "disable RTC button pull-down");
    ESP_RETURN_ON_ERROR(esp_sleep_enable_ext0_wakeup(BOARD_BUTTON, 0), TAG,
                        "enable button wakeup");

    gpio_set_direction(BOARD_LCD_CS, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_LCD_CS, 1);
    gpio_set_direction(BOARD_LCD_DC, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_LCD_DC, 0);
    gpio_set_direction(BOARD_LCD_MOSI, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_LCD_MOSI, 0);
    gpio_set_direction(BOARD_LCD_SCLK, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_LCD_SCLK, 0);
    gpio_hold_en(BOARD_LCD_CS);
    gpio_hold_en(BOARD_LCD_DC);
    gpio_hold_en(BOARD_LCD_MOSI);
    gpio_hold_en(BOARD_LCD_SCLK);
    gpio_hold_en(BOARD_LCD_BL);
    gpio_hold_en(BOARD_GPS_EN);
    gpio_deep_sleep_hold_en();

    ++rtc_state.deep_sleep_count;
    ESP_LOGI(TAG, "deep sleep armed; wake on GPIO%d low", BOARD_BUTTON);
    return ESP_OK;
}

void board_power_enter_deep_sleep(void) {
    esp_deep_sleep_start();
    abort();
}
