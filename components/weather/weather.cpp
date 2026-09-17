#include "weather.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network.h"

namespace {
constexpr const char* TAG = "weather";
SemaphoreHandle_t mutex;
TaskHandle_t task_handle;
std::atomic_bool running;
std::atomic_bool refresh_requested;
std::atomic_uint32_t state_revision;
std::atomic_uint32_t fetch_revision;
WeatherState state;
double latitude;
double longitude;
char district[64] = {};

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

bool request(const char* url) {
    if (!response_buffer) return false;
    std::memset(response_buffer, 0, sizeof(*response_buffer));
    esp_http_client_config_t config = {};
    config.url = url;
    config.event_handler = http_event;
    config.user_data = response_buffer;
    config.timeout_ms = 12000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.buffer_size = 1024;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    const esp_err_t result = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    return result == ESP_OK && status == 200 && !response_buffer->overflow;
}

bool fetch() {
    double lat, lon;
    char place[64];
    xSemaphoreTake(mutex, portMAX_DELAY);
    lat = latitude;
    lon = longitude;
    strlcpy(place, district, sizeof(place));
    xSemaphoreGive(mutex);
    if (lat == 0 && lon == 0) return false;

    char url[768];
    std::snprintf(url, sizeof(url),
        "https://api.open-meteo.com/v1/forecast?latitude=%.7f&longitude=%.7f&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,cloud_cover,surface_pressure,visibility,wind_speed_10m,wind_direction_10m,wind_gusts_10m&hourly=temperature_2m,relative_humidity_2m,precipitation_probability,precipitation&forecast_hours=13&timezone=auto",
        lat, lon);
    if (!request(url)) return false;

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
    strlcpy(parsed.district, place[0] ? place : "当前位置",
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
    state = parsed;
    xSemaphoreGive(mutex);
    state_revision.fetch_add(1, std::memory_order_relaxed);
    ESP_LOGI(TAG, "updated: %.1f C, %u%%", parsed.temperature_c, parsed.humidity);
    return true;
}

void weather_task(void*) {
    while (running) {
        if (network_sta_connected() && refresh_requested.exchange(false)) {
            response_buffer = static_cast<ResponseBuffer*>(heap_caps_malloc(
                sizeof(ResponseBuffer), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (response_buffer) fetch();
            else ESP_LOGW(TAG, "no PSRAM for weather response");
            heap_caps_free(response_buffer);
            response_buffer = nullptr;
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
    latitude = settings.latitude;
    longitude = settings.longitude;
    strlcpy(district, settings.district, sizeof(district));
    if (settings.weather_cache_valid) {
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
        strlcpy(state.district, settings.district, sizeof(state.district));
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

void weather_set_location(double lat, double lon, const char* place) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    latitude = lat;
    longitude = lon;
    if (place) strlcpy(district, place, sizeof(district));
    xSemaphoreGive(mutex);
    weather_request_refresh();
}

void weather_request_refresh() {
    refresh_requested = true;
    TaskHandle_t worker = nullptr;
    if (mutex) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        worker = task_handle;
        xSemaphoreGive(mutex);
    }
    if (worker) xTaskNotifyGive(worker);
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
