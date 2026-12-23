#include "nas_monitor.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <cmath>
#include <limits>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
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
constexpr uint32_t kFirstStartRetryMs = 2000;
constexpr uint32_t kMaxStartRetryMs = 30000;

SemaphoreHandle_t mutex;
TaskHandle_t task_handle;
esp_websocket_client_handle_t client;
Settings settings;
NasState state;
std::atomic_bool active;
std::atomic_bool transport_busy;
std::atomic_uint32_t revision;
std::atomic_uint32_t settings_generation{1};
uint32_t client_generation;
uint32_t last_sample_ms;
std::atomic_bool event_overflow;
struct NasEvent {
    int32_t id;
    uint32_t generation;
    int data_len, payload_len, payload_offset;
    uint8_t op_code;
    bool fin;
    char bytes[kMaxSampleBytes];
};
QueueHandle_t event_queue;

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
    const bool samples_resumed = next.valid && !state.valid;
    state = next;
    xSemaphoreGive(mutex);
    revision.fetch_add(1, std::memory_order_relaxed);
    if (samples_resumed) ESP_LOGI(TAG, "Receiving valid NAS samples");
}

void parse_sample(const char* payload, size_t length) {
    NasState next;
    next.connected = true;
    next.configured = true;
    cJSON* root = cJSON_ParseWithLength(payload, length);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGW(TAG, "invalid sample JSON (%u bytes)",
                 static_cast<unsigned>(length));
        return;
    }
    const auto number = [root](const char* key, float& output) {
        cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
        if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
            std::fabs(value->valuedouble) > std::numeric_limits<float>::max()) return false;
        output = static_cast<float>(value->valuedouble);
        return true;
    };
    const auto unsigned_number = [root](const char* key, auto& output) {
        cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
        using Value = std::remove_reference_t<decltype(output)>;
        if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) || value->valuedouble < 0 ||
            value->valuedouble >= std::ldexp(1.0, std::numeric_limits<Value>::digits)) return false;
        output = static_cast<std::remove_reference_t<decltype(output)>>(
            value->valuedouble);
        return true;
    };

    if (!number("cpu", next.cpu_percent) || !number("mem", next.memory_percent) ||
        next.cpu_percent < 0 || next.cpu_percent > 100 || next.memory_percent < 0 || next.memory_percent > 100) {
        cJSON_Delete(root);
        return;
    }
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
    if (cJSON_IsNumber(rx) && std::isfinite(rx->valuedouble) && rx->valuedouble >= 0 && rx->valuedouble < 4294967296.0)
        next.lan_rx_bps = static_cast<uint32_t>(rx->valuedouble);
    if (cJSON_IsNumber(tx) && std::isfinite(tx->valuedouble) && tx->valuedouble >= 0 && tx->valuedouble < 4294967296.0)
        next.lan_tx_bps = static_cast<uint32_t>(tx->valuedouble);

    cJSON* disks = cJSON_GetObjectItemCaseSensitive(root, "disks");
    if (cJSON_IsArray(disks)) {
        for (size_t index = 0; index < APP_NAS_DISK_COUNT; ++index) {
            cJSON* disk = cJSON_GetArrayItem(disks, index);
            if (!disk) continue;
            cJSON* used = cJSON_GetObjectItemCaseSensitive(disk, "used_pct");
            cJSON* online = cJSON_GetObjectItemCaseSensitive(disk, "online");
            cJSON* name = cJSON_GetObjectItemCaseSensitive(disk, "name");
            next.disk_online[index] = cJSON_IsTrue(online);
            if (cJSON_IsNumber(used) && std::isfinite(used->valuedouble) && used->valuedouble >= 0 && used->valuedouble <= 100) {
                next.disk_used_percent[index] =
                    static_cast<float>(used->valuedouble);
            }
            const auto disk_number = [disk](const char* key, uint64_t& output) {
                cJSON* value = cJSON_GetObjectItemCaseSensitive(disk, key);
                if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) || value->valuedouble < 0 ||
                    value->valuedouble >= std::ldexp(1.0, 64)) return false;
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
    last_sample_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
}

void consume_event(const NasEvent& queued) {
    const int32_t id = queued.id;
    NasState next = nas_monitor_state_copy();
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        sample_received = 0;
        sample_open = false;
        next.connected = true;
        next.valid = false;
        last_sample_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        publish(next);
        return;
    }
    if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED ||
        id == WEBSOCKET_EVENT_FINISH) {
        sample_received = 0;
        sample_open = false;
        next.connected = false;
        next.valid = false;
        publish(next);
        return;
    }
    if (id != WEBSOCKET_EVENT_DATA) return;
    const auto* data = &queued;
    // Control frames may be interleaved with a fragmented text message.
    if (data->op_code != 0 && data->op_code != 1) return;
    if (data->data_len < 0 || data->payload_len < 0 ||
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
    if (data->op_code == 1 && data->payload_offset == 0) {
        sample_received = 0;
        sample_open = true;
    }
    if (!sample_open) return;
    if (sample_received + static_cast<size_t>(data->data_len) > kMaxSampleBytes) {
        ESP_LOGW(TAG, "sample too large");
        sample_received = 0;
        sample_open = false;
        return;
    }
    std::memcpy(sample_buffer + sample_received, data->bytes, data->data_len);
    sample_received += data->data_len;
    const bool end_of_frame =
        static_cast<size_t>(data->payload_offset) + data->data_len >=
        static_cast<size_t>(data->payload_len);
    if (!data->fin || !end_of_frame) return;
    parse_sample(sample_buffer, sample_received);
    sample_received = 0;
    sample_open = false;
}

void event(void* context, esp_event_base_t, int32_t id, void* raw) {
    if (id != WEBSOCKET_EVENT_CONNECTED && id != WEBSOCKET_EVENT_DISCONNECTED &&
        id != WEBSOCKET_EVENT_CLOSED && id != WEBSOCKET_EVENT_FINISH &&
        id != WEBSOCKET_EVENT_DATA) return;
    NasEvent queued = {};
    queued.id = id;
    queued.generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
    if (id == WEBSOCKET_EVENT_DATA) {
        const auto* data = static_cast<const esp_websocket_event_data_t*>(raw);
        if (!data || (data->op_code != 0 && data->op_code != 1)) return;
        if (data->data_len < 0 || data->data_len > static_cast<int>(kMaxSampleBytes) ||
            (data->data_len && !data->data_ptr)) { event_overflow = true; return; }
        queued.data_len = data->data_len;
        queued.payload_len = data->payload_len;
        queued.payload_offset = data->payload_offset;
        queued.op_code = data->op_code;
        queued.fin = data->fin;
        if (queued.data_len) std::memcpy(queued.bytes, data->data_ptr, queued.data_len);
    }
    if (xQueueSend(event_queue, &queued, 0) != pdTRUE) event_overflow = true;
    if (task_handle) xTaskNotifyGive(task_handle);
}

void drop() {
    if (!client) return;
    // Destroy joins a running client and also handles a failed start.
    esp_websocket_client_destroy(client);
    client = nullptr;
    transport_busy = false;
    xQueueReset(event_queue);
    sample_received = 0;
    sample_open = false;
}

void worker(void*) {
    uint32_t last_heartbeat_ms = 0;
    uint32_t retry_generation = 0;
    uint32_t last_start_failure_ms = 0;
    uint32_t start_retry_ms = 0;
    for (;;) {
        Settings current;
        xSemaphoreTake(mutex, portMAX_DELAY);
        current = settings;
        const uint32_t wanted_generation = settings_generation.load();
        xSemaphoreGive(mutex);

        if (client && (client_generation != wanted_generation || event_overflow.exchange(false))) {
            drop();
            NasState next = {};
            next.configured = configured(current);
            publish(next);
        }

        const bool wanted = active && configured(current) &&
                            network_sta_connected() && network_sta_dns_ready();
        if (!wanted || retry_generation != wanted_generation) {
            retry_generation = wanted_generation;
            start_retry_ms = 0;
        }
        if (!wanted) {
            drop();
            NasState next = nas_monitor_state_copy();
            if (next.connected || next.valid || next.configured != configured(current)) {
                next.connected = false;
                next.valid = false;
                next.configured = configured(current);
                publish(next);
            }
            // While active, Wi-Fi and DNS readiness can change without a notification.
            ulTaskNotifyTake(pdTRUE, active ? pdMS_TO_TICKS(kIdlePollMs) : portMAX_DELAY);
            continue;
        }

        const uint32_t before_start_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if (!client && (!start_retry_ms || before_start_ms - last_start_failure_ms >= start_retry_ms)) {
            transport_busy = true;
            if (!active) {
                transport_busy = false;
                continue;
            }
            client_generation = wanted_generation;
            char uri[224];
            normalize_uri(current.nas_url, uri);
            esp_websocket_client_config_t config = {};
            config.uri = uri;
            config.username = current.nas_username;
            config.password = current.nas_password;
            config.crt_bundle_attach = esp_crt_bundle_attach;
            config.ping_interval_sec = 25;
            config.enable_close_reconnect = true;
            config.network_timeout_ms = 12000;
            config.reconnect_timeout_ms = 10000;
            config.task_stack = 8192;
            client = esp_websocket_client_init(&config);
            esp_err_t result = ESP_ERR_NO_MEM;
            if (client) {
                result = esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, event,
                    reinterpret_cast<void*>(static_cast<uintptr_t>(client_generation)));
                if (result == ESP_OK) result = esp_websocket_client_start(client);
            }
            if (result == ESP_OK) {
                start_retry_ms = 0;
            } else {
                drop();
                transport_busy = false;
                last_start_failure_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
                start_retry_ms = start_retry_ms ? std::min(start_retry_ms * 2, kMaxStartRetryMs)
                                               : kFirstStartRetryMs;
                ESP_LOGW(TAG, "WebSocket start: %s, retry in %lu ms; largest internal/PSRAM block %zu/%zu",
                         esp_err_to_name(result), static_cast<unsigned long>(start_retry_ms),
                         heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            }
        }

        NasEvent queued;
        bool send_initial_heartbeat = false;
        while (xQueueReceive(event_queue, &queued, 0) == pdTRUE) {
            if (!active || queued.generation != settings_generation.load()) continue;
            consume_event(queued);
            if (queued.id == WEBSOCKET_EVENT_CONNECTED) {
                ESP_LOGI(TAG, "WebSocket connected; waiting for NAS samples");
                send_initial_heartbeat = true;
            } else if (queued.id == WEBSOCKET_EVENT_DISCONNECTED ||
                       queued.id == WEBSOCKET_EVENT_CLOSED) {
                ESP_LOGI(TAG, "WebSocket disconnected; reconnect scheduled");
                send_initial_heartbeat = false;
            } else if (queued.id == WEBSOCKET_EVENT_FINISH) {
                // A terminated task leaves a handle behind. Recreate it on the next pass.
                ESP_LOGW(TAG, "WebSocket task ended; restarting connection");
                drop();
                break;
            }
        }

        const uint32_t now_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        NasState current_state = nas_monitor_state_copy();
        if (current_state.connected && now_ms - last_sample_ms >= 5000 && current_state.valid) {
            current_state.valid = false;
            publish(current_state);
        }
        if (current_state.connected && now_ms - last_sample_ms >= 12000) {
            ESP_LOGW(TAG, "Timed out waiting for NAS samples; reconnecting");
            drop();
            current_state.connected = current_state.valid = false;
            publish(current_state);
        }
        if (client && esp_websocket_client_is_connected(client) &&
            (send_initial_heartbeat || now_ms - last_heartbeat_ms >= kHeartbeatIntervalMs)) {
            static constexpr char kHeartbeat[] = "{\"type\":\"heartbeat\"}";
            esp_websocket_client_send_text(client, kHeartbeat,
                                           sizeof(kHeartbeat) - 1,
                                           pdMS_TO_TICKS(1000));
            last_heartbeat_ms = now_ms;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(client ? kActivePollMs : kIdlePollMs));
    }
}
}  // namespace

esp_err_t nas_monitor_init(const Settings& initial) {
    mutex = xSemaphoreCreateMutex();
    if (!mutex) return ESP_ERR_NO_MEM;
    // Four 2 KiB messages must not consume the internal heap needed by SoftAP.
    // This queue is used by tasks, never by an ISR or while Flash cache is off.
    event_queue = xQueueCreateWithCaps(4, sizeof(NasEvent), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!event_queue) {
        vSemaphoreDelete(mutex);
        mutex = nullptr;
        return ESP_ERR_NO_MEM;
    }
    settings = initial;
    state.configured = configured(settings);
    if (xTaskCreateWithCaps(worker, "nas", 10240, nullptr, 4, &task_handle,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        vQueueDeleteWithCaps(event_queue);
        event_queue = nullptr;
        vSemaphoreDelete(mutex);
        mutex = nullptr;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void nas_monitor_set_settings(const Settings& value) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool changed = std::strcmp(settings.nas_url, value.nas_url) ||
        std::strcmp(settings.nas_username, value.nas_username) || std::strcmp(settings.nas_password, value.nas_password);
    settings = value;
    if (changed) ++settings_generation;
    xSemaphoreGive(mutex);
    if (changed && task_handle) xTaskNotifyGive(task_handle);
}

void nas_monitor_set_active(bool value) {
    if (active.exchange(value) != value && task_handle) xTaskNotifyGive(task_handle);
}

NasState nas_monitor_state_copy() {
    NasState copy;
    if (!mutex) return copy;
    xSemaphoreTake(mutex, portMAX_DELAY);
    copy = state;
    xSemaphoreGive(mutex);
    return copy;
}

bool nas_monitor_transport_idle() { return !transport_busy; }

uint32_t nas_monitor_state_revision() { return revision.load(); }
