#include "bms_ble.h"

#include <algorithm>
#include <atomic>
#include <cstring>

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
    uint16_t length;
    uint8_t bytes[kNotificationSize];
};

char target_prefix[32] = "JK_BMS";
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

bool uuid_matches_service(const ble_uuid_t* uuid) {
    return uuid->type == BLE_UUID_TYPE_16 && ble_uuid_u16(uuid) == 0xFFE0;
}

bool uuid_matches_characteristic(const ble_uuid_t* uuid) {
    return uuid->type == BLE_UUID_TYPE_16 && ble_uuid_u16(uuid) == 0xFFE1;
}

void start_scan() {
    if (!enabled || connected) return;
    ble_gap_disc_params parameters = {};
    parameters.passive = 0;
    parameters.filter_duplicates = 1;
    parameters.itvl = 0x60;
    parameters.window = 0x40;
    const int result = ble_gap_disc(own_address_type, BLE_HS_FOREVER, &parameters, gap_event, nullptr);
    if (result && result != BLE_HS_EALREADY) ESP_LOGE(TAG, "scan failed: %d", result);
    else if (!result) ESP_LOGI(TAG, "scanning for name containing '%s'", target_prefix);
}

int subscription_written(uint16_t, const ble_gatt_error* error, ble_gatt_attr*, void*) {
    if (error->status) {
        ESP_LOGE(TAG, "subscribe failed: %d", error->status);
        ble_gap_terminate(connection_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    connected = true;
    ESP_LOGI(TAG, "JK notifications enabled; write=0x%04x notify=0x%04x cccd=0x%04x",
             write_handle, notify_handle, cccd_handle);
    return 0;
}

void subscribe() {
    if (cccd_handle == kInvalidHandle) {
        ESP_LOGE(TAG, "CCCD not found");
        ble_gap_terminate(connection_handle, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    const uint8_t value[] = {1, 0};
    const int result = ble_gattc_write_flat(connection_handle, cccd_handle, value, sizeof(value),
                                            subscription_written, nullptr);
    if (result) ESP_LOGE(TAG, "subscribe failed: %d", result);
}

int descriptor_discovered(uint16_t, const ble_gatt_error* error, uint16_t,
                          const ble_gatt_dsc* descriptor, void*) {
    if (error->status == 0 && descriptor && descriptor->uuid.u.type == BLE_UUID_TYPE_16 &&
        ble_uuid_u16(&descriptor->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16 &&
        cccd_handle == kInvalidHandle) cccd_handle = descriptor->handle;
    if (error->status == BLE_HS_EDONE) subscribe();
    return 0;
}

int characteristic_discovered(uint16_t conn, const ble_gatt_error* error,
                              const ble_gatt_chr* characteristic, void*) {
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
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        } else {
            ble_gattc_disc_all_dscs(conn, notify_handle, service_end, descriptor_discovered, nullptr);
        }
    }
    return 0;
}

int service_discovered(uint16_t conn, const ble_gatt_error* error,
                       const ble_gatt_svc* service, void*) {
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
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        } else ble_gattc_disc_all_chrs(conn, service_start, service_end, characteristic_discovered, nullptr);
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
            std::memmove(receive_buffer, receive_buffer + 1, --receive_length);
            continue;
        }
        if (receive_buffer[4] == 0x03) {
            JkDeviceInfo info;
            if (jk_parse_device_info(receive_buffer, 300, info)) {
                frame_layout = info.layout;
                if (!device_info_received.exchange(true)) {
                    ESP_LOGI(TAG, "device model=%s hw=%s sw=%s layout=%s", info.model,
                             info.hardware, info.software,
                             info.layout == JkFrameLayout::NEW_32S ? "32S" : "24S");
                }
            }
        } else if (receive_buffer[4] == 0x02) {
            BmsData parsed;
            if (jk_parse_frame(receive_buffer, 300, parsed, frame_layout)) {
                xSemaphoreTake(data_mutex, portMAX_DELAY);
                latest_data = parsed;
                xSemaphoreGive(data_mutex);
                data_revision.fetch_add(1, std::memory_order_relaxed);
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
        if (chunk.length == 0) {
            reset_receive_state();
            continue;
        }
        consume_notification(chunk.bytes, chunk.length);
    }
}

void queue_parser_reset() {
    if (!notification_queue) return;
    const NotificationChunk reset = {};
    xQueueSend(notification_queue, &reset, 0);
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
    ESP_LOGI(TAG, "connected BMS address=%02x:%02x:%02x:%02x:%02x:%02x",
             address->val[5], address->val[4], address->val[3],
             address->val[2], address->val[1], address->val[0]);
}

int gap_event(ble_gap_event* event, void*) {
    switch (event->type) {
        case BLE_GAP_EVENT_DISC: {
            ble_hs_adv_fields fields = {};
            if (ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data)) return 0;
            const size_t prefix_length = std::strlen(target_prefix);
            if (!fields.name || fields.name_len < prefix_length ||
                std::search(fields.name, fields.name + fields.name_len,
                            reinterpret_cast<const uint8_t*>(target_prefix),
                            reinterpret_cast<const uint8_t*>(target_prefix) + prefix_length) ==
                    fields.name + fields.name_len) return 0;
            ble_gap_disc_cancel();
            ESP_LOGI(TAG, "target advertisement found: %.*s", fields.name_len, fields.name);
            const int result = ble_gap_connect(own_address_type, &event->disc.addr, 30000, nullptr, gap_event, nullptr);
            if (result) start_scan();
            return 0;
        }
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status) { start_scan(); return 0; }
            connection_handle = event->connect.conn_handle;
            cache_peer_address(connection_handle);
            device_info_received = false;
            service_start = service_end = 0;
            write_handle = notify_handle = cccd_handle = kInvalidHandle;
            write_without_response = false;
            queue_parser_reset();
            ble_gattc_disc_all_svcs(connection_handle, service_discovered, nullptr);
            return 0;
        case BLE_GAP_EVENT_DISCONNECT:
            connected = false;
            device_info_received = false;
            connection_handle = BLE_HS_CONN_HANDLE_NONE;
            peer_address = 0;
            queue_parser_reset();
            start_scan();
            return 0;
        case BLE_GAP_EVENT_NOTIFY_RX: {
            NotificationChunk chunk = {};
            chunk.length = std::min<size_t>(OS_MBUF_PKTLEN(event->notify_rx.om), sizeof(chunk.bytes));
            os_mbuf_copydata(event->notify_rx.om, 0, chunk.length, chunk.bytes);
            if (xQueueSend(notification_queue, &chunk, 0) != pdTRUE)
                ESP_LOGW(TAG, "notification queue full; dropping %u bytes", chunk.length);
            return 0;
        }
        default: return 0;
    }
}

void on_reset(int reason) { ESP_LOGW(TAG, "host reset: %d", reason); }

void on_sync() {
    ble_hs_id_infer_auto(0, &own_address_type);
    start_scan();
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
        vQueueDelete(notification_queue);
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
    if (prefix && *prefix) strlcpy(target_prefix, prefix, sizeof(target_prefix));
    data_mutex = xSemaphoreCreateMutex();
    if (!data_mutex) return ESP_ERR_NO_MEM;
    notification_queue = xQueueCreate(kNotificationQueueDepth, sizeof(NotificationChunk));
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
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void bms_ble_start() { enabled = true; start_scan(); }

void bms_ble_stop() {
    enabled = false;
    if (connection_handle != BLE_HS_CONN_HANDLE_NONE)
        ble_gap_terminate(connection_handle, BLE_ERR_REM_USER_CONN_TERM);
    else ble_gap_disc_cancel();
    connected = false;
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

bool bms_ble_data_copy(BmsData& output) {
    if (!data_mutex) return false;
    xSemaphoreTake(data_mutex, portMAX_DELAY);
    output = latest_data;
    xSemaphoreGive(data_mutex);
    return output.valid;
}

uint32_t bms_ble_data_revision() {
    return data_revision.load(std::memory_order_relaxed);
}

esp_err_t bms_ble_request(uint8_t command) {
    if (!connected || write_handle == kInvalidHandle) return ESP_ERR_INVALID_STATE;
    uint8_t request[20];
    const size_t length = jk_build_request(request, sizeof(request), command);
    const int result = write_without_response
        ? ble_gattc_write_no_rsp_flat(connection_handle, write_handle, request, length)
        : ble_gattc_write_flat(connection_handle, write_handle, request, length, nullptr, nullptr);
    return result ? ESP_FAIL : ESP_OK;
}
