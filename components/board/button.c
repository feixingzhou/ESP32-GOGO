#include "button.h"

#include <stdatomic.h>

#include "board_config.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char* TAG = "button";
static QueueHandle_t event_queue;
static atomic_bool pressed;
static atomic_uint_fast64_t pressed_at_us;

static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static void send_event(button_event_t event) {
    if (xQueueSend(event_queue, &event, 0) != pdTRUE) {
        ESP_LOGW(TAG, "event queue full");
    }
}

static void button_task(void* context) {
    (void)context;
    int stable = gpio_get_level(BOARD_BUTTON);
    int sample = stable;
    uint8_t equal_samples = 0;
    uint32_t press_started = 0;
    uint32_t first_tap_ended = 0;
    bool tap_pending = false;
    // A wake from deep sleep may begin while the key is held.  Its release is
    // not a new user gesture and must never be classified as a long press.
    bool ignore_initial_release = stable == 0;
    if (ignore_initial_release) {
        atomic_store(&pressed_at_us, esp_timer_get_time());
        atomic_store(&pressed, true);
    }

    for (;;) {
        const int level = gpio_get_level(BOARD_BUTTON);
        if (level == sample) {
            if (equal_samples < 3) ++equal_samples;
        } else {
            sample = level;
            equal_samples = 1;
        }

        if (equal_samples == 3 && sample != stable) {
            stable = sample;
            const uint32_t current = now_ms();
            if (stable == 0) {
                press_started = current;
                atomic_store(&pressed_at_us, esp_timer_get_time());
                atomic_store(&pressed, true);
            } else {
                atomic_store(&pressed, false);
                if (ignore_initial_release) {
                    ignore_initial_release = false;
                    tap_pending = false;
                    continue;
                }
                const uint32_t duration = current - press_started;
                if (duration >= BOARD_BUTTON_VERY_LONG_MS) {
                    send_event(BUTTON_EVENT_VERY_LONG);
                    tap_pending = false;
                } else if (duration >= BOARD_BUTTON_LONG_MS) {
                    send_event(BUTTON_EVENT_LONG);
                    tap_pending = false;
                } else if (tap_pending && current - first_tap_ended < BOARD_BUTTON_DOUBLE_MS) {
                    send_event(BUTTON_EVENT_DOUBLE);
                    tap_pending = false;
                } else {
                    tap_pending = true;
                    first_tap_ended = current;
                }
            }
        }

        if (tap_pending && now_ms() - first_tap_ended >= BOARD_BUTTON_DOUBLE_MS) {
            send_event(BUTTON_EVENT_SHORT);
            tap_pending = false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t button_init(void) {
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&config), TAG, "configure GPIO");
    event_queue = xQueueCreate(8, sizeof(button_event_t));
    if (event_queue == NULL) return ESP_ERR_NO_MEM;
    if (xTaskCreate(button_task, "button", 3072, NULL, 10, NULL) != pdPASS) {
        vQueueDelete(event_queue);
        event_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool button_get_event(button_event_t* event, uint32_t timeout_ms) {
    if (event_queue == NULL || event == NULL) return false;
    return xQueueReceive(event_queue, event, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

bool button_is_pressed(void) {
    return atomic_load(&pressed);
}

uint32_t button_pressed_ms(void) {
    if (!atomic_load(&pressed)) return 0;
    return (uint32_t)((esp_timer_get_time() - atomic_load(&pressed_at_us)) / 1000ULL);
}
