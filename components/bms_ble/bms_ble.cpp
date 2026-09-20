#include "bms_ble.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <sys/time.h>
#include "esp_timer.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "jk_protocol.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"

namespace {
constexpr const char* TAG = "bms_ble";
constexpr uint16_t kInvalidHandle = 0xffff;
constexpr size_t kNotificationSize = 512;
constexpr size_t kNotificationQueueDepth = 8;

struct NotificationChunk {
    uint32_t generation;
    uint64_t timestamp_us;
    uint64_t monotonic_us;
    uint8_t address[6];
    uint16_t length;
    uint8_t bytes[kNotificationSize];
};

char target_prefix[32] = "JK_BMS";
char requested_prefix[32] = "JK_BMS";
char requested_mac[18] = {};
char requested_excluded_mac[18] = {};
uint8_t target_address[6] = {};
uint8_t excluded_address[6] = {};
bool target_has_address;
bool target_has_exclusion;
bool host_synced;
std::atomic_uint32_t generation{1};
uint32_t host_generation;
uint32_t connection_generation;
uint32_t last_cleanup_attempt_ms;
bool cleanup_attempted;
uint32_t parser_generation;
uint32_t phase_started_ms;
uint32_t last_request_ms;
uint8_t info_attempts;
bool status_request_sent;
std::atomic_uint32_t last_status_ms;
std::atomic_uint32_t last_control_ms;
std::atomic_uint32_t last_notification_ms;
std::atomic_uint32_t notification_count;
std::atomic_uint32_t status_frame_count;
std::atomic_uint32_t checksum_error_count;
std::atomic_uint32_t recovery_count;
ble_npl_callout watchdog;
ble_npl_event control_event;
BmsSampleSink sample_sink;
NotificationChunk sample_context;
uint8_t own_address_type;
uint16_t connection_handle = BLE_HS_CONN_HANDLE_NONE;
uint16_t service_start;
uint16_t service_end;
uint16_t write_handle = kInvalidHandle;
uint16_t notify_handle = kInvalidHandle;
uint16_t cccd_handle = kInvalidHandle;
bool write_without_response;
std::atomic_bool initialized;
std::atomic_bool connected;
std::atomic_bool enabled;
std::atomic_bool device_info_received;
std::atomic_uint32_t data_revision;
std::atomic_uint64_t peer_address;
SemaphoreHandle_t data_mutex;
QueueHandle_t notification_queue;
TaskHandle_t parser_task_handle;
BmsData latest_data;
JkFrameLayout frame_layout = JkFrameLayout::NEW_32S;
uint8_t receive_buffer[700];
size_t receive_length;
bool status_logged;

int gap_event(ble_gap_event* event, void* context);
esp_err_t send_request(uint8_t command);
uint32_t now_ms() { return esp_timer_get_time() / 1000ULL; }
void* session_context() { return reinterpret_cast<void*>(static_cast<uintptr_t>(host_generation)); }
bool live_session(uint16_t conn, void* context) {
    return enabled && conn == connection_handle &&
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context)) == generation.load();
}
void invalidate_data() {
    xSemaphoreTake(data_mutex, portMAX_DELAY);
    connected = false;
    device_info_received = false;
    last_status_ms = 0;
    latest_data = {};
    ++data_revision;
    xSemaphoreGive(data_mutex);
}
void recover_connection(const char* reason) {
    ++recovery_count;
    ESP_LOGW(TAG, "recover BLE: %s", reason);
    ++generation;
    invalidate_data();
}

// HCI disconnect/cancel submission is asynchronous and can fail. Keep owning
// the old link until GAP confirms its removal; never scan over a lost handle.
bool retire_connection(uint32_t now) {
    if (cleanup_attempted && now - last_cleanup_attempt_ms < 1000) return false;
    cleanup_attempted = true;
    last_cleanup_attempt_ms = now;
    ble_gap_disc_cancel();
    if (ble_gap_conn_active()) {
        const int result = ble_gap_conn_cancel();
        if (result && result != BLE_HS_EALREADY) {
            ESP_LOGW(TAG, "cancel connection failed: %d; will retry", result);
            return false;
        }
        if (ble_gap_conn_active()) return false;
    }
    if (connection_handle != BLE_HS_CONN_HANDLE_NONE) {
        const int result = ble_gap_terminate(connection_handle, BLE_ERR_REM_USER_CONN_TERM);
        if (result != BLE_HS_ENOTCONN) {
            if (result && result != BLE_HS_EALREADY)
                ESP_LOGW(TAG, "disconnect submission failed: %d; will retry", result);
            return false;
        }
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
    }
    cleanup_attempted = false;
    return true;
}

bool uuid_matches_service(const ble_uuid_t* uuid) {
    return uuid->type == BLE_UUID_TYPE_16 && ble_uuid_u16(uuid) == 0xFFE0;
}

bool uuid_matches_characteristic(const ble_uuid_t* uuid) {
    return uuid->type == BLE_UUID_TYPE_16 && ble_uuid_u16(uuid) == 0xFFE1;
}

void start_scan() {
    if (!enabled || connected || !host_synced || host_generation != generation ||
        connection_handle != BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_active()) return;
    ble_gap_disc_params parameters = {};
    parameters.passive = 0;
    parameters.filter_duplicates = 0;
    parameters.itvl = 0x60;
    parameters.window = 0x40;
    const int result = ble_gap_disc(own_address_type, BLE_HS_FOREVER, &parameters, gap_event, session_context());
    if (result && result != BLE_HS_EALREADY) ESP_LOGE(TAG, "scan failed: %d", result);
    else if (!result) ESP_LOGI(TAG, "scanning for name containing '%s'", target_prefix);
}

int subscription_written(uint16_t conn, const ble_gatt_error* error, ble_gatt_attr*, void* context) {
    if (!live_session(conn, context)) return 0;
    if (error->status) {
        ESP_LOGE(TAG, "subscribe failed: %d", error->status);
        recover_connection("subscribe failed");
        return 0;
    }
    connected = true;
    phase_started_ms = now_ms();
    last_request_ms = phase_started_ms - 3000;
    info_attempts = 0;
    status_request_sent = false;
    ESP_LOGI(TAG, "JK notifications enabled; write=0x%04x notify=0x%04x cccd=0x%04x",
             write_handle, notify_handle, cccd_handle);
    return 0;
}

void subscribe() {
    if (cccd_handle == kInvalidHandle) {
        ESP_LOGE(TAG, "CCCD not found");
        recover_connection("CCCD missing");
        return;
    }
    const uint8_t value[] = {1, 0};
    const int result = ble_gattc_write_flat(connection_handle, cccd_handle, value, sizeof(value),
                                            subscription_written, session_context());
    if (result) recover_connection("subscribe could not start");
}

int descriptor_discovered(uint16_t conn, const ble_gatt_error* error, uint16_t,
                          const ble_gatt_dsc* descriptor, void* context) {
    if (!live_session(conn, context)) return 0;
    if (error->status && error->status != BLE_HS_EDONE) { recover_connection("descriptor discovery"); return 0; }
    if (error->status == 0 && descriptor && descriptor->uuid.u.type == BLE_UUID_TYPE_16 &&
        ble_uuid_u16(&descriptor->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16 &&
        cccd_handle == kInvalidHandle) cccd_handle = descriptor->handle;
    if (error->status == BLE_HS_EDONE) subscribe();
    return 0;
}

int characteristic_discovered(uint16_t conn, const ble_gatt_error* error,
                              const ble_gatt_chr* characteristic, void* context) {
    if (!live_session(conn, context)) return 0;
    if (error->status && error->status != BLE_HS_EDONE) { recover_connection("characteristic discovery"); return 0; }
    if (error->status == 0 && characteristic && uuid_matches_characteristic(&characteristic->uuid.u)) {
        if ((characteristic->properties & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP)) &&
            write_handle == kInvalidHandle) {
            write_handle = characteristic->val_handle;
            write_without_response = characteristic->properties & BLE_GATT_CHR_PROP_WRITE_NO_RSP;
        }
        if ((characteristic->properties & BLE_GATT_CHR_PROP_NOTIFY) && notify_handle == kInvalidHandle)
            notify_handle = characteristic->val_handle;
    } else if (error->status == BLE_HS_EDONE) {
        if (write_handle == kInvalidHandle || notify_handle == kInvalidHandle) {
            ESP_LOGE(TAG, "JK write/notify characteristic missing");
            recover_connection("write/notify characteristic missing");
        } else {
            if (ble_gattc_disc_all_dscs(conn, notify_handle, service_end, descriptor_discovered, session_context()))
                recover_connection("descriptor discovery could not start");
        }
    }
    return 0;
}

int service_discovered(uint16_t conn, const ble_gatt_error* error,
                       const ble_gatt_svc* service, void* context) {
    if (!live_session(conn, context)) return 0;
    if (error->status && error->status != BLE_HS_EDONE) { recover_connection("service discovery"); return 0; }
    if (error->status == 0 && service && uuid_matches_service(&service->uuid.u)) {
        char uuid[BLE_UUID_STR_LEN];
        ESP_LOGI(TAG, "JK service %s handles=0x%04x-0x%04x",
                 ble_uuid_to_str(&service->uuid.u, uuid), service->start_handle,
                 service->end_handle);
        service_start = service->start_handle;
        service_end = service->end_handle;
    } else if (error->status == BLE_HS_EDONE) {
        if (!service_start) {
            ESP_LOGE(TAG, "JK service FFE0 missing");
            recover_connection("service FFE0 missing");
        } else if (ble_gattc_disc_all_chrs(conn, service_start, service_end, characteristic_discovered, session_context()))
            recover_connection("characteristic discovery could not start");
    }
    return 0;
}

void reset_receive_state() {
    receive_length = 0;
    status_logged = false;
}

void consume_notification(const uint8_t* bytes, size_t length) {
    if (length == 4 && std::memcmp(bytes, "AT\r\n", 4) == 0) return;
    if (length >= sizeof(receive_buffer)) {
        bytes += length - sizeof(receive_buffer);
        length = sizeof(receive_buffer);
        receive_length = 0;
    }
    if (receive_length + length > sizeof(receive_buffer)) receive_length = 0;
    std::memcpy(receive_buffer + receive_length, bytes, length);
    receive_length += length;

    while (receive_length >= 4) {
        size_t start = 0;
        while (start + 3 < receive_length && !(receive_buffer[start] == 0x55 &&
               receive_buffer[start + 1] == 0xAA && receive_buffer[start + 2] == 0xEB &&
               receive_buffer[start + 3] == 0x90)) ++start;
        if (start) {
            std::memmove(receive_buffer, receive_buffer + start, receive_length - start);
            receive_length -= start;
        }
        if (receive_length < 300) return;
        uint8_t sum = 0;
        for (size_t index = 0; index < 299; ++index) sum += receive_buffer[index];
        if (sum != receive_buffer[299]) {
            ++checksum_error_count;
            std::memmove(receive_buffer, receive_buffer + 1, --receive_length);
            continue;
        }
        if (receive_buffer[4] == 0x03) {
            JkDeviceInfo info;
            if (jk_parse_device_info(receive_buffer, 300, info)) {
                xSemaphoreTake(data_mutex, portMAX_DELAY);
                if (!enabled || parser_generation != generation) {
                    xSemaphoreGive(data_mutex);
                    return;
                }
                frame_layout = info.layout;
                const bool first_info = !device_info_received.exchange(true);
                xSemaphoreGive(data_mutex);
                if (first_info) {
                    ESP_LOGI(TAG, "device model=%s hw=%s sw=%s layout=%s", info.model,
                             info.hardware, info.software,
                             info.layout == JkFrameLayout::NEW_32S ? "32S" : "24S");
                }
            }
        } else if (receive_buffer[4] == 0x02) {
            BmsData parsed;
            if (device_info_received && jk_parse_frame(receive_buffer, 300, parsed, frame_layout)) {
                xSemaphoreTake(data_mutex, portMAX_DELAY);
                if (enabled && parser_generation == generation) {
                    latest_data = parsed;
                    last_status_ms = now_ms();
                    ++status_frame_count;
                    ++data_revision;
                    if (sample_sink) sample_sink(parsed, sample_context.address,
                                                 sample_context.timestamp_us, sample_context.monotonic_us);
                }
                xSemaphoreGive(data_mutex);
                if (!status_logged) {
                    status_logged = true;
                    ESP_LOGI(TAG, "status: %.2f V %.2f A SOC=%u%% cells=%u",
                             parsed.total_voltage, parsed.current, parsed.soc,
                             parsed.cell_count);
                }
            }
        }
        receive_length -= 300;
        if (receive_length) std::memmove(receive_buffer, receive_buffer + 300, receive_length);
    }
}

void notification_parser_task(void*) {
    NotificationChunk chunk = {};
    for (;;) {
        if (xQueueReceive(notification_queue, &chunk, portMAX_DELAY) != pdTRUE) continue;
        if (chunk.length == 0 || chunk.generation != parser_generation) {
            reset_receive_state();
            frame_layout = JkFrameLayout::NEW_32S;
            parser_generation = chunk.generation;
        }
        if (!chunk.length || !enabled || chunk.generation != generation) continue;
        sample_context = chunk;
        consume_notification(chunk.bytes, chunk.length);
    }
}


uint64_t pack_address(const uint8_t address[6]) {
    uint64_t packed = 0;
    for (uint8_t index = 0; index < 6; ++index)
        packed |= static_cast<uint64_t>(address[index]) << (index * 8);
    return packed;
}

void cache_peer_address(uint16_t handle) {
    ble_gap_conn_desc description = {};
    if (ble_gap_conn_find(handle, &description) != 0) {
        peer_address = 0;
        return;
    }
    // Prefer the identity address after privacy resolution, but retain the OTA
    // address for common JK BMS devices that use a static Bluetooth address.
    const ble_addr_t* address = &description.peer_id_addr;
    bool empty = true;
    for (uint8_t byte : address->val) empty = empty && byte == 0;
    if (empty) address = &description.peer_ota_addr;
    peer_address.store(pack_address(address->val), std::memory_order_release);
    ESP_LOGI(TAG, "connected BMS identity cached");
}

int gap_event(ble_gap_event* event, void* context) {
    switch (event->type) {
        case BLE_GAP_EVENT_DISC: {
            if (!enabled || static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context)) != generation) return 0;
            if (!target_has_address && target_has_exclusion &&
                !std::memcmp(excluded_address, event->disc.addr.val, 6)) return 0;
            ble_hs_adv_fields fields = {};
            if (ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data)) return 0;
            const size_t prefix_length = std::strlen(target_prefix);
            if (target_has_address ? std::memcmp(target_address, event->disc.addr.val, 6) != 0 :
                (!fields.name || !prefix_length || fields.name_len < prefix_length ||
                std::search(fields.name, fields.name + fields.name_len,
                            reinterpret_cast<const uint8_t*>(target_prefix),
                            reinterpret_cast<const uint8_t*>(target_prefix) + prefix_length) ==
                    fields.name + fields.name_len)) return 0;
            ble_gap_disc_cancel();
            ESP_LOGI(TAG, "target advertisement found");
            phase_started_ms = now_ms();
            const int result = ble_gap_connect(own_address_type, &event->disc.addr, 10000, nullptr, gap_event, session_context());
            if (result) start_scan();
            return 0;
        }
        case BLE_GAP_EVENT_CONNECT:
            if (!enabled || static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context)) != generation) {
                if (!event->connect.status) {
                    connection_handle = event->connect.conn_handle;
                    connection_generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
                    cleanup_attempted = false;
                    recover_connection("late connection");
                }
                return 0;
            }
            if (event->connect.status) { start_scan(); return 0; }
            connection_handle = event->connect.conn_handle;
            connection_generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
            cleanup_attempted = false;
            cache_peer_address(connection_handle);
            device_info_received = false;
            service_start = service_end = 0;
            write_handle = notify_handle = cccd_handle = kInvalidHandle;
            write_without_response = false;
            phase_started_ms = now_ms();
            if (ble_gattc_disc_all_svcs(connection_handle, service_discovered, session_context()))
                recover_connection("service discovery could not start");
            return 0;
        case BLE_GAP_EVENT_DISCONNECT:
            if (event->disconnect.conn.conn_handle != connection_handle ||
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context)) != connection_generation) return 0;
            ESP_LOGW(TAG, "BLE disconnected reason=%d", event->disconnect.reason);
            connection_handle = BLE_HS_CONN_HANDLE_NONE;
            peer_address = 0;
            cleanup_attempted = false;
            if (host_generation == generation) recover_connection("link disconnected");
            return 0;
        case BLE_GAP_EVENT_NOTIFY_RX: {
            if (!live_session(event->notify_rx.conn_handle, context)) return 0;
            ++notification_count;
            last_notification_ms = now_ms();
            NotificationChunk chunk = {};
            chunk.generation = host_generation;
            timeval tv = {};
            gettimeofday(&tv, nullptr);
            chunk.timestamp_us = static_cast<uint64_t>(tv.tv_sec) * 1000000ULL + tv.tv_usec;
            chunk.monotonic_us = esp_timer_get_time();
            bms_ble_peer_address_copy(chunk.address);
            chunk.length = std::min<size_t>(OS_MBUF_PKTLEN(event->notify_rx.om), sizeof(chunk.bytes));
            os_mbuf_copydata(event->notify_rx.om, 0, chunk.length, chunk.bytes);
            if (xQueueSend(notification_queue, &chunk, 0) != pdTRUE) {
                ESP_LOGW(TAG, "notification queue full; dropping %u bytes", chunk.length);
                recover_connection("notification overflow");
            }
            return 0;
        }
        default: return 0;
    }
}

void on_reset(int reason) {
    ESP_LOGW(TAG, "host reset: %d", reason);
    host_synced = false;
    connection_handle = BLE_HS_CONN_HANDLE_NONE;
    cleanup_attempted = false;
    recover_connection("host reset");
}

void control(ble_npl_event*) {
    const uint32_t now = now_ms();
    last_control_ms = now;
    if (!host_synced) return;
    if (host_generation != generation) {
        if (!retire_connection(now)) return;
        peer_address = 0;
        host_generation = generation.load();
        xSemaphoreTake(data_mutex, portMAX_DELAY);
        strlcpy(target_prefix, requested_prefix, sizeof(target_prefix));
        unsigned address[6];
        target_has_address = std::sscanf(requested_mac, "%2x:%2x:%2x:%2x:%2x:%2x",
            &address[5], &address[4], &address[3], &address[2], &address[1], &address[0]) == 6;
        if (target_has_address) for (size_t i = 0; i < 6; ++i) target_address[i] = address[i];
        target_has_exclusion = std::sscanf(requested_excluded_mac, "%2x:%2x:%2x:%2x:%2x:%2x",
            &address[5], &address[4], &address[3], &address[2], &address[1], &address[0]) == 6;
        if (target_has_exclusion) for (size_t i = 0; i < 6; ++i) excluded_address[i] = address[i];
        xSemaphoreGive(data_mutex);
        phase_started_ms = now_ms();
        info_attempts = 0;
        invalidate_data();
    }
    if (!enabled) return;
    if (!connected) {
        if ((connection_handle != BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_active()) &&
            now - phase_started_ms >= 12000) recover_connection("discovery timeout");
        else start_scan();
        return;
    }
    if (!device_info_received) {
        if (now - last_request_ms < 3000) return;
        if (info_attempts >= 3) { recover_connection("device information timeout"); return; }
        ++info_attempts;
        last_request_ms = now;
        send_request(0x97);
        return;
    }
    // 0x96 starts the continuous notification stream. Repeating it can make
    // the BMS beep even while the BLE link and incoming data remain healthy.
    if (!status_request_sent) {
        if (send_request(0x96) != ESP_OK) {
            recover_connection("status request failed");
            return;
        }
        status_request_sent = true;
        phase_started_ms = now; // Give the first status its own timeout window.
        ESP_LOGI(TAG, "JK status stream requested once for this connection");
    }
    const uint32_t last = last_status_ms.load();
    // The parser runs concurrently. Read the clock AFTER its timestamp so a
    // just-published frame cannot underflow unsigned age and trigger recovery.
    if (now_ms() - (last ? last : phase_started_ms) >= 12000) {
        const auto diagnostic = bms_ble_diagnostics();
        ESP_LOGW(TAG, "status stalled: rx=%lu frames=%lu bad_crc=%lu rx_age=%ld ms status_age=%ld ms",
                 static_cast<unsigned long>(diagnostic.notifications),
                 static_cast<unsigned long>(diagnostic.status_frames),
                 static_cast<unsigned long>(diagnostic.checksum_errors),
                 static_cast<long>(diagnostic.notification_age_ms),
                 static_cast<long>(diagnostic.status_age_ms));
        recover_connection("status stream timeout");
        return;
    }
}

void watchdog_tick(ble_npl_event* event) {
    control(event);
    ble_npl_callout_reset(&watchdog, ble_npl_time_ms_to_ticks32(250));
}

void on_sync() {
    ble_hs_id_infer_auto(0, &own_address_type);
    host_synced = true;
    control(nullptr);
}

void host_task(void*) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void cleanup_init_resources() {
    if (parser_task_handle) {
        vTaskDeleteWithCaps(parser_task_handle);
        parser_task_handle = nullptr;
    }
    if (notification_queue) {
        vQueueDeleteWithCaps(notification_queue);
        notification_queue = nullptr;
    }
    if (data_mutex) {
        vSemaphoreDelete(data_mutex);
        data_mutex = nullptr;
    }
}
}

esp_err_t bms_ble_init(const char* prefix) {
    if (initialized) return ESP_OK;
    if (prefix && *prefix) strlcpy(requested_prefix, prefix, sizeof(requested_prefix));
    data_mutex = xSemaphoreCreateMutex();
    if (!data_mutex) return ESP_ERR_NO_MEM;
    // Task-to-task payload queue; preserve internal RAM for Wi-Fi and httpd.
    notification_queue = xQueueCreateWithCaps(kNotificationQueueDepth, sizeof(NotificationChunk),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!notification_queue) {
        cleanup_init_resources();
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreateWithCaps(notification_parser_task, "jk_parser", 4096,
                            nullptr, 7, &parser_task_handle,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        cleanup_init_resources();
        return ESP_ERR_NO_MEM;
    }
    const int result = nimble_port_init();
    if (result) {
        cleanup_init_resources();
        return ESP_FAIL;
    }
    esp_log_level_set("NimBLE", ESP_LOG_WARN);
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    enabled = false;
    initialized = true;
    ble_npl_event_init(&control_event, control, nullptr);
    ble_npl_callout_init(&watchdog, nimble_port_get_dflt_eventq(), watchdog_tick, nullptr);
    ble_npl_callout_reset(&watchdog, ble_npl_time_ms_to_ticks32(250));
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void bms_ble_set_sample_sink(BmsSampleSink sink) { sample_sink = sink; }

void bms_ble_set_target(const char* name, const char* mac, const char* excluded_mac) {
    if (!data_mutex) return;
    xSemaphoreTake(data_mutex, portMAX_DELAY);
    const bool changed = std::strcmp(requested_prefix, name ? name : "") ||
                         std::strcmp(requested_mac, mac ? mac : "") ||
                         std::strcmp(requested_excluded_mac, excluded_mac ? excluded_mac : "");
    strlcpy(requested_prefix, name ? name : "", sizeof(requested_prefix));
    strlcpy(requested_mac, mac ? mac : "", sizeof(requested_mac));
    strlcpy(requested_excluded_mac, excluded_mac ? excluded_mac : "", sizeof(requested_excluded_mac));
    if (changed) { ++generation; latest_data = {}; ++data_revision; connected = false; device_info_received = false; }
    xSemaphoreGive(data_mutex);
    if (initialized) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &control_event);
}

void bms_ble_start() {
    if (!enabled.exchange(true)) ++generation;
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &control_event);
}

void bms_ble_stop() {
    enabled = false;
    ++generation;
    invalidate_data();
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &control_event);
}

bool bms_ble_connected() { return connected; }

bool bms_ble_has_device_info() { return device_info_received; }

bool bms_ble_peer_address_copy(uint8_t output[6]) {
    if (!output) return false;
    const uint64_t packed = peer_address.load(std::memory_order_acquire);
    if (!packed) return false;
    for (uint8_t index = 0; index < 6; ++index)
        output[index] = static_cast<uint8_t>(packed >> (index * 8));
    return true;
}

bool bms_ble_data_copy(BmsData& output, uint32_t* revision) {
    if (!data_mutex) return false;
    xSemaphoreTake(data_mutex, portMAX_DELAY);
    output = latest_data;
    if (revision) *revision = data_revision.load();
    xSemaphoreGive(data_mutex);
    return output.valid;
}

uint32_t bms_ble_data_revision() {
    return data_revision.load(std::memory_order_relaxed);
}

namespace {
esp_err_t send_request(uint8_t command) {
    if (!connected || write_handle == kInvalidHandle) return ESP_ERR_INVALID_STATE;
    uint8_t request[20];
    const size_t length = jk_build_request(request, sizeof(request), command);
    const int result = write_without_response
        ? ble_gattc_write_no_rsp_flat(connection_handle, write_handle, request, length)
        : ble_gattc_write_flat(connection_handle, write_handle, request, length, nullptr, nullptr);
    return result ? ESP_FAIL : ESP_OK;
}
}

BmsBleDiagnostics bms_ble_diagnostics() {
    // Snapshot timestamps before the clock, just like the stream watchdog.
    const uint32_t control = last_control_ms.load();
    const uint32_t notification = last_notification_ms.load();
    const uint32_t status = last_status_ms.load();
    const uint32_t now = now_ms();
    const auto age = [now](uint32_t timestamp) -> int32_t {
        return timestamp ? static_cast<int32_t>(std::min<uint32_t>(now - timestamp, INT32_MAX)) : -1;
    };
    return {notification_count.load(), status_frame_count.load(), checksum_error_count.load(),
            recovery_count.load(), age(control), age(notification), age(status)};
}
