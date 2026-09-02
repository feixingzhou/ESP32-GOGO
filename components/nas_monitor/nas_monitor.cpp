#include "nas_monitor.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <type_traits>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network.h"

namespace {
constexpr const char* TAG = "nas";
constexpr size_t kMaxSampleBytes = 2048;
constexpr uint32_t kHeartbeatIntervalMs = 60000;
constexpr uint32_t kIdlePollMs = 1000;
constexpr uint32_t kActivePollMs = 250;

SemaphoreHandle_t mutex;
TaskHandle_t task_handle;
esp_websocket_client_handle_t client;
Settings settings;
NasState state;
std::atomic_bool active;
std::atomic_uint32_t revision;

char sample_buffer[kMaxSampleBytes];
size_t sample_received;
bool sample_open;

bool configured(const Settings& value) {
    return value.nas_url[0] && value.nas_username[0] && value.nas_password[0];
}

// Normalizes the user-supplied server address into a WebSocket URI:
//   ws/wss URLs pass through untouched, http(s) is upgraded to ws(s), and a
//   bare host gets wss:// plus the default stream path.
void normalize_uri(const char (&source)[160], char (&destination)[224]) {
    if (std::strncmp(source, "ws://", 5) == 0 ||
        std::strncmp(source, "wss://", 6) == 0) {
        strlcpy(destination, source, sizeof(destination));
    } else {
        const char* scheme = "wss://";
        const char* body = source;
        if (std::strncmp(source, "http://", 7) == 0) {
            scheme = "ws://";
            body = source + 7;
        } else if (std::strncmp(source, "https://", 8) == 0) {
            body = source + 8;
        }
        strlcpy(destination, scheme, sizeof(destination));
        strlcat(destination, body, sizeof(destination));
    }
    // A bare host (no path component) needs the default stream endpoint.
    const char* after_scheme = std::strstr(destination, "://");
    const char* host = after_scheme ? after_scheme + 3 : destination;
    if (!std::strchr(host, '/')) {
        strlcat(destination, "/api/v1/stream", sizeof(destination));
    }
}

void publish(const NasState& next) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    state = next;
    xSemaphoreGive(mutex);
    revision.fetch_add(1, std::memory_order_relaxed);
}

void parse_sample(const char* payload, size_t length) {
    NasState next = nas_monitor_state_copy();
    cJSON* root = cJSON_ParseWithLength(payload, length);
    if (!root) {
        ESP_LOGW(TAG, "invalid sample JSON (%u bytes)",
                 static_cast<unsigned>(length));
        return;
    }
    const auto number = [root](const char* key, float& output) {
        cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
        if (!cJSON_IsNumber(value)) return false;
        output = static_cast<float>(value->valuedouble);
        return true;
    };
    const auto unsigned_number = [root](const char* key, auto& output) {
        cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
        if (!cJSON_IsNumber(value) || value->valuedouble < 0) return false;
        output = static_cast<std::remove_reference_t<decltype(output)>>(
            value->valuedouble);
        return true;
    };

    number("cpu", next.cpu_percent);
    number("mem", next.memory_percent);
    number("cpu_temp", next.cpu_temperature_c);
    if (!unsigned_number("cpu_mhz", next.cpu_frequency_mhz)) {
        unsigned_number("cpu_freq_mhz", next.cpu_frequency_mhz);
    }
    unsigned_number("mem_total_bytes", next.memory_total_bytes);
    if (!unsigned_number("mem_available_bytes", next.memory_available_bytes)) {
        unsigned_number("mem_free_bytes", next.memory_available_bytes);
    }
    unsigned_number("fan_rpm", next.fan_rpm);

    cJSON* lan = cJSON_GetObjectItemCaseSensitive(root, "lan1");
    cJSON* rx = lan ? cJSON_GetObjectItemCaseSensitive(lan, "rx_bps") : nullptr;
    cJSON* tx = lan ? cJSON_GetObjectItemCaseSensitive(lan, "tx_bps") : nullptr;
    if (cJSON_IsNumber(rx)) next.lan_rx_bps = static_cast<uint32_t>(rx->valuedouble);
    if (cJSON_IsNumber(tx)) next.lan_tx_bps = static_cast<uint32_t>(tx->valuedouble);

    cJSON* disks = cJSON_GetObjectItemCaseSensitive(root, "disks");
    if (cJSON_IsArray(disks)) {
        for (size_t index = 0; index < APP_NAS_DISK_COUNT; ++index) {
            cJSON* disk = cJSON_GetArrayItem(disks, index);
            if (!disk) continue;
            cJSON* used = cJSON_GetObjectItemCaseSensitive(disk, "used_pct");
            cJSON* online = cJSON_GetObjectItemCaseSensitive(disk, "online");
            cJSON* name = cJSON_GetObjectItemCaseSensitive(disk, "name");
            next.disk_online[index] = cJSON_IsTrue(online);
            if (cJSON_IsNumber(used)) {
                next.disk_used_percent[index] =
                    static_cast<float>(used->valuedouble);
            }
            const auto disk_number = [disk](const char* key, uint64_t& output) {
                cJSON* value = cJSON_GetObjectItemCaseSensitive(disk, key);
                if (!cJSON_IsNumber(value) || value->valuedouble < 0) return false;
                output = static_cast<uint64_t>(value->valuedouble);
                return true;
            };
            if (!disk_number("total_bytes", next.disk_total_bytes[index])) {
                disk_number("size_bytes", next.disk_total_bytes[index]);
            }
            if (!disk_number("available_bytes", next.disk_available_bytes[index])) {
                disk_number("free_bytes", next.disk_available_bytes[index]);
            }
            if (cJSON_IsString(name) && name->valuestring) {
                strlcpy(next.disk_name[index], name->valuestring,
                        sizeof(next.disk_name[index]));
            }
        }
    }
    next.valid = true;
    cJSON_Delete(root);
    publish(next);
}

void event(void*, esp_event_base_t, int32_t id, void* raw) {
    NasState next = nas_monitor_state_copy();
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        sample_received = 0;
        sample_open = false;
        next.connected = true;
        publish(next);
        return;
    }
    if (id == WEBSOCKET_EVENT_DISCONNECTED) {
        sample_received = 0;
        sample_open = false;
        next.connected = false;
        publish(next);
        return;
    }
    if (id != WEBSOCKET_EVENT_DATA || !raw) return;
    auto* data = static_cast<esp_websocket_event_data_t*>(raw);
    if (!data->data_ptr || data->data_len <= 0 || data->payload_len <= 0 ||
        data->payload_len > static_cast<int>(kMaxSampleBytes) ||
        data->payload_offset < 0) {
        sample_received = 0;
        sample_open = false;
        return;
    }
    // payload_offset resets to zero for a WebSocket continuation frame. Keep
    // the current message open until its FIN frame arrives; otherwise a
    // 512 B first frame and its small continuation would be parsed as two
    // JSON texts.
    if (!sample_open) {
        sample_received = 0;
        sample_open = true;
    }
    if (sample_received + static_cast<size_t>(data->data_len) > kMaxSampleBytes) {
        ESP_LOGW(TAG, "sample too large");
        sample_received = 0;
        sample_open = false;
        return;
    }
    std::memcpy(sample_buffer + sample_received, data->data_ptr, data->data_len);
    sample_received += data->data_len;
    const bool end_of_frame =
        static_cast<size_t>(data->payload_offset) + data->data_len >=
        static_cast<size_t>(data->payload_len);
    if (!data->fin || !end_of_frame) return;
    parse_sample(sample_buffer, sample_received);
    sample_received = 0;
    sample_open = false;
}

void drop() {
    if (!client) return;
    esp_websocket_client_stop(client);
    esp_websocket_client_destroy(client);
    client = nullptr;
}

void worker(void*) {
    uint32_t last_heartbeat_ms = 0;
    for (;;) {
        Settings current;
        xSemaphoreTake(mutex, portMAX_DELAY);
        current = settings;
        xSemaphoreGive(mutex);

        const bool wanted = active && configured(current) &&
                            network_sta_connected() && network_sta_dns_ready();
        if (!wanted) {
            drop();
            NasState next = nas_monitor_state_copy();
            next.connected = false;
            next.configured = configured(current);
            publish(next);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kIdlePollMs));
            continue;
        }

        if (!client) {
            char uri[224];
            normalize_uri(current.nas_url, uri);
            esp_websocket_client_config_t config = {};
            config.uri = uri;
            config.username = current.nas_username;
            config.password = current.nas_password;
            config.crt_bundle_attach = esp_crt_bundle_attach;
            config.ping_interval_sec = 60;
            config.network_timeout_ms = 12000;
            config.reconnect_timeout_ms = 10000;
            client = esp_websocket_client_init(&config);
            if (client) {
                esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY,
                                              event, nullptr);
                esp_websocket_client_start(client);
            }
        }

        const uint32_t now_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if (client && esp_websocket_client_is_connected(client) &&
            now_ms - last_heartbeat_ms >= kHeartbeatIntervalMs) {
            static constexpr char kHeartbeat[] = "{\"type\":\"heartbeat\"}";
            esp_websocket_client_send_text(client, kHeartbeat,
                                           sizeof(kHeartbeat) - 1,
                                           pdMS_TO_TICKS(1000));
            last_heartbeat_ms = now_ms;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kActivePollMs));
    }
}
}  // namespace

esp_err_t nas_monitor_init(const Settings& initial) {
    mutex = xSemaphoreCreateMutex();
    if (!mutex) return ESP_ERR_NO_MEM;
    settings = initial;
    state.configured = configured(settings);
    return xTaskCreateWithCaps(worker, "nas", 6144, nullptr, 4, &task_handle,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}

void nas_monitor_set_settings(const Settings& value) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    settings = value;
    xSemaphoreGive(mutex);
    if (task_handle) xTaskNotifyGive(task_handle);
}

void nas_monitor_set_active(bool value) {
    active = value;
    if (task_handle) xTaskNotifyGive(task_handle);
}

NasState nas_monitor_state_copy() {
    NasState copy;
    if (!mutex) return copy;
    xSemaphoreTake(mutex, portMAX_DELAY);
    copy = state;
    xSemaphoreGive(mutex);
    return copy;
}

uint32_t nas_monitor_state_revision() { return revision.load(); }
