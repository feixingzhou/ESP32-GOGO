#include "weather.h"

#include "sdkconfig.h"
#ifndef CONFIG_BOARD_MODEL
#define CONFIG_BOARD_MODEL "ESP32-GOGO"
#endif
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network.h"

namespace {
// Keep chain validation in mbedTLS so its path builder can use a trusted
// GTS R4 key even when the endpoint sends the legacy cross-signed R4.
extern const char weather_roots_start[] asm("_binary_weather_roots_pem_start");
constexpr const char* TAG = "weather";
SemaphoreHandle_t mutex;
TaskHandle_t task_handle;
std::atomic_bool running;
std::atomic_bool refresh_requested;
std::atomic_bool network_active;
std::atomic_bool transport_busy;
std::atomic_uint32_t state_revision;
std::atomic_uint32_t fetch_revision;
WeatherState state;
struct Location {
    double latitude = 0;
    double longitude = 0;
    char district[64] = {};
    bool valid = false;
};
Location saved_location;
uint32_t location_generation;
uint32_t last_reverse_attempt_ms;
bool reverse_attempted;

bool valid_coordinates(double lat, double lon) {
    return std::isfinite(lat) && std::isfinite(lon) &&
           std::abs(lat) <= 90 && std::abs(lon) <= 180;
}

struct ResponseBuffer { char data[8192]; size_t used; bool overflow; };
// Task-only response storage belongs in PSRAM, never on the TLS call stack
// or in the internal BSS needed by Wi-Fi and the HTTP server.
ResponseBuffer* response_buffer;

esp_err_t http_event(esp_http_client_event_t* event) {
    auto* response = static_cast<ResponseBuffer*>(event->user_data);
    if (event->event_id == HTTP_EVENT_ON_DATA && response && event->data_len > 0) {
        const size_t copy = std::min<size_t>(event->data_len, sizeof(response->data) - response->used - 1);
        if (copy != static_cast<size_t>(event->data_len)) response->overflow = true;
        std::memcpy(response->data + response->used, event->data, copy);
        response->used += copy;
        response->data[response->used] = '\0';
    }
    return ESP_OK;
}

bool number(cJSON* object, const char* name, double& output) {
    cJSON* value = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsNumber(value)) return false;
    output = value->valuedouble;
    return true;
}

bool request(const char* url, int timeout_ms = 12000) {
    if (!network_active || !response_buffer) return false;
    std::memset(response_buffer, 0, sizeof(*response_buffer));
    esp_http_client_config_t config = {};
    config.url = url;
    config.user_agent = CONFIG_BOARD_MODEL "/0.1 (personal GPS weather display)";
    config.event_handler = http_event;
    config.user_data = response_buffer;
    config.timeout_ms = timeout_ms;
    config.cert_pem = weather_roots_start;
    config.buffer_size = 1024;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    const esp_err_t result = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    return result == ESP_OK && status == 200 && !response_buffer->overflow;
}

void resolve_district(Location& location, uint32_t generation, double lat, double lon) {
    const uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
    if (location.district[0] || (reverse_attempted && now - last_reverse_attempt_ms < 120000)) return;
    last_reverse_attempt_ms = now;
    reverse_attempted = true;
    char url[224];
    std::snprintf(url, sizeof(url),
        "https://nominatim.openstreetmap.org/reverse?format=jsonv2&zoom=12&layer=address"
        "&addressdetails=1&accept-language=en&lat=%.2f&lon=%.2f", lat, lon);
    if (!request(url, 6000)) return;
    cJSON* root = cJSON_ParseWithLength(response_buffer->data, response_buffer->used);
    const auto* address = cJSON_GetObjectItemCaseSensitive(root, "address");
    constexpr const char* district_keys[]{"city_district", "borough", "county", "city", "town", "municipality"};
    for (const char* key : district_keys) {
        const char* name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(address, key));
        if (!name || !*name || std::strlen(name) >= sizeof(location.district)) continue;
        strlcpy(location.district, name, sizeof(location.district));
        break;
    }
    cJSON_Delete(root);
    if (!location.district[0]) return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (location_generation == generation) {
        strlcpy(saved_location.district, location.district, sizeof(saved_location.district));
        strlcpy(state.district, location.district, sizeof(state.district));
        state_revision.fetch_add(1, std::memory_order_relaxed);
    }
    xSemaphoreGive(mutex);
}

bool fetch() {
    xSemaphoreTake(mutex, portMAX_DELAY);
    const uint32_t generation = location_generation;
    Location location = saved_location;
    xSemaphoreGive(mutex);
    if (!location.valid) return false;
    const double lat = std::round(location.latitude * 100.0) / 100.0;
    const double lon = std::round(location.longitude * 100.0) / 100.0;
    resolve_district(location, generation, lat, lon);

    char url[768];
    std::snprintf(url, sizeof(url),
        "https://api.open-meteo.com/v1/forecast?latitude=%.7f&longitude=%.7f&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,cloud_cover,surface_pressure,visibility,wind_speed_10m,wind_direction_10m,wind_gusts_10m&hourly=temperature_2m,relative_humidity_2m,precipitation_probability,precipitation&forecast_hours=13&timezone=auto",
        lat, lon);
    if (!request(url)) {
        if (network_active) ESP_LOGW(TAG, "forecast request failed");
        return false;
    }

    cJSON* root = cJSON_ParseWithLength(response_buffer->data, response_buffer->used);
    cJSON* current = root ? cJSON_GetObjectItemCaseSensitive(root, "current") : nullptr;
    if (!cJSON_IsObject(current)) { cJSON_Delete(root); return false; }
    WeatherState parsed;
    double value;
    if (!number(current, "temperature_2m", value)) { cJSON_Delete(root); return false; }
    parsed.temperature_c = value;
    if (number(current, "apparent_temperature", value)) parsed.apparent_temperature_c = value;
    if (number(current, "relative_humidity_2m", value)) parsed.humidity = value;
    if (number(current, "weather_code", value)) parsed.weather_code = value;
    if (number(current, "wind_speed_10m", value)) parsed.wind_speed_kmh = value;
    if (number(current, "wind_gusts_10m", value)) parsed.wind_gust_kmh = value;
    if (number(current, "wind_direction_10m", value)) parsed.wind_direction_deg = value;
    if (number(current, "surface_pressure", value)) parsed.surface_pressure_hpa = value;
    if (number(current, "cloud_cover", value)) parsed.cloud_cover = value;
    // Open-Meteo returns visibility in metres; the UI presents kilometres.
    if (number(current, "visibility", value)) parsed.visibility_km = value / 1000.0;
    parsed.valid = parsed.online = parsed.fetched_online = true;
    parsed.updated_epoch = std::time(nullptr);
    strlcpy(parsed.district, location.district[0] ? location.district : "当前位置",
            sizeof(parsed.district));
    cJSON* hourly = cJSON_GetObjectItemCaseSensitive(root, "hourly");
    cJSON* temperatures = hourly ? cJSON_GetObjectItemCaseSensitive(hourly, "temperature_2m") : nullptr;
    cJSON* humidities = hourly ? cJSON_GetObjectItemCaseSensitive(hourly, "relative_humidity_2m") : nullptr;
    cJSON* precipitation_probabilities = hourly ? cJSON_GetObjectItemCaseSensitive(hourly, "precipitation_probability") : nullptr;
    cJSON* precipitations = hourly ? cJSON_GetObjectItemCaseSensitive(hourly, "precipitation") : nullptr;
    if (cJSON_IsArray(temperatures)) {
        parsed.hourly_count = std::min<int>(cJSON_GetArraySize(temperatures), APP_WEATHER_HOURS);
        for (uint8_t index = 0; index < parsed.hourly_count; ++index) {
            cJSON* temperature = cJSON_GetArrayItem(temperatures, index);
            cJSON* humidity = cJSON_IsArray(humidities) ? cJSON_GetArrayItem(humidities, index) : nullptr;
            cJSON* probability = cJSON_IsArray(precipitation_probabilities) ? cJSON_GetArrayItem(precipitation_probabilities, index) : nullptr;
            cJSON* precipitation = cJSON_IsArray(precipitations) ? cJSON_GetArrayItem(precipitations, index) : nullptr;
            if (cJSON_IsNumber(temperature)) parsed.hourly_temperature_c[index] = temperature->valuedouble;
            if (cJSON_IsNumber(humidity)) parsed.hourly_humidity[index] = humidity->valueint;
            if (cJSON_IsNumber(probability)) parsed.hourly_precipitation_probability[index] = probability->valueint;
            if (cJSON_IsNumber(precipitation)) parsed.hourly_precipitation_mm[index] = precipitation->valuedouble;
        }
    }
    cJSON_Delete(root);

    std::snprintf(url, sizeof(url),
        "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.7f&longitude=%.7f&current=us_aqi",
        lat, lon);
    if (request(url)) {
        root = cJSON_ParseWithLength(response_buffer->data, response_buffer->used);
        current = root ? cJSON_GetObjectItemCaseSensitive(root, "current") : nullptr;
        if (cJSON_IsObject(current) && number(current, "us_aqi", value)) {
            parsed.us_aqi = static_cast<int16_t>(std::lround(value));
        }
        cJSON_Delete(root);
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (!network_active || location_generation != generation) {
        xSemaphoreGive(mutex);
        return false;
    }
    state = parsed;
    xSemaphoreGive(mutex);
    state_revision.fetch_add(1, std::memory_order_relaxed);
    ESP_LOGI(TAG, "updated: %.1f C, %u%%", parsed.temperature_c, parsed.humidity);
    return true;
}

void weather_task(void*) {
    while (running) {
        // Retry readiness while SNTP sets the clock for TLS validation.
        if (network_active && network_sta_connected() && !network_time_synchronized() &&
            refresh_requested.load()) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        if (network_active && network_sta_connected() && refresh_requested.exchange(false)) {
            transport_busy = true;
            response_buffer = static_cast<ResponseBuffer*>(heap_caps_malloc(
                sizeof(ResponseBuffer), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            const bool updated = response_buffer && fetch();
            if (!response_buffer) ESP_LOGW(TAG, "no PSRAM for weather response");
            if (!updated && network_active) {
                xSemaphoreTake(mutex, portMAX_DELAY);
                const bool was_live = state.fetched_online;
                state.fetched_online = false;
                xSemaphoreGive(mutex);
                if (was_live) state_revision.fetch_add(1, std::memory_order_relaxed);
            }
            heap_caps_free(response_buffer);
            response_buffer = nullptr;
            transport_busy = false;
            fetch_revision.fetch_add(1, std::memory_order_relaxed);
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60000));
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (task_handle == xTaskGetCurrentTaskHandle()) task_handle = nullptr;
    xSemaphoreGive(mutex);
    vTaskDeleteWithCaps(nullptr);
}
}

esp_err_t weather_init(const Settings& settings) {
    mutex = xSemaphoreCreateMutex();
    if (!mutex) return ESP_ERR_NO_MEM;
    saved_location.latitude = settings.latitude;
    saved_location.longitude = settings.longitude;
    saved_location.valid = settings.location_valid &&
        valid_coordinates(settings.latitude, settings.longitude);
    strlcpy(saved_location.district, settings.district, sizeof(saved_location.district));
    if (saved_location.valid)
        strlcpy(state.district, saved_location.district[0] ? saved_location.district : "当前位置",
                sizeof(state.district));
    if (saved_location.valid && settings.weather_cache_valid &&
        std::strncmp(settings.weather_district, "IP", 2) != 0) {
        state.valid = true;
        state.temperature_c = settings.weather_temperature_c;
        state.apparent_temperature_c = settings.weather_apparent_c;
        state.humidity = settings.weather_humidity;
        state.weather_code = settings.weather_code;
        state.updated_epoch = settings.weather_updated_epoch;
        state.hourly_count = settings.weather_hourly_count;
        std::copy_n(settings.weather_hourly_c, APP_WEATHER_HOURS, state.hourly_temperature_c);
        std::copy_n(settings.weather_hourly_humidity, APP_WEATHER_HOURS, state.hourly_humidity);
        std::copy_n(settings.weather_hourly_precipitation_probability, APP_WEATHER_HOURS, state.hourly_precipitation_probability);
        std::copy_n(settings.weather_hourly_precipitation_mm, APP_WEATHER_HOURS, state.hourly_precipitation_mm);
        state.wind_speed_kmh = settings.weather_wind_speed_kmh;
        state.wind_gust_kmh = settings.weather_wind_gust_kmh;
        state.surface_pressure_hpa = settings.weather_surface_pressure_hpa;
        state.visibility_km = settings.weather_visibility_km;
        state.us_aqi = settings.weather_us_aqi;
        state.wind_direction_deg = settings.weather_wind_direction_deg;
        state.cloud_cover = settings.weather_cloud_cover;
        state_revision.fetch_add(1, std::memory_order_relaxed);
    }
    running = true;
    refresh_requested = true;
    return xTaskCreatePinnedToCoreWithCaps(
               weather_task, "weather", 12288, nullptr, 5, &task_handle,
               tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}

void weather_set_location(bool valid, double lat, double lon, const char* place) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    valid = valid && valid_coordinates(lat, lon);
    const bool moved = valid != saved_location.valid || (valid &&
        (lat != saved_location.latitude || lon != saved_location.longitude));
    if (moved) {
        saved_location.latitude = lat;
        saved_location.longitude = lon;
        saved_location.valid = valid;
        strlcpy(saved_location.district, place ? place : "", sizeof(saved_location.district));
        ++location_generation;
        state = {};
        if (valid) strlcpy(state.district, saved_location.district[0] ? saved_location.district :
                           "当前位置", sizeof(state.district));
        state_revision.fetch_add(1, std::memory_order_relaxed);
    }
    xSemaphoreGive(mutex);
    if (moved) weather_request_refresh();
}

bool weather_gps_district(double lat, double lon, char (&district)[64]) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool known = saved_location.valid && lat == saved_location.latitude &&
                       lon == saved_location.longitude && saved_location.district[0];
    if (known) strlcpy(district, saved_location.district, sizeof(district));
    xSemaphoreGive(mutex);
    return known;
}

namespace {
void wake_weather_worker() {
    TaskHandle_t worker = nullptr;
    if (mutex) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        worker = task_handle;
        xSemaphoreGive(mutex);
    }
    if (worker) xTaskNotifyGive(worker);
}
}

bool weather_transport_idle() { return !transport_busy; }

void weather_set_network_active(bool enabled) {
    if (network_active.exchange(enabled) != enabled && enabled) wake_weather_worker();
}

void weather_request_refresh() {
    refresh_requested = true;
    wake_weather_worker();
}

WeatherState weather_state_copy() {
    WeatherState copy;
    if (!mutex) return copy;
    xSemaphoreTake(mutex, portMAX_DELAY);
    copy = state;
    xSemaphoreGive(mutex);
    return copy;
}

uint32_t weather_state_revision() {
    return state_revision.load(std::memory_order_relaxed);
}

uint32_t weather_fetch_revision() {
    return fetch_revision.load(std::memory_order_relaxed);
}

void weather_stop() {
    running = false;
    TaskHandle_t worker = nullptr;
    if (mutex) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        worker = task_handle;
        task_handle = nullptr;
        xSemaphoreGive(mutex);
    }
    if (worker) xTaskNotifyGive(worker);
}
