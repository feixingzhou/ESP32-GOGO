#include "gps.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
constexpr uint32_t kFreshMs = 1800;
constexpr float kStationaryKmh = 1.5f;
constexpr size_t kRxBufferSize = 4096;
constexpr size_t kUartEventDepth = 20;
constexpr size_t kReadChunkSize = 256;
// A cold receiver can spend about 11 seconds probing supported baud rates.
constexpr uint32_t kStopTimeoutMs = 13000;

SemaphoreHandle_t mutex;
SemaphoreHandle_t stopped_signal;
TaskHandle_t task_handle;
QueueHandle_t uart_queue;
std::atomic_bool running;
std::atomic_uint8_t update_hz{10};
std::atomic_uint32_t state_revision;
GpsState state;

uint8_t checksum(const char* sentence) {
    uint8_t value = 0;
    for (const char* p = sentence + 1; *p != '\0' && *p != '*'; ++p) value ^= static_cast<uint8_t>(*p);
    return value;
}

bool valid_sentence(const char* sentence) {
    const char* star = std::strchr(sentence, '*');
    return sentence[0] == '$' && star != nullptr && std::strlen(star) >= 3 &&
           checksum(sentence) == static_cast<uint8_t>(std::strtoul(star + 1, nullptr, 16));
}

void send_cas(const char* body) {
    uint8_t value = 0;
    for (const char* p = body; *p; ++p) value ^= static_cast<uint8_t>(*p);
    char command[96];
    const int length = std::snprintf(command, sizeof(command), "$%s*%02X\r\n", body, value);
    uart_write_bytes(BOARD_GPS_UART, command, length);
    uart_wait_tx_done(BOARD_GPS_UART, pdMS_TO_TICKS(100));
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
    ESP_RETURN_ON_ERROR(uart_set_pin(BOARD_GPS_UART, BOARD_GPS_TX, BOARD_GPS_RX,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "route UART");
    uart_flush_input(BOARD_GPS_UART);
    return ESP_OK;
}

void close_uart_and_finish() {
    if (uart_is_driver_installed(BOARD_GPS_UART)) uart_driver_delete(BOARD_GPS_UART);
    uart_queue = nullptr;
    xSemaphoreTake(mutex, portMAX_DELAY);
    state.valid = false;
    state.speed_valid = false;
    state.details_valid = false;
    state.speed_kmh = 0.0f;
    xSemaphoreGive(mutex);
    state_revision.fetch_add(1, std::memory_order_relaxed);
    gpio_set_direction(BOARD_GPS_RX, GPIO_MODE_INPUT);
    gpio_set_direction(BOARD_GPS_TX, GPIO_MODE_INPUT);
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
    task_handle = nullptr;
    xSemaphoreGive(stopped_signal);
    vTaskDeleteWithCaps(nullptr);
}

bool parse_coordinate(const char* text, char hemisphere, bool latitude, double& output) {
    if (text == nullptr || *text == '\0') return false;
    const double raw = std::strtod(text, nullptr);
    const double degrees = std::floor(raw / 100.0);
    output = degrees + (raw - degrees * 100.0) / 60.0;
    if ((latitude && hemisphere == 'S') || (!latitude && hemisphere == 'W')) output = -output;
    return true;
}

int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + doe - 719468;
}

void sync_time(const char* utc, const char* date) {
    if (std::strlen(utc) < 6 || std::strlen(date) < 6) return;
    const auto pair = [](const char* p) { return (p[0] - '0') * 10 + p[1] - '0'; };
    const int hour = pair(utc), minute = pair(utc + 2), day = pair(date);
    int second = pair(utc + 4);
    const int month = pair(date + 2), year2 = pair(date + 4);
    const int year = year2 >= 80 ? 1900 + year2 : 2000 + year2;
    if (year < 2024 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || minute > 59 || second > 60) return;
    if (second == 60) second = 59;
    timeval tv = {};
    tv.tv_sec = days_from_civil(year, month, day) * 86400LL + hour * 3600 + minute * 60 + second;
    const char* dot = std::strchr(utc, '.');
    int scale = 100000;
    for (const char* p = dot ? dot + 1 : utc + std::strlen(utc); *p >= '0' && *p <= '9' && scale; ++p) {
        tv.tv_usec += (*p - '0') * scale;
        scale /= 10;
    }
    // RMC arrives every fix cycle (up to 10 Hz). Stepping the clock on every
    // sentence fights SNTP and needlessly perturbs timers, so only correct
    // the system time when the drift exceeds two seconds.
    const time_t current = std::time(nullptr);
    const int64_t drift = static_cast<int64_t>(tv.tv_sec) -
                          static_cast<int64_t>(current);
    if (drift > 2 || drift < -2) settimeofday(&tv, nullptr);
}

void apply_rate() {
    const uint8_t hz = update_hz.load();
    const char* body = hz == 10 ? "PCAS02,100" : hz == 5 ? "PCAS02,200" : hz == 2 ? "PCAS02,500" : "PCAS02,1000";
    send_cas(body);
}

void process_sentence(char* sentence, uint32_t now_ms, uint32_t& last_rmc_ms,
                      uint32_t& last_gga_ms, bool& rmc_valid, bool& gga_valid,
                      bool& previous_moving) {
    char* star = std::strchr(sentence, '*');
    if (star) *star = '\0';
    char* fields[24] = {};
    size_t count = 1;
    fields[0] = sentence;
    for (char* p = sentence; *p && count < 24; ++p) {
        if (*p == ',') { *p = '\0'; fields[count++] = p + 1; }
    }
    const size_t type_length = std::strlen(fields[0]);
    if (type_length < 3) return;
    const char* type = fields[0] + type_length - 3;

    bool changed = false;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (std::strcmp(type, "GGA") == 0 && count > 9) {
        changed = true;
        gga_valid = std::atoi(fields[6]) >= 1;
        state.details_valid = gga_valid;
        state.satellites = static_cast<uint8_t>(std::atoi(fields[7]));
        state.hdop_x10 = static_cast<uint16_t>(std::strtof(fields[8], nullptr) * 10.0f + 0.5f);
        state.altitude_m = std::strtof(fields[9], nullptr);
        last_gga_ms = now_ms;
    } else if (std::strcmp(type, "RMC") == 0 && count > 9) {
        changed = true;
        rmc_valid = fields[2][0] == 'A';
        double latitude = 0, longitude = 0;
        if (rmc_valid) rmc_valid = parse_coordinate(fields[3], fields[4][0], true, latitude) &&
                                   parse_coordinate(fields[5], fields[6][0], false, longitude);
        if (rmc_valid) {
            const float speed = std::strtof(fields[7], nullptr) * 1.852f;
            const bool moving = speed >= kStationaryKmh;
            if (previous_moving && moving && last_rmc_ms) {
                const uint32_t interval = now_ms - last_rmc_ms;
                if (interval < kFreshMs) state.trip_km += speed * interval / 3600000.0f;
            }
            state.speed_kmh = moving ? speed : 0.0f;
            if (previous_moving && moving && speed > state.max_speed_kmh) state.max_speed_kmh = speed;
            state.heading_deg = std::strtof(fields[8], nullptr);
            state.latitude = latitude;
            state.longitude = longitude;
            state.has_fix = true;
            state.speed_valid = true;
            previous_moving = moving;
            sync_time(fields[1], fields[9]);
        }
        last_rmc_ms = now_ms;
    }
    state.valid = rmc_valid || gga_valid;
    xSemaphoreGive(mutex);
    if (changed) state_revision.fetch_add(1, std::memory_order_relaxed);
}

bool probe_baud(uint32_t baud) {
    if (open_uart(baud) != ESP_OK) return false;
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
                    if (used && valid_sentence(line)) return true;
                    used = 0;
                    line[0] = '\0';
                } else if (used + 1 < sizeof(line)) {
                    line[used++] = static_cast<char>(byte);
                    line[used] = '\0';
                } else {
                    used = 0;
                }
            }
        }
    }
    return false;
}

void gps_task(void*) {
    uint32_t active_baud = 0;
    for (uint32_t baud : kProbeBauds) {
        if (!running) break;
        if (!probe_baud(baud)) continue;
        active_baud = baud;
        ESP_LOGI(TAG, "valid NMEA at %lu baud", static_cast<unsigned long>(baud));
        if (baud != kTargetBaud) {
            send_cas("PCAS01,5");
            vTaskDelay(pdMS_TO_TICKS(180));
            active_baud = open_uart(kTargetBaud) == ESP_OK ? kTargetBaud : 0;
        }
        break;
    }
    if (!active_baud) {
        ESP_LOGE(TAG, "no valid NMEA stream found");
        running = false;
        close_uart_and_finish();
        return;
    }

    send_cas("PCAS03,1,,,,1,,,,,,,,,,");
    apply_rate();
    char line[192] = {};
    size_t used = 0;
    uint32_t last_rmc_ms = 0, last_gga_ms = 0;
    bool rmc_valid = false, gga_valid = false, previous_moving = false;
    uint8_t applied_hz = update_hz.load();
    uint32_t complete_lines = 0;
    uint32_t checksum_errors = 0;
    uint32_t next_health_log_ms = esp_timer_get_time() / 1000ULL + 10000;
    while (running) {
        if (applied_hz != update_hz.load()) { apply_rate(); applied_hz = update_hz.load(); }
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
                                    process_sentence(line, esp_timer_get_time() / 1000ULL,
                                        last_rmc_ms, last_gga_ms, rmc_valid,
                                        gga_valid, previous_moving);
                                    ++complete_lines;
                                } else {
                                    ++checksum_errors;
                                }
                            }
                            used = 0;
                            line[0] = '\0';
                        } else if (used + 1 < sizeof(line)) {
                            line[used++] = static_cast<char>(byte);
                            line[used] = '\0';
                        } else {
                            used = 0;
                        }
                    }
                }
            }
        }
        const uint32_t now = esp_timer_get_time() / 1000ULL;
        xSemaphoreTake(mutex, portMAX_DELAY);
        if (last_rmc_ms && now - last_rmc_ms >= kFreshMs) {
            rmc_valid = false;
            state.speed_valid = false;
            state.speed_kmh = 0;
            previous_moving = false;
        }
        if (last_gga_ms && now - last_gga_ms >= kFreshMs) {
            gga_valid = false;
            state.details_valid = false;
        }
        state.valid = rmc_valid || gga_valid;
        xSemaphoreGive(mutex);
        if (static_cast<int32_t>(now - next_health_log_ms) >= 0) {
            ESP_LOGI(TAG, "NMEA health: valid=%lu checksum_errors=%lu rate=%uHz",
                     static_cast<unsigned long>(complete_lines),
                     static_cast<unsigned long>(checksum_errors), applied_hz);
            complete_lines = 0;
            checksum_errors = 0;
            next_health_log_ms = now + 10000;
        }
    }
    close_uart_and_finish();
}
}

esp_err_t gps_init(uint8_t hz) {
    if (!mutex) mutex = xSemaphoreCreateMutex();
    if (!stopped_signal) stopped_signal = xSemaphoreCreateBinary();
    if (!mutex || !stopped_signal) return ESP_ERR_NO_MEM;
    gps_set_update_rate(hz);
    gpio_set_direction(BOARD_GPS_EN, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
    return ESP_OK;
}

esp_err_t gps_start() {
    if (running.exchange(true)) return ESP_OK;
    xSemaphoreTake(stopped_signal, 0);
    gpio_set_level(BOARD_GPS_EN, BOARD_GPS_EN_ACTIVE_LEVEL);
    vTaskDelay(pdMS_TO_TICKS(250));
    if (xTaskCreatePinnedToCoreWithCaps(
            gps_task, "gps", 6144, nullptr, 8, &task_handle, tskNO_AFFINITY,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        running = false;
        gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void gps_stop() {
    if (!running.exchange(false)) return;
    if (xSemaphoreTake(stopped_signal, pdMS_TO_TICKS(kStopTimeoutMs)) != pdTRUE) {
        // Do not leave a task using the UART after the caller has disabled
        // GPS.  This is an exceptional recovery path; normal shutdown is
        // cooperative and signals stopped_signal above.
        ESP_LOGE(TAG, "GPS task stop timed out; force-stopping worker");
        TaskHandle_t worker = task_handle;
        task_handle = nullptr;
        if (worker) vTaskDeleteWithCaps(worker);
        if (uart_is_driver_installed(BOARD_GPS_UART)) uart_driver_delete(BOARD_GPS_UART);
        uart_queue = nullptr;
    }
    gpio_set_level(BOARD_GPS_EN, !BOARD_GPS_EN_ACTIVE_LEVEL);
}

void gps_set_update_rate(uint8_t hz) { update_hz = (hz == 1 || hz == 2 || hz == 5 || hz == 10) ? hz : 10; }

void gps_reset_trip() {
    if (!mutex) return;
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
