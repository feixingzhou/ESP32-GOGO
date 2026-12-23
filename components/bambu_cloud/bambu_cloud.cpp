#include "bambu_cloud.h"
#include "bambu_thumbnail.h"

#include "sdkconfig.h"
#ifndef CONFIG_BOARD_MODEL
#define CONFIG_BOARD_MODEL "ESP32-GOGO"
#endif
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "network.h"
#include "nvs.h"

namespace {
constexpr const char* TAG = "bambu_cloud";
// Cloud API and MQTT protocol adapted from BambuHelper. See LICENSE.BambuHelper.
constexpr size_t kReportLimit = 40 * 1024;
constexpr int kPreviewTimeoutMs = 10000;
constexpr size_t kHttpLimit = 24 * 1024;
constexpr size_t kThumbnailPngLimit = 256 * 1024;
constexpr size_t kThumbnailPixels = BAMBU_THUMBNAIL_SIZE * BAMBU_THUMBNAIL_SIZE;
constexpr uint32_t kSnapshotInterval = 30000;
constexpr uint32_t kStaleAfter = 90000;

struct Account {
    char token[BAMBU_TOKEN_MAX] = {};
    char username[64] = {};
    BambuDevice device{};
    uint8_t version = 1;
    bool china = true;
};
struct Job {
    char value[BAMBU_TOKEN_MAX];
    BambuAction action;
    bool china;
};
struct Payload { size_t size; char* bytes; };
struct HttpBody {
    char* bytes;
    size_t limit;
    size_t used = 0;
    bool overflow = false;
};
struct ThumbnailRequest {
    char task[sizeof(BambuState::cloud_task)]{};
    int plate = 0;
    uint32_t started_ms = 0;
    uint8_t attempts = 0;
};
enum class ThumbnailResult : uint8_t { PENDING, READY, MEMORY, TASK_REQUEST, MISSING_URL,
                                      SOURCE, DOWNLOAD, FORMAT };

SemaphoreHandle_t mutex;
QueueHandle_t jobs;
QueueHandle_t reports;
TaskHandle_t worker;
std::atomic_bool active, refresh, mqtt_connected, mqtt_subscribed, mqtt_denied;
std::atomic_int subscription_id{-1};
std::atomic_bool mqtt_transport_busy;
std::atomic_uint32_t revision;
std::atomic_bool packet_lost;
BambuState state;
BambuPortalState portal;
Account* account;
esp_mqtt_client_handle_t mqtt;
char report_topic[64], request_topic[64], client_id[40];
char pending_account[128];
bool pending_china = true;
uint32_t code_requested_ms;
bool code_requested;
Payload assembling{};
size_t assembled;
uint32_t last_packet_ms, last_snapshot_ms, last_start_ms, sequence;
bool config_changed;
ThumbnailRequest thumbnail_request;
uint16_t* thumbnail_pixels;
uint32_t thumbnail_generation;
std::atomic<ThumbnailResult> thumbnail_result{ThumbnailResult::PENDING};

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
void wake() { if (worker) xTaskNotifyGive(worker); }
const cJSON* field(const cJSON* root, const char* key) {
    return cJSON_GetObjectItemCaseSensitive(root, key);
}
const char* string_field(const cJSON* root, const char* key) {
    const char* value = cJSON_GetStringValue(field(root, key));
    return value ? value : "";
}

const char* mainland_mobile(const char* account) {
    if (std::strncmp(account, "+86", 3) == 0) account += 3;
    if (std::strlen(account) != 11 || account[0] != '1' ||
        account[1] < '3' || account[1] > '9' ||
        std::strspn(account, "0123456789") != 11) return nullptr;
    return account;
}

bool valid_email(const char* account, size_t length) {
    const char* at = std::strchr(account, '@');
    return length >= 3 && length < sizeof(pending_account) && at && at != account &&
           at[1] && !std::strchr(at + 1, '@') && !std::strpbrk(account, " \t\r\n");
}

bool ascii_id(const char* text, size_t capacity) {
    size_t len = 0;
    for (; *text && len < capacity; ++len, ++text) {
        const char c = *text;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return len > 0 && len < capacity;
}

template <size_t N>
void copy_display_text(char (&out)[N], const char* text) {
    strlcpy(out, text, N);
    // Do not end a clipped printer or job name partway through a UTF-8 character.
    if (std::strlen(text) < N) return;
    size_t end = N - 1;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    out[end] = 0;
}

bool valid_token(const char* value) {
    const size_t len = std::strlen(value);
    if (len < 16 || len >= BAMBU_TOKEN_MAX) return false;
    for (const auto* c = reinterpret_cast<const unsigned char*>(value); *c; ++c)
        if (*c <= 32 || *c >= 127) return false;
    return true;
}

esp_err_t persist(const Account& next) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open("bambucloud", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, "account", &next, sizeof(next));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) {
        *account = next;
        config_changed = true;
    }
    return result;
}

void load_account() {
    nvs_handle_t handle;
    if (nvs_open("bambucloud", NVS_READONLY, &handle) != ESP_OK) return;
    size_t size = sizeof(*account);
    const auto result = nvs_get_blob(handle, "account", account, &size);
    nvs_close(handle);
    if (result != ESP_OK || size != sizeof(*account) || account->version != 1 ||
        !std::memchr(account->token, 0, sizeof(account->token)) ||
        !std::memchr(account->username, 0, sizeof(account->username)) ||
        !std::memchr(account->device.serial, 0, sizeof(account->device.serial)) ||
        !std::memchr(account->device.name, 0, sizeof(account->device.name)) ||
        !std::memchr(account->device.model, 0, sizeof(account->device.model))) *account = {};
}

const char* connection_log_name(BambuConnection connection) {
    switch (connection) {
        case BambuConnection::UNCONFIGURED: return "printer not configured";
        case BambuConnection::WIFI: return "waiting for network";
        case BambuConnection::CONNECTING: return "connecting to cloud MQTT";
        case BambuConnection::WAITING: return "waiting for printer report";
        case BambuConnection::LIVE: return "receiving printer reports";
        case BambuConnection::OFFLINE: return "printer reports timed out";
        case BambuConnection::AUTH_ERROR: return "cloud MQTT authentication rejected";
    }
    return "unknown";
}

void set_connection(BambuConnection connection) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool changed = state.connection != connection;
    if (changed) {
        state.connection = connection;
        revision.fetch_add(1);
    }
    xSemaphoreGive(mutex);
    if (changed && active)
        ESP_LOGI(TAG, "%s", connection_log_name(connection));
}

esp_err_t http_event(esp_http_client_event_t* event) {
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) return ESP_OK;
    auto& body = *static_cast<HttpBody*>(event->user_data);
    const size_t count = static_cast<size_t>(event->data_len);
    if (count > body.limit - body.used) {
        body.overflow = true;
        return ESP_FAIL;
    }
    std::memcpy(body.bytes + body.used, event->data, count);
    body.used += count;
    body.bytes[body.used] = 0;
    return ESP_OK;
}

int https_request(const char* url, const cJSON* body, const char* token, const char* accept,
                  HttpBody& buffer, int timeout_ms) {
    esp_http_client_config_t config{};
    config.url = url;
    config.user_agent = CONFIG_BOARD_MODEL "/0.1.0";
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;
    config.method = body ? HTTP_METHOD_POST : HTTP_METHOD_GET;
    config.event_handler = http_event;
    config.user_data = &buffer;
    config.timeout_ms = timeout_ms;
    auto client = esp_http_client_init(&config);
    if (!client) return 0;
    esp_http_client_set_header(client, "Accept", accept);
    std::unique_ptr<char, decltype(&cJSON_free)> payload(
        body ? cJSON_PrintUnformatted(body) : nullptr, cJSON_free);
    if (payload) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, payload.get(), std::strlen(payload.get()));
    }
    if (token) {
        constexpr size_t bearer_size = 7 + BAMBU_TOKEN_MAX;
        std::unique_ptr<char, decltype(&heap_caps_free)> bearer(
            static_cast<char*>(heap_caps_malloc(bearer_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
            heap_caps_free);
        if (bearer) std::snprintf(bearer.get(), bearer_size, "Bearer %s", token);
        if (!bearer || esp_http_client_set_header(client, "Authorization", bearer.get()) != ESP_OK) {
            esp_http_client_cleanup(client);
            return 0;
        }
    }
    const esp_err_t result = (!body || payload) ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
    if (result != ESP_OK || buffer.overflow) {
        ESP_LOGW(TAG, "Cloud HTTP failed: %s, body limit exceeded=%d",
                 esp_err_to_name(result), buffer.overflow);
    }
    const int status = result == ESP_OK && !buffer.overflow ?
                       esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);
    return status;
}

Json cloud_request(bool china, bool site, const char* path, const cJSON* body,
                   const char* token, int& status, size_t limit = kHttpLimit,
                   int timeout_ms = 7000) {
    char url[152];
    std::snprintf(url, sizeof(url), "https://%s%s",
                  site ? (china ? "bambulab.cn" : "bambulab.com") :
                         (china ? "api.bambulab.cn" : "api.bambulab.com"), path);
    std::unique_ptr<char, decltype(&heap_caps_free)> response(
        static_cast<char*>(heap_caps_malloc(limit + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    status = 0;
    if (!response) return {nullptr, cJSON_Delete};
    HttpBody buffer{response.get(), limit};
    status = https_request(url, body, token, "application/json", buffer, timeout_ms);
    if (status != 200) return {nullptr, cJSON_Delete};
    return {cJSON_ParseWithLength(buffer.bytes, buffer.used), cJSON_Delete};
}

const char* http_error(int status) {
    if (status == 401) return "登录已失效，请重新登录";
    if (status == 403) return "云端拒绝请求，请核对登录区域";
    if (status == 429) return "请求过于频繁，请稍后重试";
    return "云端请求失败，请检查网络后重试";
}

const cJSON* data_object(const cJSON* root) {
    const auto* data = field(root, "data");
    return cJSON_IsObject(data) ? data : root;
}

const char* read_token(const cJSON* root) {
    for (const auto* object : {root, data_object(root)}) {
        for (const auto* key : {"accessToken", "token"}) {
            const char* value = string_field(object, key);
            if (valid_token(value)) return value;
        }
    }
    return nullptr;
}

bool cloud_username(const cJSON* response, char (&username)[64]) {
    const cJSON* profile = data_object(response);
    const char* id = string_field(profile, "uidStr");
    if (!*id) id = string_field(profile, "uid");
    char numeric[32] = {};
    const auto* number = field(profile, "uid");
    if (!*id && cJSON_IsNumber(number) && number->valuedouble > 0 &&
        number->valuedouble <= 9007199254740991.0) {
        std::snprintf(numeric, sizeof(numeric), "%.0f", number->valuedouble);
        id = numeric;
    }
    if (!ascii_id(id, sizeof(username) - 2)) return false;
    if (std::strncmp(id, "u_", 2) == 0) strlcpy(username, id, sizeof(username));
    else std::snprintf(username, sizeof(username), "u_%s", id);
    return true;
}

const char* fetch_devices(BambuPortalState& result) {
    if (!account->token[0]) return "请先登录拓竹账号";
    int status;
    const auto json = cloud_request(account->china, true, "/api/v1/iot-service/api/user/bind",
                                    nullptr, account->token, status);
    const auto* devices = field(data_object(json.get()), "devices");
    if (!cJSON_IsArray(devices)) return status == 200 ? "云端返回的打印机列表无法读取" : http_error(status);

    result.device_count = 0;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, devices) {
        const char* serial = string_field(item, "dev_id");
        if (!ascii_id(serial, sizeof(BambuDevice::serial))) continue;
        auto& device = result.devices[result.device_count++];
        strlcpy(device.serial, serial, sizeof(device.serial));
        copy_display_text(device.name, string_field(item, "name"));
        const char* model = string_field(item, "dev_product_name");
        copy_display_text(device.model, *model ? model : string_field(item, "dev_model_name"));
        device.online = cJSON_IsTrue(field(item, "online"));
        if (result.device_count == BAMBU_DEVICE_MAX) break;
    }
    if (result.device_count == 1 && !account->device.serial[0]) {
        const auto saved = account->device;
        account->device = result.devices[0];
        if (persist(*account) != ESP_OK) {
            account->device = saved;
            return "无法保存打印机，请重试";
        }
        return "已选中打印机";
    }
    return result.device_count ? "请选择要监控的打印机" : "账号下没有已绑定的打印机";
}

const char* activate_token(const char* token, bool china, BambuPortalState& result) {
    if (!token || !valid_token(token)) return "令牌无效或长度超出限制";
    int status;
    const auto profile = cloud_request(china, false, "/v1/user-service/my/profile",
                                       nullptr, token, status);
    auto next = std::unique_ptr<Account, decltype(&heap_caps_free)>(
        static_cast<Account*>(heap_caps_malloc(sizeof(Account), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    if (!next) return "内存不足，请重试";
    *next = {};
    if (!profile || !cloud_username(profile.get(), next->username))
        return status == 200 ? "无法读取云端账号编号" : http_error(status);
    next->china = china;
    strlcpy(next->token, token, sizeof(next->token));
    if (persist(*next) != ESP_OK) return "无法保存登录信息，请重试";
    result.device_count = 0;
    pending_account[0] = 0;
    return fetch_devices(result);
}

const char* run_job(const Job& job, BambuPortalState& result) {
    if (job.action == BambuAction::CLEAR) {
        static const Account empty{};
        if (persist(empty) != ESP_OK) return "无法清除登录信息";
        pending_account[0] = 0;
        result.device_count = 0;
        return "已退出登录";
    }
    if (job.action == BambuAction::SELECT) {
        for (int i = 0; i < result.device_count; ++i) {
            if (std::strcmp(result.devices[i].serial, job.value)) continue;
            const auto previous = account->device;
            account->device = result.devices[i];
            if (persist(*account) == ESP_OK) return "已保存打印机";
            account->device = previous;
            return "无法保存打印机，请重试";
        }
        return "请先加载云端打印机列表";
    }
    if (!network_sta_connected()) return "请在仪表打开打印机应用并连上路由器";
    if (!network_time_synchronized()) return "正在同步时间，请稍后重试";
    if (job.action == BambuAction::DEVICES) return fetch_devices(result);
    if (job.action == BambuAction::TOKEN) return activate_token(job.value, job.china, result);

    const Json body(cJSON_CreateObject(), cJSON_Delete);
    if (!body) return "内存不足，请重试";
    int status;
    if (job.action == BambuAction::SEND_CODE) {
        if (code_requested && now_ms() - code_requested_ms < 60000) return "请等待一分钟后再发送验证码";
        const bool sms = job.china && mainland_mobile(job.value);
        if (!cJSON_AddStringToObject(body.get(), sms ? "phone" : "email", job.value) ||
            !cJSON_AddStringToObject(body.get(), "type", "codeLogin")) return "内存不足，请重试";
        const char* path = sms ? "/v1/user-service/user/sendsmscode" :
                                 "/v1/user-service/user/sendemail/code";
        code_requested_ms = now_ms();
        code_requested = true;
        const auto response = cloud_request(job.china, false, path, body.get(), nullptr, status);
        if (sms && status == 400) return "短信发送失败，请核对拓竹账号的手机号";
        if (status != 200) return http_error(status);
        if (response && cJSON_IsFalse(field(response.get(), "success"))) return "云端未发送验证码";
        strlcpy(pending_account, job.value, sizeof(pending_account));
        pending_china = job.china;
        return sms ? "验证码已发送，请查看手机短信" : "验证码已发送，请查看邮箱";
    }

    if (!pending_account[0] || pending_china != job.china) return "请先发送当前区域的验证码";
    if (!cJSON_AddStringToObject(body.get(), "account", pending_account) ||
        !cJSON_AddStringToObject(body.get(), "code", job.value)) return "内存不足，请重试";
    const auto response = cloud_request(job.china, false, "/v1/user-service/user/login",
                                        body.get(), nullptr, status);
    if (status == 400 || status == 401) return "验证码错误或已过期";
    if (!response) return http_error(status);
    const char* token = read_token(response.get());
    if (!token) return "验证码未通过，或账号需要额外验证，可改用访问令牌";
    return activate_token(token, job.china, result);
}

void process_job(Job* job) {
    BambuPortalState result = bambu_cloud_portal();
    result.message = run_job(*job, result);
    result.china = pending_account[0] ? pending_china : account->china;
    result.awaiting_code = pending_account[0] != 0;
    result.sms_code = result.awaiting_code && pending_china && mainland_mobile(pending_account);
    result.signed_in = account->token[0] != 0;
    strlcpy(result.serial, account->device.serial, sizeof(result.serial));
    xSemaphoreTake(mutex, portMAX_DELAY);
    result.busy = false;
    portal = result;
    xSemaphoreGive(mutex);
    std::memset(job->value, 0, sizeof(job->value));
    heap_caps_free(job);
}

void clear_assembly() {
    heap_caps_free(assembling.bytes);
    assembling = {};
    assembled = 0;
}

void receive_report(esp_mqtt_event_handle_t event) {
    if (event->current_data_offset == 0) {
        clear_assembly();
        if (!event->topic || event->topic_len != std::strlen(report_topic) ||
            std::memcmp(event->topic, report_topic, event->topic_len) ||
            event->total_data_len <= 0) return;
        if (static_cast<size_t>(event->total_data_len) > kReportLimit) {
            ESP_LOGW(TAG, "Printer report exceeds limit: %d bytes", event->total_data_len);
            return;
        }
        assembling.size = event->total_data_len;
        assembling.bytes = static_cast<char*>(
            heap_caps_malloc(assembling.size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!assembling.bytes) {
            packet_lost = true;
            return;
        }
    }
    if (!assembling.bytes) return;
    if (event->current_data_offset != assembled || event->data_len < 0 ||
        static_cast<size_t>(event->data_len) > assembling.size - assembled) {
        clear_assembly();
        packet_lost = true;
        return;
    }
    std::memcpy(assembling.bytes + assembled, event->data, event->data_len);
    assembled += event->data_len;
    if (assembled != assembling.size) return;
    assembling.bytes[assembled] = 0;
    if (xQueueSend(reports, &assembling, 0) != pdTRUE) {
        clear_assembly();
        packet_lost = true;
    } else {
        assembling = {};
        assembled = 0;
    }
}

void mqtt_event(void*, esp_event_base_t, int32_t id, void* raw) {
    auto* event = static_cast<esp_mqtt_event_handle_t>(raw);
    switch (id) {
        case MQTT_EVENT_CONNECTED:
            mqtt_connected = true;
            mqtt_denied = false;
            break;
        case MQTT_EVENT_SUBSCRIBED:
            mqtt_subscribed = !event->data || event->data_len <= 0 ||
                              static_cast<uint8_t>(event->data[0]) != 0x80;
            if (!mqtt_subscribed) mqtt_denied = true;
            break;
        case MQTT_EVENT_DISCONNECTED:
            mqtt_connected = false;
            mqtt_subscribed = false;
            subscription_id = -1;
            clear_assembly();
            break;
        case MQTT_EVENT_ERROR:
            if (event->error_handle &&
                event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED &&
                (event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME ||
                 event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED))
                mqtt_denied = true;
            break;
        case MQTT_EVENT_DATA:
            receive_report(event);
            break;
        default: return;
    }
    wake();
}

void stop_mqtt() {
    if (mqtt) {
        esp_mqtt_client_stop(mqtt);
        esp_mqtt_client_destroy(mqtt);
        mqtt = nullptr;
    }
    mqtt_transport_busy = false;
    clear_assembly();
    Payload old;
    while (xQueueReceive(reports, &old, 0) == pdTRUE) heap_caps_free(old.bytes);
    mqtt_connected = mqtt_subscribed = mqtt_denied = packet_lost = false;
    subscription_id = -1;
    last_packet_ms = last_snapshot_ms = 0;
}

void start_mqtt() {
    std::snprintf(report_topic, sizeof(report_topic), "device/%s/report", account->device.serial);
    std::snprintf(request_topic, sizeof(request_topic), "device/%s/request", account->device.serial);
    std::snprintf(client_id, sizeof(client_id), "gogo2-%08lx-%08lx",
                  static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()));
    esp_mqtt_client_config_t cfg{};
    cfg.broker.address.uri = account->china ? "mqtts://cn.mqtt.bambulab.com:8883" :
                                             "mqtts://us.mqtt.bambulab.com:8883";
    cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.credentials.client_id = client_id;
    cfg.credentials.username = account->username;
    cfg.credentials.authentication.password = account->token;
    cfg.session.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
    cfg.session.keepalive = 30;
    cfg.network.reconnect_timeout_ms = 10000;
    cfg.network.timeout_ms = 6500;
    cfg.buffer.size = 2048;
    mqtt = esp_mqtt_client_init(&cfg);
    if (mqtt && (esp_mqtt_client_register_event(mqtt, MQTT_EVENT_ANY, mqtt_event, nullptr) != ESP_OK ||
                 esp_mqtt_client_start(mqtt) != ESP_OK)) stop_mqtt();
}

void request_snapshot(uint32_t now) {
    char message[110];
    std::snprintf(message, sizeof(message),
        "{\"pushing\":{\"sequence_id\":\"%lu\",\"command\":\"pushall\",\"version\":1,\"push_target\":1}}",
        static_cast<unsigned long>(++sequence));
    if (esp_mqtt_client_enqueue(mqtt, request_topic, message, 0, 0, 0, true) >= 0)
        last_snapshot_ms = now;
}

bool numeric(const cJSON* root, const char* key, double& value) {
    const auto* item = field(root, key);
    if (cJSON_IsNumber(item)) value = item->valuedouble;
    else if (const char* text = cJSON_GetStringValue(item)) {
        char* end;
        value = std::strtod(text, &end);
        if (end == text || *end) return false;
    } else return false;
    return std::isfinite(value);
}

void integer(const cJSON* root, const char* key, int& target, int low, int high) {
    double value;
    if (numeric(root, key, value) && value >= low && value <= high) target = static_cast<int>(value);
}
void temperature(const cJSON* root, const char* key, float& target) {
    double value;
    if (numeric(root, key, value) && value >= 0 && value <= 400) target = value;
}
uint32_t color_rgb(const char* text) {
    uint32_t color = 0;
    for (unsigned i = 0; i < 6; ++i) {
        const char c = text[i];
        unsigned nibble;
        if (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') nibble = c - 'A' + 10;
        else return 0;
        color = (color << 4) | nibble;
    }
    return color;
}

const char* reported_color(const cJSON* tray) {
    const char* color = string_field(tray, "tray_color");
    if (std::strlen(color) < 6)
        color = cJSON_GetStringValue(cJSON_GetArrayItem(field(tray, "cols"), 0));
    return color && std::strlen(color) >= 6 ? color : nullptr;
}

void decode_ams(const cJSON* print, BambuState& next) {
    int tray_now = -1;
    const auto* ams = field(print, "ams");
    integer(ams, "tray_now", tray_now, 0, 255);
    const auto* extruder = cJSON_GetArrayItem(field(field(print, "extruder"), "info"), 0);
    int snow = -1;
    integer(extruder, "snow", snow, 0, 65535);
    if (snow >= 0) {
        const int unit = snow >> 8;
        if (unit == 254 || unit == 255) tray_now = unit;
        else if (snow == 255 || snow < 4) tray_now = snow;
    }
    if (tray_now >= 0) next.active_tray = tray_now;
    const auto* units = field(ams, "ams");
    if (!cJSON_IsArray(units)) return;

    if (!cJSON_GetArraySize(units)) {
        next.has_ams = false;
        for (int i = 0; i < 4; ++i) {
            next.material[i][0] = 0;
            next.color[i] = 0;
            next.tray_remaining[i] = -1;
        }
        return;
    }
    const auto* trays = field(cJSON_GetArrayItem(units, 0), "tray");
    if (!cJSON_IsArray(trays)) return;
    next.has_ams = true;
    const auto* tray = static_cast<const cJSON*>(nullptr);
    cJSON_ArrayForEach(tray, trays) {
        int id = -1;
        integer(tray, "id", id, 0, 3);
        if (id < 0) continue;
        const auto* type = field(tray, "tray_type");
        if (const char* material = cJSON_GetStringValue(type)) {
            if (std::strncmp(material, next.material[id], sizeof(next.material[id]) - 1)) {
                next.color[id] = 0;
                next.tray_remaining[id] = -1;
            }
            copy_display_text(next.material[id], material);
        }
        if (const char* color = reported_color(tray)) next.color[id] = color_rgb(color);
        int remaining = -2;
        integer(tray, "remain", remaining, -1, 100);
        // AMS Lite uses zero for spools whose remaining quantity is uncalibrated.
        if (remaining >= -1) next.tray_remaining[id] = remaining > 0 ? remaining : -1;
        if (cJSON_IsString(type) && !next.material[id][0]) {
            next.color[id] = 0;
            next.tray_remaining[id] = -1;
        }
    }
}

void decode_cloud_task(const cJSON* print, BambuState& next, bool new_job) {
    if (new_job) {
        next.cloud_task[0] = 0;
        next.cloud_plate = 0;
    }
    const auto* task = field(print, "task_id");
    // The plate endpoint is keyed by task_id. subtask_id identifies a
    // subtask and may be present in reports that omit the cloud task ID.
    char numeric_id[sizeof(next.cloud_task)]{};
    const char* id = cJSON_GetStringValue(task);
    if (cJSON_IsNumber(task) && task->valuedouble >= 1 && task->valuedouble <= 9007199254740991.0 &&
        std::floor(task->valuedouble) == task->valuedouble) {
        std::snprintf(numeric_id, sizeof(numeric_id), "%.0f", task->valuedouble);
        id = numeric_id;
    }
    if (id && std::strcmp(id, next.cloud_task)) {
        const size_t length = std::strlen(id);
        if (length && length < sizeof(next.cloud_task) && std::strspn(id, "0123456789") == length &&
            std::strspn(id, "0") != length) {
            if (next.cloud_task[0]) next.cloud_plate = 0;
            strlcpy(next.cloud_task, id, sizeof(next.cloud_task));
        }
    }
    integer(print, "plate_idx", next.cloud_plate, 1, 999);
    if (!next.cloud_plate) {
        const char* file = std::strstr(string_field(print, "gcode_file"), "plate_");
        if (file) {
            const auto plate = std::strtol(file + 6, nullptr, 10);
            if (plate > 0 && plate <= 999) next.cloud_plate = plate;
        }
    }
}

void apply_report(const Payload& payload, uint32_t now) {
    const Json doc(cJSON_ParseWithLength(payload.bytes, payload.size), cJSON_Delete);
    const auto* print = field(doc.get(), "print");
    if (!cJSON_IsObject(print)) return;
    auto next = bambu_cloud_state();
    const bool first_live_report = next.connection != BambuConnection::LIVE;
    const bool was_idle = !std::strcmp(next.phase, "IDLE");
    const int previous_plate = next.cloud_plate;
    char previous_task[sizeof(next.cloud_task)];
    std::memcpy(previous_task, next.cloud_task, sizeof(previous_task));
    next.connection = BambuConnection::LIVE;
    const auto* phase = field(print, "gcode_state");
    const char* job = cJSON_GetStringValue(field(print, "subtask_name"));
    char job_name[sizeof(next.job)]{};
    if (job) copy_display_text(job_name, job);
    const char* job_id = string_field(print, "subtask_id");
    const bool has_job_id = ascii_id(job_id, sizeof(next.job_id)) && std::strcmp(job_id, "0");
    const bool new_job = (has_job_id && next.job_id[0] && std::strcmp(next.job_id, job_id)) ||
                         (job_name[0] && next.job[0] && std::strcmp(job_name, next.job));
    if (new_job) {
        // A delta for a new job must not inherit the previous job's progress.
        next.percent = next.minutes = next.layer = next.layers = -1;
        next.completion_time = 0;
        next.stage = -1;
        if (!job) next.job[0] = 0;
    }
    if (has_job_id) strlcpy(next.job_id, job_id, sizeof(next.job_id));
    if (cJSON_IsString(phase)) copy_display_text(next.phase, cJSON_GetStringValue(phase));
    if (job) strlcpy(next.job, job_name, sizeof(next.job));
    decode_cloud_task(print, next, new_job);
    if (new_job || std::strcmp(next.cloud_task, thumbnail_request.task) ||
        next.cloud_plate != thumbnail_request.plate) next.thumbnail_revision = 0;
    integer(print, "mc_percent", next.percent, 0, 100);
    const int prior_minutes = next.minutes;
    integer(print, "mc_remaining_time", next.minutes, 0, 99999);
    if (next.minutes >= 0 && (next.minutes != prior_minutes || !next.completion_time)) {
        const auto wall_time = std::time(nullptr);
        if (wall_time > 0) next.completion_time = wall_time + next.minutes * 60LL;
    }
    integer(print, "stg_cur", next.stage, -1, 255);
    integer(print, "spd_lvl", next.speed_level, 1, 4);
    if (const char* signal = string_field(print, "wifi_signal"); *signal) {
        char* suffix;
        const long dbm = std::strtol(signal, &suffix, 10);
        if (dbm >= -127 && dbm < 0 && (!*suffix || !std::strcmp(suffix, "dBm")))
            next.wifi_dbm = dbm;
    } else integer(print, "wifi_signal", next.wifi_dbm, -127, -1);
    integer(print, "layer_num", next.layer, 0, 999999);
    integer(print, "total_layer_num", next.layers, 0, 999999);
    temperature(print, "nozzle_temper", next.nozzle);
    temperature(print, "nozzle_target_temper", next.nozzle_target);
    temperature(print, "bed_temper", next.bed);
    temperature(print, "bed_target_temper", next.bed_target);
    int reported_fan = -1;
    double error;
    if (numeric(print, "fan_gear", error) && error >= 0 && error <= UINT32_MAX) {
        next.fan = ((static_cast<uint32_t>(error) & 255) * 100 + 127) / 255;
        next.fan_pwm_seen = true;
    } else if (!next.fan_pwm_seen) {
        integer(print, "cooling_fan_speed", reported_fan, 0, 15);
        if (reported_fan >= 0) next.fan = (reported_fan * 100 + 7) / 15;
    }
    if (numeric(print, "print_error", error) && error >= 0 && error <= UINT32_MAX) next.print_error = error;
    const auto* hms = field(print, "hms");
    if (cJSON_IsArray(hms)) {
        next.hms_count = cJSON_GetArraySize(hms);
        next.hms_code = 0;
        if (numeric(cJSON_GetArrayItem(hms, 0), "code", error) && error >= 0 && error <= UINT32_MAX)
            next.hms_code = error;
    }
    decode_ams(print, next);
    const auto* external = field(print, "vt_tray");
    if (!external) external = field(doc.get(), "vt_tray");
    if (const char* type = cJSON_GetStringValue(field(external, "tray_type")))
        copy_display_text(next.external_material, type);
    if (const char* color = reported_color(external))
        next.external_color = color_rgb(color);
    last_packet_ms = now;
    xSemaphoreTake(mutex, portMAX_DELAY);
    state = next;
    revision.fetch_add(1);
    xSemaphoreGive(mutex);
    const bool is_idle = !std::strcmp(next.phase, "IDLE");
    if (first_live_report || new_job || was_idle != is_idle || previous_plate != next.cloud_plate ||
        std::strcmp(previous_task, next.cloud_task)) {
        ESP_LOGI(TAG, "Printer report: %s, cloud task %s, plate=%d",
                 is_idle ? "idle" : "status updated",
                 next.cloud_task[0] ? "available" : "missing",
                 next.cloud_plate);
    }
}

void update_mqtt(uint32_t now) {
    if (config_changed) {
        stop_mqtt();
        xSemaphoreTake(mutex, portMAX_DELAY);
        state = {};
        heap_caps_free(thumbnail_pixels);
        thumbnail_pixels = nullptr;
        thumbnail_request = {};
        thumbnail_result = ThumbnailResult::PENDING;
        strlcpy(state.printer, account->device.name, sizeof(state.printer));
        revision.fetch_add(1);
        xSemaphoreGive(mutex);
        config_changed = false;
        last_start_ms = now - 10000;
    }
    const bool configured = valid_token(account->token) &&
        ascii_id(account->username, sizeof(account->username)) &&
        ascii_id(account->device.serial, sizeof(account->device.serial));
    const bool wifi_connected = network_sta_connected();
    const bool time_ready = wifi_connected && network_time_synchronized();
    const bool app_open = active;
    static uint8_t last_prerequisites = 0xff;
    const uint8_t prerequisites = app_open
        ? (configured ? 1 : 0) | (wifi_connected ? 2 : 0) | (time_ready ? 4 : 0)
        : 0xff;
    if (prerequisites != last_prerequisites) {
        last_prerequisites = prerequisites;
        if (app_open)
            ESP_LOGI(TAG, "Cloud prerequisites: configured=%d, wifi=%d, clock=%d",
                     configured, wifi_connected, time_ready);
    }
    if (!configured || !app_open || !time_ready) {
        if (mqtt) stop_mqtt();
        set_connection(!configured ? BambuConnection::UNCONFIGURED :
                       app_open ? BambuConnection::WIFI : BambuConnection::OFFLINE);
        return;
    }
    if (!mqtt && now - last_start_ms >= 10000) {
        mqtt_transport_busy = true;
        if (!active) {
            mqtt_transport_busy = false;
            return;
        }
        last_start_ms = now;
        start_mqtt();
        if (!mqtt) mqtt_transport_busy = false;
    }
    if (mqtt_denied || !mqtt_connected) {
        set_connection(mqtt_denied ? BambuConnection::AUTH_ERROR : BambuConnection::CONNECTING);
        return;
    }
    if (subscription_id < 0) subscription_id = esp_mqtt_client_subscribe(mqtt, report_topic, 0);
    if (!mqtt_subscribed) return;
    if (!last_snapshot_ms || now - last_snapshot_ms >= 1500) {
        const bool forced = refresh.exchange(false);
        if (forced) thumbnail_request.attempts = 0;
        const bool lost = packet_lost.exchange(false);
        if (!last_snapshot_ms || forced || lost || now - last_snapshot_ms >= kSnapshotInterval)
            request_snapshot(now);
    }
    if (!last_packet_ms) set_connection(BambuConnection::WAITING);
    else if (now - last_packet_ms >= kStaleAfter) set_connection(BambuConnection::OFFLINE);
}

bool thumbnail_url_allowed(const char* url) {
    if (std::strncmp(url, "https://", 8) != 0 || std::strlen(url) >= 4096) return false;
    const char* host = url + 8;
    const char* end = std::strchr(host, '/');
    if (!end || end == host) return false;
    for (const char* p = host; p != end; ++p) {
        if ((*p < 'a' || *p > 'z') && (*p < '0' || *p > '9') && *p != '.' && *p != '-')
            return false;
    }
    constexpr const char* suffixes[]{".bambulab.cn", ".bambulab.com", ".bblcdn.com",
                                    ".aliyuncs.com", ".amazonaws.com", ".amazonaws.com.cn",
                                    ".makerworld.com", ".makerworld.com.cn"};
    for (const auto* suffix : suffixes) {
        const auto length = std::strlen(suffix);
        if (static_cast<size_t>(end - host) > length && !std::strncmp(end - length, suffix, length))
            return true;
    }
    return false;
}

const char* plate_thumbnail_url(const cJSON* metadata, int plate) {
    const auto* context = field(metadata, "context");
    if (!context) context = field(data_object(metadata), "context");
    const auto* plates = field(context, "plates");
    if (!cJSON_IsArray(plates)) return "";
    if (!plate && cJSON_GetArraySize(plates) == 1)
        return string_field(field(cJSON_GetArrayItem(plates, 0), "thumbnail"), "url");
    const cJSON* entry = nullptr;
    cJSON_ArrayForEach(entry, plates) {
        int index = 0;
        integer(entry, "index", index, 1, 999);
        if (plate && plate == index) return string_field(field(entry, "thumbnail"), "url");
    }
    return "";
}

ThumbnailResult fetch_thumbnail(uint16_t* pixels) {
    char path[80];
    std::snprintf(path, sizeof(path), "/v1/iot-service/api/user/task/%s", thumbnail_request.task);
    int status;
    const auto metadata = cloud_request(account->china, false, path, nullptr,
                                        account->token, status, 32768, kPreviewTimeoutMs);
    if (!metadata) {
        if (status == 200) ESP_LOGW(TAG, "Thumbnail task response is not valid JSON");
        else ESP_LOGW(TAG, "Thumbnail task lookup failed (HTTP %d)", status);
        return ThumbnailResult::TASK_REQUEST;
    }
    const auto* url = plate_thumbnail_url(metadata.get(), thumbnail_request.plate);
    if (!*url) {
        ESP_LOGW(TAG, "Preview URL missing for plate=%d", thumbnail_request.plate);
        return ThumbnailResult::MISSING_URL;
    }
    if (!thumbnail_url_allowed(url)) return ThumbnailResult::SOURCE;
    if (!active) return ThumbnailResult::PENDING;
    std::unique_ptr<char, decltype(&heap_caps_free)> data(
        static_cast<char*>(heap_caps_malloc(kThumbnailPngLimit + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    if (!data) return ThumbnailResult::MEMORY;
    HttpBody png{data.get(), kThumbnailPngLimit};
    // The signed storage URL carries its own authorization. Keep the account token on the API host.
    status = https_request(url, nullptr, nullptr, "image/png", png, kPreviewTimeoutMs);
    if (status != 200) {
        ESP_LOGW(TAG, "Thumbnail download failed (HTTP %d, overflow %d)", status, png.overflow);
        return ThumbnailResult::DOWNLOAD;
    }
    if (!active) return ThumbnailResult::PENDING;
    ESP_LOGI(TAG, "Preview PNG received: %zu bytes", png.used);
    return bambu_decode_thumbnail(data.get(), png.used, pixels) ?
               ThumbnailResult::READY : ThumbnailResult::FORMAT;
}

void drain_reports(uint32_t now) {
    Payload payload;
    while (xQueueReceive(reports, &payload, 0) == pdTRUE) {
        if (mqtt_connected && active) apply_report(payload, now);
        heap_caps_free(payload.bytes);
    }
}

const char* thumbnail_log_result(ThumbnailResult result) {
    switch (result) {
        case ThumbnailResult::PENDING: return "interrupted";
        case ThumbnailResult::READY: return "ready";
        case ThumbnailResult::MEMORY: return "allocation failed";
        case ThumbnailResult::TASK_REQUEST: return "task lookup failed";
        case ThumbnailResult::MISSING_URL: return "plate has no preview URL";
        case ThumbnailResult::SOURCE: return "preview URL rejected";
        case ThumbnailResult::DOWNLOAD: return "image download failed";
        case ThumbnailResult::FORMAT: return "PNG decode failed";
    }
    return "unknown";
}

void update_thumbnail(uint32_t now) {
    const auto current = bambu_cloud_state();
    if (current.connection != BambuConnection::LIVE || !current.cloud_task[0] ||
        !std::strcmp(current.phase, "IDLE") || !active) return;
    const bool changed = std::strcmp(current.cloud_task, thumbnail_request.task) ||
                         current.cloud_plate != thumbnail_request.plate;
    if (changed) {
        thumbnail_request = {};
        thumbnail_result = ThumbnailResult::PENDING;
        strlcpy(thumbnail_request.task, current.cloud_task, sizeof(thumbnail_request.task));
        thumbnail_request.plate = current.cloud_plate;
        xSemaphoreTake(mutex, portMAX_DELAY);
        heap_caps_free(thumbnail_pixels);
        thumbnail_pixels = nullptr;
        xSemaphoreGive(mutex);
    }
    if (current.thumbnail_revision || thumbnail_request.attempts >= 3 ||
        uxQueueMessagesWaiting(jobs)) return;
    if (thumbnail_request.attempts &&
        now - thumbnail_request.started_ms < (30000U << (thumbnail_request.attempts - 1))) return;
    thumbnail_request.started_ms = now;
    ++thumbnail_request.attempts;
    ESP_LOGI(TAG, "Thumbnail request: plate=%d, attempt=%u",
             thumbnail_request.plate, unsigned(thumbnail_request.attempts));
    std::unique_ptr<uint16_t, decltype(&heap_caps_free)> pixels(
        static_cast<uint16_t*>(heap_caps_malloc(kThumbnailPixels * sizeof(uint16_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    const auto result = pixels ? fetch_thumbnail(pixels.get()) : ThumbnailResult::MEMORY;
    drain_reports(now_ms());
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool current_request = active && mqtt_connected &&
        !std::strcmp(state.cloud_task, thumbnail_request.task) &&
        state.cloud_plate == thumbnail_request.plate;
    if (current_request) {
        thumbnail_result = result;
        if (result == ThumbnailResult::READY) {
            heap_caps_free(thumbnail_pixels);
            thumbnail_pixels = pixels.release();
            if (++thumbnail_generation == 0) ++thumbnail_generation;
            state.thumbnail_revision = thumbnail_generation;
            revision.fetch_add(1);
        }
    }
    xSemaphoreGive(mutex);
    ESP_LOGI(TAG, "Thumbnail result: %s",
             current_request ? thumbnail_log_result(result) : "discarded after task or connection changed");
}

void run(void*) {
    for (;;) {
        Job* job = nullptr;
        if (xQueueReceive(jobs, &job, 0) == pdTRUE) process_job(job);
        const uint32_t now = now_ms();
        update_mqtt(now);
        drain_reports(now);
        update_thumbnail(now);
        ulTaskNotifyTake(pdTRUE, active ? pdMS_TO_TICKS(250) : portMAX_DELAY);
    }
}
}  // namespace

const char* bambu_cloud_thumbnail_status() {
    const auto current = bambu_cloud_state();
    if (!active || current.connection != BambuConnection::LIVE)
        return "等待打印机联网";
    if (!std::strcmp(current.phase, "IDLE")) return "等待开始打印";
    if (!current.cloud_task[0]) return "当前任务未上报云端任务编号";
    if (current.thumbnail_revision) return "已取得盘面缩略图";
    switch (thumbnail_result.load()) {
        case ThumbnailResult::TASK_REQUEST: return "无法读取云端任务详情";
        case ThumbnailResult::MISSING_URL: return "云端任务没有返回这一盘的预览地址";
        case ThumbnailResult::SOURCE: return "云端返回了当前固件不支持的预览地址";
        case ThumbnailResult::DOWNLOAD: return "盘面缩略图下载失败";
        case ThumbnailResult::FORMAT: return "盘面缩略图格式不受支持";
        case ThumbnailResult::MEMORY: return "内存不足，无法加载盘面缩略图";
        default: return "等待加载盘面缩略图";
    }
}

bool bambu_cloud_copy_thumbnail(uint32_t expected_revision, uint16_t* pixels, size_t count) {
    if (!mutex || !expected_revision || !pixels || count < kThumbnailPixels) return false;
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool valid = thumbnail_pixels && expected_revision == state.thumbnail_revision;
    if (valid) std::memcpy(pixels, thumbnail_pixels, kThumbnailPixels * sizeof(uint16_t));
    xSemaphoreGive(mutex);
    return valid;
}

esp_err_t bambu_cloud_init() {
    mutex = xSemaphoreCreateMutex();
    jobs = xQueueCreate(1, sizeof(Job*));
    reports = xQueueCreate(2, sizeof(Payload));
    account = static_cast<Account*>(heap_caps_malloc(sizeof(Account), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (mutex && jobs && reports && account) {
        *account = {};
        load_account();
        portal.china = account->china;
        portal.signed_in = account->token[0] != 0;
        strlcpy(portal.serial, account->device.serial, sizeof(portal.serial));
        if (account->device.serial[0]) {
            portal.devices[0] = account->device;
            portal.device_count = 1;
        }
        config_changed = true;
        if (xTaskCreate(run, "bambu_cloud", 8192, nullptr, 4, &worker) == pdPASS) return ESP_OK;
    }
    if (mutex) vSemaphoreDelete(mutex);
    if (jobs) vQueueDelete(jobs);
    if (reports) vQueueDelete(reports);
    heap_caps_free(account);
    mutex = nullptr;
    jobs = reports = nullptr;
    account = nullptr;
    return ESP_ERR_NO_MEM;
}

void bambu_cloud_set_active(bool enabled) {
    if (active.exchange(enabled) != enabled) {
        ESP_LOGI(TAG, "Printer app %s", enabled ? "opened" : "closed");
        wake();
    }
}
void bambu_cloud_refresh() { refresh = true; wake(); }
uint32_t bambu_cloud_revision() { return revision.load(); }
bool bambu_cloud_transport_idle() { return !mqtt_transport_busy; }

BambuState bambu_cloud_state() {
    if (!mutex) return {};
    xSemaphoreTake(mutex, portMAX_DELAY);
    const BambuState copy = state;
    xSemaphoreGive(mutex);
    return copy;
}

BambuPortalState bambu_cloud_portal() {
    if (!mutex) return {};
    xSemaphoreTake(mutex, portMAX_DELAY);
    const BambuPortalState copy = portal;
    xSemaphoreGive(mutex);
    return copy;
}

esp_err_t bambu_cloud_submit(BambuAction action, bool china, const char* argument) {
    if (!worker) return ESP_ERR_INVALID_STATE;
    argument = argument ? argument : "";
    const size_t len = std::strlen(argument);
    if (len >= BAMBU_TOKEN_MAX) return ESP_ERR_INVALID_ARG;
    if (action == BambuAction::SEND_CODE) {
        const char* phone = china ? mainland_mobile(argument) : nullptr;
        if (phone) argument = phone;
        else if (!valid_email(argument, len)) return ESP_ERR_INVALID_ARG;
    }
    if (action == BambuAction::VERIFY && (len != 6 || std::strspn(argument, "0123456789") != len))
        return ESP_ERR_INVALID_ARG;
    if (action == BambuAction::TOKEN && !valid_token(argument)) return ESP_ERR_INVALID_ARG;
    if (action == BambuAction::SELECT && !ascii_id(argument, sizeof(BambuDevice::serial)))
        return ESP_ERR_INVALID_ARG;
    auto* job = static_cast<Job*>(heap_caps_malloc(sizeof(Job), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!job) return ESP_ERR_NO_MEM;
    job->action = action;
    job->china = china;
    strlcpy(job->value, argument, sizeof(job->value));
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (portal.busy || xQueueSend(jobs, &job, 0) != pdTRUE) {
        xSemaphoreGive(mutex);
        std::memset(job->value, 0, sizeof(job->value));
        heap_caps_free(job);
        return ESP_ERR_INVALID_STATE;
    }
    portal.busy = true;
    portal.message = "正在处理";
    xSemaphoreGive(mutex);
    wake();
    return ESP_OK;
}
