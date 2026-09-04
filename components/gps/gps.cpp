#include "gps.h"
#include "gps_navigation.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/time.h>

#include "board_config.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace {
constexpr const char* TAG = "gps";
constexpr uint32_t kTargetBaud = 115200;
constexpr uint32_t kProbeBauds[] = {115200, 9600, 57600, 38400, 19200, 4800};
constexpr size_t kRxBufferSize = 4096;
constexpr size_t kUartEventDepth = 20;
constexpr size_t kReadChunkSize = 256;
// Bound UART probing/cleanup; baud detection is separate from satellite TTFF.
constexpr uint32_t kStopTimeoutMs = 13000;

SemaphoreHandle_t mutex;
SemaphoreHandle_t lifecycle_mutex;
SemaphoreHandle_t stopped_signal;
TaskHandle_t task_handle;
QueueHandle_t uart_queue;
std::atomic_bool running;
std::atomic_uint8_t update_hz{10};
std::atomic_uint32_t state_revision;
GpsState state;
std::atomic_bool trip_reset_requested;
uint32_t preferred_baud = kTargetBaud;
uint32_t enabled_at_ms;
using gps_detail::valid_sentence;

void publish_navigation(const GpsState& value) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    state = value;
    xSemaphoreGive(mutex);
    state_revision.fetch_add(1, std::memory_order_relaxed);
}

void send_cas(const char* body) {
    uint8_t value = 0;
    for (const char* p = body; *p; ++p) value ^= static_cast<uint8_t>(*p);
    char command[96];
    const int length = std::snprintf(command, sizeof(command), "$%s*%02X\r\n", body, value);
    if (uart_write_bytes(BOARD_GPS_UART, command, length) != length ||
        uart_wait_tx_done(BOARD_GPS_UART, pdMS_TO_TICKS(100)) != ESP_OK) {
        ESP_LOGW(TAG, "UART command transmission failed: %s", body);
    }
}

esp_err_t open_uart(uint32_t baud) {
    if (uart_is_driver_installed(BOARD_GPS_UART)) {
        uart_driver_delete(BOARD_GPS_UART);
        uart_queue = nullptr;
    }
    const uart_config_t config = {
        .baud_rate = static_cast<int>(baud),
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
        .flags = {.allow_pd = 0, .backup_before_sleep = 0},
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(BOARD_GPS_UART, kRxBufferSize, 0,
                                            kUartEventDepth, &uart_queue, 0),
                        TAG, "install UART");
    ESP_RETURN_ON_ERROR(uart_param_config(BOARD_GPS_UART, &config), TAG, "configure UART");
    // GPIO 48 is the board's GPS_TX pad (MCU -> GNSS module RXD; see
    // board_config.h and the project README). ESP-IDF's uart_set_pin may log a
    // benign "GPIO 48 is not usable" reservation warning because 48 sits in the
    // ESP32-S3 VDD_SPI strapping group and is pre-marked reserved in the GPIO
    // reservation bookkeeping; uart_set_pin still returns ESP_OK and routes TX
    // correctly, so the PCAS config commands (baud rate PCAS01, update rate
    // PCAS02, sentence selection PCAS03) all reach the module as expected.
    ESP_RETURN_ON_ERROR(uart_set_pin(BOARD_GPS_UART, BOARD_GPS_TX, BOARD_GPS_RX,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "route UART");
    uart_flush_input(BOARD_GPS_UART);
    return ESP_OK;
}

void disable_receiver() {
    if (uart_is_driver_installed(BOARD_GPS_UART)) uart_driver_delete(BOARD_GPS_UART);
    uart_queue = nullptr;
    const gps_detail::Navigation stopped(gps_state_copy());
    publish_navigation(stopped.state);
    gpio_set_direction(BOARD_GPS_RX, GPIO_MODE_INPUT);
    gpio_set_direction(BOARD_GPS_TX, GPIO_MODE_INPUT);
    // DX-GP22 ON/OFF is low-active shutdown, not an external VDD switch.
    // Keep VDD/VBAT wiring unchanged; no restart/clear-backup command is sent.
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
}

void close_uart_and_finish() {
    disable_receiver();
    running = false;
    // Only the lifecycle caller clears task_handle, after this acknowledgment.
    xSemaphoreGive(stopped_signal);
    vTaskDeleteWithCaps(nullptr);
}

void sync_time(int64_t epoch_ms) {
    const int64_t seconds = epoch_ms / 1000;
    if (seconds < 1704067200) return; // 2024-01-01
    const int64_t drift = seconds - static_cast<int64_t>(std::time(nullptr));
    if (drift > 2 || drift < -2) {
        timeval tv = {};
        tv.tv_sec = seconds;
        tv.tv_usec = (epoch_ms % 1000) * 1000;
        settimeofday(&tv, nullptr);
    }
}

uint8_t apply_rate(uint8_t requested, uint32_t baud) {
    // UART guide p.7: excessive rate at low baud loses navigation points.
    // Reserve headroom for two full NMEA sentences plus TXT diagnostics.
    const uint8_t limit = baud < 9600 ? 1 : baud < 19200 ? 2 : baud < 38400 ? 5 : 10;
    const uint8_t hz = std::min(requested, limit);
    const char* body = hz == 10 ? "PCAS02,100" : hz == 5 ? "PCAS02,200" :
                       hz == 2 ? "PCAS02,500" : "PCAS02,1000";
    send_cas(body);
    if (hz != requested) ESP_LOGW(TAG, "rate limited to %uHz at %lu baud (requested %uHz)",
                                  hz, static_cast<unsigned long>(baud), requested);
    return hz;
}

// UART guide pp.7-8: zero disables output; empty fields retain old settings.
// GGA + RMC every epoch, TXT diagnostics; mandatory reserved numeric fields=0.
constexpr const char* kSentenceProfile = "PCAS03,1,0,0,0,1,0,0,1,0,0,,,0,0";

bool probe_baud(uint32_t baud) {
    if (!running || open_uart(baud) != ESP_OK) return false;
    send_cas("PCAS06,0");
    const int64_t deadline = esp_timer_get_time() + 1800000;
    char line[192] = {};
    size_t used = 0;
    while (running && esp_timer_get_time() < deadline) {
        uart_event_t event;
        if (!uart_queue || xQueueReceive(uart_queue, &event, pdMS_TO_TICKS(100)) != pdTRUE) continue;
        if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL) {
            uart_flush_input(BOARD_GPS_UART);
            xQueueReset(uart_queue);
            used = 0;
            continue;
        }
        if (event.type != UART_DATA) continue;
        size_t remaining = event.size;
        uint8_t bytes[kReadChunkSize];
        while (remaining && running) {
            const int count = uart_read_bytes(BOARD_GPS_UART, bytes,
                std::min(remaining, sizeof(bytes)), 0);
            if (count <= 0) break;
            remaining -= count;
            for (int index = 0; index < count; ++index) {
                const uint8_t byte = bytes[index];
                if (byte == '\r' || byte == '\n') {
                    if (used && valid_sentence(line)) {
                        if (std::strlen(line) > 7 && std::strncmp(line + 3, "TXT,", 4) == 0)
                            ESP_LOGI(TAG, "receiver: %s", line);
                        return true;
                    }
                    used = 0;
                } else if (byte == '$') {
                    used = 1;
                    line[0] = '$';
                    line[1] = '\0';
                } else if (used && used + 1 < sizeof(line)) {
                    line[used++] = static_cast<char>(byte);
                    line[used] = '\0';
                } else used = 0;
            }
        }
    }
    return false;
}

void gps_task(void*) {
    const uint32_t started_ms = enabled_at_ms;
    uint32_t active_baud = 0;
    if (probe_baud(preferred_baud)) active_baud = preferred_baud;
    for (uint32_t baud : kProbeBauds) {
        if (!running || active_baud) break;
        if (baud != preferred_baud && probe_baud(baud)) active_baud = baud;
    }
    if (!active_baud || !running) {
        if (running) ESP_LOGE(TAG, "no valid UART stream; check RX/TX and ON/OFF wiring (not a satellite-fix timeout)");
        close_uart_and_finish();
        return;
    }
    ESP_LOGI(TAG, "valid NMEA at %lu baud", static_cast<unsigned long>(active_baud));
    send_cas(kSentenceProfile);
    if (active_baud != kTargetBaud) {
        const uint32_t original_baud = active_baud;
        send_cas("PCAS02,1000");
        send_cas("PCAS01,5");
        vTaskDelay(pdMS_TO_TICKS(180));
        if (probe_baud(kTargetBaud)) {
            active_baud = kTargetBaud;
        } else if (running && probe_baud(original_baud)) {
            active_baud = original_baud;
            ESP_LOGW(TAG, "baud change not confirmed; continuing at %lu",
                     static_cast<unsigned long>(original_baud));
        } else {
            ESP_LOGE(TAG, "UART unavailable after baud change");
            close_uart_and_finish();
            return;
        }
    }
    if (!running) { close_uart_and_finish(); return; }
    preferred_baud = active_baud;
    // No PCAS10 reset is needed to resume. In particular, never clear ephemeris
    // or backup data just because the user opens the instrument.
    send_cas(kSentenceProfile);
    send_cas("PCAS06,2"); // Log receiver mode without changing constellations.
    uint8_t requested_hz = update_hz.load();
    uint8_t commanded_hz = apply_rate(requested_hz, active_baud);
    gps_detail::Navigation navigation(gps_state_copy());
    char line[192] = {};
    char last_txt[192] = {};
    size_t used = 0;
    uint32_t complete_lines = 0, checksum_errors = 0;
    uint32_t previous_epochs = 0, previous_rejected = 0;
    uint32_t last_health_ms = esp_timer_get_time() / 1000ULL;
    bool ever_fixed = false;
    while (running) {
        if (trip_reset_requested.exchange(false)) {
            navigation.reset_trip();
            publish_navigation(navigation.state);
        }
        if (requested_hz != update_hz.load()) {
            requested_hz = update_hz.load();
            commanded_hz = apply_rate(requested_hz, active_baud);
        }
        uart_event_t event;
        if (uart_queue && xQueueReceive(uart_queue, &event, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL) {
                ESP_LOGW(TAG, "UART receive overflow; resetting input queue");
                uart_flush_input(BOARD_GPS_UART);
                xQueueReset(uart_queue);
                used = 0;
            } else if (event.type == UART_BREAK || event.type == UART_PARITY_ERR ||
                       event.type == UART_FRAME_ERR) {
                ESP_LOGW(TAG, "UART event error: %d", event.type);
                used = 0;
            } else if (event.type == UART_DATA) {
                size_t remaining = event.size;
                uint8_t bytes[kReadChunkSize];
                while (remaining && running) {
                    const int count = uart_read_bytes(BOARD_GPS_UART, bytes,
                        std::min(remaining, sizeof(bytes)), 0);
                    if (count <= 0) break;
                    remaining -= count;
                    for (int index = 0; index < count; ++index) {
                        const uint8_t byte = bytes[index];
                        if (byte == '\r' || byte == '\n') {
                            if (used) {
                                if (valid_sentence(line)) {
                                    ++complete_lines;
                                    if (std::strlen(line) > 7 && std::strncmp(line + 3, "TXT,", 4) == 0 &&
                                        std::strcmp(line, last_txt) != 0) {
                                        ESP_LOGI(TAG, "receiver: %s", line);
                                        std::snprintf(last_txt, sizeof(last_txt), "%s", line);
                                    }
                                    const uint32_t received_ms = esp_timer_get_time() / 1000ULL;
                                    const bool had_fix = navigation.state.valid;
                                    const uint32_t epochs = navigation.rmc_epochs;
                                    if (navigation.process(line, received_ms) == gps_detail::SentenceResult::UPDATED) {
                                        publish_navigation(navigation.state);
                                        if (navigation.state.valid && epochs != navigation.rmc_epochs)
                                            sync_time(navigation.epoch_ms());
                                        if (!had_fix && navigation.state.valid) {
                                            ESP_LOGI(TAG, "%s fix at %lu ms since ON/OFF high; sats=%u HDOP=%.1f",
                                                     ever_fixed ? "reacquired" : "first",
                                                     static_cast<unsigned long>(received_ms - started_ms),
                                                     navigation.state.details_valid ? navigation.state.satellites : 0,
                                                     navigation.state.details_valid ? navigation.state.hdop_x10 / 10.0 : -1.0);
                                            ever_fixed = true;
                                        } else if (had_fix && !navigation.state.valid) {
                                            ESP_LOGI(TAG, "fix lost; receiver remains active in instrument");
                                        }
                                    }
                                } else ++checksum_errors;
                            }
                            used = 0;
                            line[0] = '\0';
                        } else if (byte == '$') {
                            used = 1;
                            line[0] = '$';
                            line[1] = '\0';
                        } else if (used && used + 1 < sizeof(line)) {
                            line[used++] = static_cast<char>(byte);
                            line[used] = '\0';
                        } else used = 0;
                    }
                }
            }
        }
        const uint32_t now = esp_timer_get_time() / 1000ULL;
        // Expiration is a state change too: notify UI even if UART went silent.
        if (navigation.expire(now)) publish_navigation(navigation.state);
        if (now - last_health_ms >= 10000) {
            const float observed_hz = (navigation.rmc_epochs - previous_epochs) * 1000.0f /
                                      (now - last_health_ms);
            ESP_LOGI(TAG, "NMEA: lines=%lu bad_cs=%lu requested=%u commanded=%u observed_RMC=%.1fHz baud=%lu fix=%d sats=%u HDOP=%.1f speed_rejects=%lu",
                     static_cast<unsigned long>(complete_lines), static_cast<unsigned long>(checksum_errors),
                     requested_hz, commanded_hz, observed_hz, static_cast<unsigned long>(active_baud),
                     navigation.state.valid, navigation.state.details_valid ? navigation.state.satellites : 0,
                     navigation.state.details_valid ? navigation.state.hdop_x10 / 10.0 : -1.0,
                     static_cast<unsigned long>(navigation.rejected_speeds - previous_rejected));
            complete_lines = checksum_errors = 0;
            previous_epochs = navigation.rmc_epochs;
            previous_rejected = navigation.rejected_speeds;
            last_health_ms = now;
        }
    }
    close_uart_and_finish();
}
}

esp_err_t gps_init(uint8_t hz) {
    if (!mutex) mutex = xSemaphoreCreateMutex();
    if (!stopped_signal) stopped_signal = xSemaphoreCreateBinary();
    if (!lifecycle_mutex) lifecycle_mutex = xSemaphoreCreateMutex();
    if (!mutex || !stopped_signal || !lifecycle_mutex) return ESP_ERR_NO_MEM;
    gps_set_update_rate(hz);
    gpio_set_direction(BOARD_GPS_EN, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
    return ESP_OK;
}

esp_err_t gps_start() {
    if (!lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(lifecycle_mutex, portMAX_DELAY);
    if (running) { xSemaphoreGive(lifecycle_mutex); return ESP_OK; }
    if (task_handle) {
        // A worker that failed detection may still be cleaning up its UART.
        if (xSemaphoreTake(stopped_signal, pdMS_TO_TICKS(kStopTimeoutMs)) != pdTRUE) {
            xSemaphoreGive(lifecycle_mutex);
            return ESP_ERR_TIMEOUT;
        }
        task_handle = nullptr;
    }
    xSemaphoreTake(stopped_signal, 0);
    running = true;
    enabled_at_ms = esp_timer_get_time() / 1000ULL;
    gpio_set_level(BOARD_GPS_EN, BOARD_GPS_EN_ACTIVE_LEVEL);
    ESP_LOGI(TAG, "ON/OFF high: enable receiver for instrument");
    vTaskDelay(pdMS_TO_TICKS(250));
    const bool created = xTaskCreatePinnedToCoreWithCaps(
        gps_task, "gps", 6144, nullptr, 8, &task_handle, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!created) {
        running = false;
        task_handle = nullptr;
        gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
    }
    xSemaphoreGive(lifecycle_mutex);
    return created ? ESP_OK : ESP_ERR_NO_MEM;
}

void gps_stop() {
    if (!lifecycle_mutex) return;
    xSemaphoreTake(lifecycle_mutex, portMAX_DELAY);
    running = false;
    if (task_handle) {
        if (xSemaphoreTake(stopped_signal, pdMS_TO_TICKS(kStopTimeoutMs)) != pdTRUE) {
            ESP_LOGE(TAG, "GPS task stop timed out; force-stopping worker");
            vTaskDeleteWithCaps(task_handle);
            disable_receiver();
        }
        task_handle = nullptr;
        ESP_LOGI(TAG, "ON/OFF low: receiver shutdown; VDD/VBAT are not switched by firmware");
    }
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
    xSemaphoreGive(lifecycle_mutex);
}

void gps_set_update_rate(uint8_t hz) { update_hz = (hz == 1 || hz == 2 || hz == 5 || hz == 10) ? hz : 10; }

void gps_reset_trip() {
    if (!mutex) return;
    trip_reset_requested = true;
    xSemaphoreTake(mutex, portMAX_DELAY);
    state.trip_km = 0;
    state.max_speed_kmh = 0;
    xSemaphoreGive(mutex);
    state_revision.fetch_add(1, std::memory_order_relaxed);
}

GpsState gps_state_copy() {
    GpsState copy;
    if (!mutex) return copy;
    xSemaphoreTake(mutex, portMAX_DELAY);
    copy = state;
    xSemaphoreGive(mutex);
    return copy;
}

uint32_t gps_state_revision() {
    return state_revision.load(std::memory_order_relaxed);
}

bool gps_is_running() { return running; }
