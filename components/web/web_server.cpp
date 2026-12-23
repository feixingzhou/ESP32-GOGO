#include "bambu_cloud.h"
#include "cJSON.h"
#include "web_server.h"

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_storage.h"
#include "app_types.h"
#include "bms_history.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_littlefs.h"
#include "esp_wifi.h"
#include "mbedtls/base64.h"
#include "network.h"
#include "web_page.h"

namespace {
constexpr const char* TAG = "web";
constexpr uint16_t kMaxScanNetworks = 32;
constexpr uint32_t kScanChannelTimeMs = 40;
constexpr uint8_t kScanHomeChannelDwellMs = 30;
constexpr size_t kMaxUploadBytes = 240 * 320 * sizeof(uint16_t) + 12;
httpd_handle_t server;


esp_err_t send_error(httpd_req_t* request, const char* status, const char* text) {
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(request, text);
}

bool authorized(httpd_req_t* request) {
    const Settings settings = app_settings_copy();
    char authorization[256] = {};
    if (httpd_req_get_hdr_value_str(request, "Authorization", authorization,
                                    sizeof(authorization)) == ESP_OK &&
        strncasecmp(authorization, "Basic ", 6) == 0) {
        unsigned char decoded[128] = {};
        size_t decoded_length = 0;
        if (mbedtls_base64_decode(decoded, sizeof(decoded) - 1, &decoded_length,
                                  reinterpret_cast<const unsigned char*>(authorization + 6),
                                  std::strlen(authorization + 6)) == 0) {
            decoded[decoded_length] = '\0';
            char expected[128] = {};
            std::snprintf(expected, sizeof(expected), "%s:%s",
                          settings.admin_username, settings.wifi_admin_password);
            if (std::strcmp(reinterpret_cast<const char*>(decoded), expected) == 0) return true;
        }
    }
    char supplied[64] = {};
    if (httpd_req_get_hdr_value_str(request, "X-Admin-Password", supplied,
                                    sizeof(supplied)) != ESP_OK) return false;
    return std::strcmp(supplied, settings.wifi_admin_password) == 0;
}

esp_err_t require_basic_auth(httpd_req_t* request) {
    if (authorized(request)) return ESP_OK;
    httpd_resp_set_status(request, "401 Unauthorized");
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(request, "WWW-Authenticate", "Basic realm=\"GOGO 管理台\", charset=\"UTF-8\"");
    return httpd_resp_sendstr(request, "需要管理密码");
}

bool safe_name(const char* name) {
    if (!name || !*name || std::strlen(name) > 64 || name[0] == '.') return false;
    for (const char* character = name; *character; ++character) {
        const bool allowed = (*character >= 'a' && *character <= 'z') ||
                             (*character >= 'A' && *character <= 'Z') ||
                             (*character >= '0' && *character <= '9') ||
                             *character == '.' || *character == '-' || *character == '_';
        if (!allowed) return false;
    }
    return std::strstr(name, "..") == nullptr;
}

bool request_name(httpd_req_t* request, const char* key, char* value, size_t value_size) {
    char query[192] = {};
    return httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK &&
           httpd_query_key_value(query, key, value, value_size) == ESP_OK && safe_name(value);
}

int hex_value(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

bool url_decode(const char* encoded, char* decoded, size_t decoded_size) {
    if (!encoded || !decoded || decoded_size == 0) return false;
    size_t written = 0;
    for (const char* cursor = encoded; *cursor; ++cursor) {
        char character = *cursor;
        if (character == '+') {
            character = ' ';
        } else if (character == '%') {
            if (!cursor[1] || !cursor[2]) return false;
            const int high = hex_value(cursor[1]);
            const int low = hex_value(cursor[2]);
            if (high < 0 || low < 0) return false;
            character = static_cast<char>((high << 4) | low);
            cursor += 2;
        }
        if (written + 1 >= decoded_size) return false;
        decoded[written++] = character;
    }
    decoded[written] = '\0';
    return true;
}

bool query_value(const char* query, const char* key, char* value, size_t value_size) {
    // An SSID is at most 32 bytes over the air, but every UTF-8 byte may be
    // percent-encoded as three ASCII characters in form data.
    char encoded[769] = {};
    return query && httpd_query_key_value(query, key, encoded, sizeof(encoded)) == ESP_OK &&
           url_decode(encoded, value, value_size);
}

bool request_value(httpd_req_t* request, const char* key, char* value, size_t value_size) {
    char query[1024] = {};
    return httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK &&
           query_value(query, key, value, value_size);
}

bool read_form(httpd_req_t* request, char* form, size_t form_size) {
    if (request->content_len <= 0 || static_cast<size_t>(request->content_len) >= form_size) return false;
    size_t received_total = 0;
    while (received_total < static_cast<size_t>(request->content_len)) {
        const int received = httpd_req_recv(request, form + received_total,
            std::min<int>(request->content_len - received_total, form_size - received_total - 1));
        if (received <= 0) return false;
        received_total += received;
    }
    form[received_total] = '\0';
    return true;
}

bool form_value(const char* form, const char* key, char* value, size_t value_size) {
    return query_value(form, key, value, value_size);
}

size_t json_escape(char* output, size_t output_size, const char* input) {
    if (!output_size) return 0;
    size_t used = 0;
    for (const unsigned char* cursor = reinterpret_cast<const unsigned char*>(input);
         *cursor && used + 1 < output_size; ++cursor) {
        if ((*cursor == '"' || *cursor == '\\') && used + 2 < output_size) {
            output[used++] = '\\';
            output[used++] = static_cast<char>(*cursor);
        } else if (*cursor >= 0x20) {
            output[used++] = static_cast<char>(*cursor);
        } else {
            output[used++] = '_';
        }
    }
    output[used] = '\0';
    return used;
}

bool append_format(char* output, size_t output_size, size_t& used,
                   const char* format, ...) {
    if (used >= output_size) return false;
    va_list arguments;
    va_start(arguments, format);
    const int written = std::vsnprintf(output + used, output_size - used,
                                       format, arguments);
    va_end(arguments);
    if (written < 0 || static_cast<size_t>(written) >= output_size - used) {
        output[output_size - 1] = '\0';
        return false;
    }
    used += static_cast<size_t>(written);
    return true;
}

int find_wifi_profile(const Settings& settings, const char* ssid) {
    const uint8_t count = std::min<uint8_t>(
        settings.wifi_profile_count,
        static_cast<uint8_t>(APP_WIFI_PROFILE_COUNT));
    for (uint8_t index = 0; index < count; ++index) {
        if (std::strcmp(settings.wifi_profiles[index].ssid, ssid) == 0) {
            return index;
        }
    }
    return -1;
}

bool upsert_wifi_profile(Settings& settings, const char* ssid,
                         const char* password) {
    int index = find_wifi_profile(settings, ssid);
    if (index < 0) {
        if (settings.wifi_profile_count >= APP_WIFI_PROFILE_COUNT) return false;
        index = settings.wifi_profile_count++;
    }
    strlcpy(settings.wifi_profiles[index].ssid, ssid,
            sizeof(settings.wifi_profiles[index].ssid));
    strlcpy(settings.wifi_profiles[index].password, password,
            sizeof(settings.wifi_profiles[index].password));
    // Saving a network is an explicit request to use it. Make it the next
    // connection candidate instead of silently reconnecting the old profile.
    settings.wifi_last_success_index = static_cast<uint8_t>(index);
    return true;
}

bool remove_wifi_profile(Settings& settings, const char* ssid) {
    const int found = find_wifi_profile(settings, ssid);
    if (found < 0) return false;
    const uint8_t index = static_cast<uint8_t>(found);
    for (uint8_t next = index + 1; next < settings.wifi_profile_count; ++next) {
        settings.wifi_profiles[next - 1] = settings.wifi_profiles[next];
    }
    settings.wifi_profiles[--settings.wifi_profile_count] = WifiProfile{};
    if (settings.wifi_profile_count == 0) {
        settings.wifi_last_success_index = 0;
    } else if (settings.wifi_last_success_index > index) {
        --settings.wifi_last_success_index;
    } else if (settings.wifi_last_success_index == index) {
        settings.wifi_last_success_index = 0;
    }
    return true;
}

void log_scan_heap(const char* phase) {
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "Wi-Fi scan heap %s: free=%u largest=%u minimum=%u", phase,
             static_cast<unsigned>(heap_caps_get_free_size(caps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(caps)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(caps)));
}

bool valid_r565(const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    uint8_t header[12] = {};
    const bool header_ok = std::fread(header, 1, sizeof(header), file) == sizeof(header) &&
                           std::memcmp(header, "R565", 4) == 0 && header[8] == 1;
    const uint16_t width = header[4] | (header[5] << 8);
    const uint16_t height = header[6] | (header[7] << 8);
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fclose(file);
    return header_ok && width > 0 && width <= 240 && height > 0 && height <= 320 &&
           size == static_cast<long>(sizeof(header) + width * height * sizeof(uint16_t));
}

esp_err_t index_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control",
                       "no-store, no-cache, must-revalidate");
    return httpd_resp_send(request, kWebIndex, HTTPD_RESP_USE_STRLEN);
}

esp_err_t status_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    const AppSnapshot state = app_snapshot_copy();
    const BmsHistoryStatus history = bms_history_status();
    size_t total = 0;
    size_t used = 0;
    esp_littlefs_info("littlefs", &total, &used);
    // JSON scratch is needed only while serving this request. Keep it off
    // both the HTTP task stack and the internal heap used by Wi-Fi and TLS.
    struct StatusBuffers {
        char response[3072];
        char escaped_ssid[67];
        char escaped_bms_name[67];
        char escaped_nas_url[321];
        char escaped_nas_user[65];
        char escaped_influx_url[321];
        char escaped_influx_org[129];
        char escaped_influx_bucket[129];
        char escaped_ap_ssid[67];
    };
    std::unique_ptr<StatusBuffers, decltype(&heap_caps_free)> buffers(
        static_cast<StatusBuffers*>(heap_caps_malloc(
            sizeof(StatusBuffers), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    if (!buffers) return send_error(request, "503 Service Unavailable", "状态缓冲区不足");
    auto& [response, escaped_ssid, escaped_bms_name, escaped_nas_url,
           escaped_nas_user, escaped_influx_url, escaped_influx_org,
           escaped_influx_bucket, escaped_ap_ssid] = *buffers;
    size_t response_used = 0;
    json_escape(escaped_ssid, sizeof(escaped_ssid), network_sta_ssid());
    json_escape(escaped_ap_ssid, sizeof(escaped_ap_ssid), network_ap_ssid());
    json_escape(escaped_bms_name, sizeof(escaped_bms_name),
                state.settings.bms_name);
    json_escape(escaped_nas_url, sizeof(escaped_nas_url), state.settings.nas_url);
    json_escape(escaped_nas_user, sizeof(escaped_nas_user), state.settings.nas_username);
    json_escape(escaped_influx_url, sizeof(escaped_influx_url), state.settings.influx_url);
    json_escape(escaped_influx_org, sizeof(escaped_influx_org), state.settings.influx_org);
    json_escape(escaped_influx_bucket, sizeof(escaped_influx_bucket), state.settings.influx_bucket);
    bool okay = append_format(response, sizeof(response), response_used,
        "{\"wifi\":%s,\"staConnected\":%s,\"staConfigured\":%s,"
        "\"staFailed\":false,\"ssid\":\"%s\",\"staIp\":\"%s\","
        "\"staIpv6\":\"%s\",\"rssi\":%d,\"activeProfile\":%u,"
        "\"savedNetworks\":[",
        state.wifi_connected ? "true" : "false",
        state.wifi_connected ? "true" : "false",
        state.settings.wifi_profile_count ? "true" : "false", escaped_ssid,
        network_sta_ip(), network_sta_ipv6_ready() ? network_sta_ipv6() : "",
        network_sta_rssi(), static_cast<unsigned>(network_active_profile()));
    const uint8_t profile_count = std::min<uint8_t>(
        state.settings.wifi_profile_count,
        static_cast<uint8_t>(APP_WIFI_PROFILE_COUNT));
    for (uint8_t index = 0; okay && index < profile_count; ++index) {
        json_escape(escaped_ssid, sizeof(escaped_ssid),
                    state.settings.wifi_profiles[index].ssid);
        okay = append_format(response, sizeof(response), response_used,
            "%s{\"ssid\":\"%s\",\"last\":%s,\"active\":%s}",
            index ? "," : "", escaped_ssid,
            index == state.settings.wifi_last_success_index ? "true" : "false",
            index == network_active_profile() ? "true" : "false");
    }
    okay = okay && append_format(response, sizeof(response), response_used,
        "],\"ap\":%s,\"apSsid\":\"%s\",\"apIp\":\"%s\","
        "\"free\":%u,\"wifiEnabled\":%s,\"apEnabled\":%s,"
        "\"bmsName\":\"%s\",\"brightness\":%u,\"rotation180\":%s,\"displayOrientation\":%u,"
        "\"sleepSec\":%u,\"screenSleepSec\":%u,\"gpsHz\":%u,"
        "\"slideshowSec\":%u,\"nasUrl\":\"%s\",\"nasUser\":\"%s\","
        "\"historyUploadEnabled\":%s,\"influxUrl\":\"%s\","
        "\"influxOrg\":\"%s\",\"influxBucket\":\"%s\",\"influxTokenSet\":%s,"
        "\"history\":{\"configured\":%s,\"uploading\":%s,\"failed\":%s,"
        "\"stored\":%" PRIu32 ",\"pending\":%" PRIu32 ",\"dropped\":%" PRIu32 ",\"http\":%d},"
        "\"cameraEnabled\":%s,\"cameraResolution\":%u,\"cameraMirror\":%s,\"cameraFlip\":%s,\"ble\":%s,"
        "\"bms\":{\"valid\":%s,\"voltage\":%.2f,\"current\":%.2f,\"soc\":%u},"
        "\"gps\":{\"valid\":%s,\"speed\":%.1f,\"satellites\":%u,"
        "\"latitude\":%.7f,\"longitude\":%.7f}}",
        network_ap_running() ? "true" : "false", escaped_ap_ssid, network_ap_ip(),
        static_cast<unsigned>(total >= used ? total - used : 0),
        state.settings.wifi_enabled ? "true" : "false",
        state.settings.wifi_ap_enabled ? "true" : "false",
        escaped_bms_name, state.settings.brightness,
        state.settings.display_orientation == DisplayOrientation::PORTRAIT_REVERSED ? "true" : "false",
        static_cast<unsigned>(state.settings.display_orientation),
        static_cast<unsigned>(state.settings.sleep_sec),
        static_cast<unsigned>(state.settings.screen_sleep_sec),
        state.settings.gps_update_hz,
        state.settings.slideshow_sec, escaped_nas_url, escaped_nas_user,
        state.settings.history_upload_enabled ? "true" : "false",
        escaped_influx_url, escaped_influx_org, escaped_influx_bucket,
        state.settings.influx_token[0] ? "true" : "false",
        history.configured ? "true" : "false",
        history.uploading ? "true" : "false",
        history.last_upload_failed ? "true" : "false",
        history.stored_records, history.pending_records,
        history.dropped_records, history.last_http_status,
        state.settings.camera_enabled ? "true" : "false",
        state.settings.camera_resolution,
        state.settings.camera_mirror ? "true" : "false",
        state.settings.camera_flip ? "true" : "false", state.ble_connected ? "true" : "false",
        state.bms.valid ? "true" : "false", state.bms.total_voltage,
        state.bms.current, state.bms.soc,
        state.gps.valid ? "true" : "false", state.gps.speed_kmh,
        state.gps.satellites, state.gps.latitude, state.gps.longitude);
    if (!okay) return send_error(request, "500 Internal Server Error",
                                 "状态响应过长");
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, response);
}

esp_err_t upload_handler(httpd_req_t* request) {
    if (!authorized(request)) return send_error(request, "401 Unauthorized", "密码错误");
    char name[65] = {};
    if (!request_name(request, "name", name, sizeof(name)))
        return send_error(request, "400 Bad Request", "文件名无效");
    const char* extension = std::strrchr(name, '.');
    if (!extension || strcasecmp(extension, ".r565") != 0)
        return send_error(request, "415 Unsupported Media Type", "仅支持 .r565");
    if (request->content_len <= 12 || request->content_len > kMaxUploadBytes)
        return send_error(request, "413 Payload Too Large", "R565 文件大小无效");
    size_t total = 0, used = 0;
    if (esp_littlefs_info("littlefs", &total, &used) != ESP_OK ||
        total < used || static_cast<size_t>(request->content_len) > total - used)
        return send_error(request, "507 Insufficient Storage", "LittleFS 空间不足");
    char path[128];
    std::snprintf(path, sizeof(path), "%s/images/%s.part", app_storage_mount_path(), name);
    char directory[96];
    std::snprintf(directory, sizeof(directory), "%s/images", app_storage_mount_path());
    mkdir(directory, 0755);
    FILE* file = std::fopen(path, "wb");
    if (!file) return send_error(request, "507 Insufficient Storage", "无法创建文件");
    char buffer[1024];
    int remaining = request->content_len;
    bool okay = true;
    while (remaining > 0) {
        const int received = httpd_req_recv(request, buffer, std::min<int>(remaining, sizeof(buffer)));
        if (received <= 0 || std::fwrite(buffer, 1, received, file) != static_cast<size_t>(received)) {
            okay = false;
            break;
        }
        remaining -= received;
    }
    std::fclose(file);
    if (!okay) { unlink(path); return send_error(request, "500 Internal Server Error", "上传失败"); }
    if (!valid_r565(path)) {
        unlink(path);
        return send_error(request, "400 Bad Request", "R565 文件头、尺寸或长度无效");
    }
    char final_path[128];
    std::snprintf(final_path, sizeof(final_path), "%s/images/%s", app_storage_mount_path(), name);
    if (access(final_path, F_OK) == 0) {
        unlink(path);
        return send_error(request, "409 Conflict", "目标文件已存在");
    }
    if (rename(path, final_path) != 0) { unlink(path); return send_error(request, "500 Internal Server Error", "保存失败"); }
    ESP_LOGI(TAG, "uploaded %s (%d bytes)", name, request->content_len);
    return httpd_resp_sendstr(request, "上传完成");
}

esp_err_t storage_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    size_t total = 0, used = 0;
    esp_littlefs_info("littlefs", &total, &used);
    char response[192];
    char escaped_ssid[67];
    json_escape(escaped_ssid, sizeof(escaped_ssid), network_ap_ssid());
    std::snprintf(response, sizeof(response),
                  "{\"total\":%u,\"used\":%u,\"free\":%u,\"ssid\":\"%s\",\"ip\":\"%s\"}",
                  static_cast<unsigned>(total), static_cast<unsigned>(used),
                  static_cast<unsigned>(total - used), escaped_ssid, network_ap_ip());
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, response);
}

esp_err_t list_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    char directory[96];
    std::snprintf(directory, sizeof(directory), "%s/images", app_storage_mount_path());
    DIR* stream = opendir(directory);
    httpd_resp_set_type(request, "application/json");
    esp_err_t send_result = httpd_resp_sendstr_chunk(request, "{\"files\":[");
    if (send_result != ESP_OK) {
        if (stream) closedir(stream);
        return send_result;
    }
    bool first = true;
    if (stream) {
        while (dirent* entry = readdir(stream)) {
            if (!safe_name(entry->d_name) || !std::strrchr(entry->d_name, '.') || strcasecmp(std::strrchr(entry->d_name, '.'), ".r565") != 0) continue;
            char name[65] = {};
            strlcpy(name, entry->d_name, sizeof(name));
            char path[192];
            std::snprintf(path, sizeof(path), "%s/%s", directory, name);
            struct stat info = {};
            if (stat(path, &info) != 0) continue;
            char item[160];
            std::snprintf(item, sizeof(item), "%s{\"name\":\"%s\",\"size\":%u}", first ? "" : ",", name, static_cast<unsigned>(info.st_size));
            send_result = httpd_resp_sendstr_chunk(request, item);
            if (send_result != ESP_OK) break;
            first = false;
        }
        closedir(stream);
    }
    if (send_result != ESP_OK) return send_result;
    send_result = httpd_resp_sendstr_chunk(request, "]}");
    if (send_result != ESP_OK) return send_result;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t delete_handler(httpd_req_t* request) {
    if (!authorized(request)) return send_error(request, "401 Unauthorized", "密码错误");
    char name[65] = {};
    if (!request_name(request, "name", name, sizeof(name))) return send_error(request, "400 Bad Request", "文件名无效");
    char path[128];
    std::snprintf(path, sizeof(path), "%s/images/%s", app_storage_mount_path(), name);
    if (unlink(path) != 0) return send_error(request, "404 Not Found", "文件不存在");
    return httpd_resp_sendstr(request, "删除完成");
}

esp_err_t rename_handler(httpd_req_t* request) {
    if (!authorized(request)) return send_error(request, "401 Unauthorized", "密码错误");
    char old_name[65] = {}, new_name[65] = {};
    if (!request_name(request, "name", old_name, sizeof(old_name)) ||
        (!request_name(request, "to", new_name, sizeof(new_name)) &&
         !request_name(request, "new", new_name, sizeof(new_name))))
        return send_error(request, "400 Bad Request", "文件名无效");
    const char* extension = std::strrchr(new_name, '.');
    if (!extension || strcasecmp(extension, ".r565") != 0) return send_error(request, "415 Unsupported Media Type", "仅支持 .r565");
    char old_path[128], new_path[128];
    std::snprintf(old_path, sizeof(old_path), "%s/images/%s", app_storage_mount_path(), old_name);
    std::snprintf(new_path, sizeof(new_path), "%s/images/%s", app_storage_mount_path(), new_name);
    if (access(new_path, F_OK) == 0) return send_error(request, "409 Conflict", "目标文件已存在");
    if (rename(old_path, new_path) != 0) return send_error(request, "404 Not Found", "文件不存在或无法改名");
    return httpd_resp_sendstr(request, "重命名完成");
}

esp_err_t wifi_scan_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    log_scan_heap("before");
    // A previous interrupted scan may still own the driver's dynamic result
    // list. Release it before asking the driver for another allocation.
    esp_wifi_clear_ap_list();
    wifi_mode_t previous_mode;
    const esp_err_t mode_result = esp_wifi_get_mode(&previous_mode);
    if (mode_result != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan mode query failed: %s", esp_err_to_name(mode_result));
        return send_error(request, "503 Service Unavailable", "Wi-Fi 当前不可扫描");
    }
    // ESP-IDF does not support scanning in AP-only mode. Add the unused STA
    // role, but keep it afterwards: switching back to AP mode restarts the
    // setup AP and unnecessarily disconnects the browser that requested this
    // scan. A later lifecycle transition can remove the unused STA role.
    if (previous_mode == WIFI_MODE_AP) {
        const esp_err_t apsta_result = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (apsta_result != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi scan enable STA failed: %s", esp_err_to_name(apsta_result));
            return send_error(request, "503 Service Unavailable", "无法准备 Wi-Fi 扫描");
        }
    }
    wifi_scan_config_t config = {};
    config.show_hidden = false;
    config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    config.scan_time.active.min = kScanChannelTimeMs;
    config.scan_time.active.max = kScanChannelTimeMs;
    config.home_chan_dwell_time = kScanHomeChannelDwellMs;
    const esp_err_t result = esp_wifi_scan_start(&config, true);
    if (result != ESP_OK) {
        log_scan_heap("failed");
        ESP_LOGW(TAG, "Wi-Fi scan start failed: %s", esp_err_to_name(result));
        return send_error(request, "503 Service Unavailable",
                          "Wi-Fi 当前不可扫描");
    }
    uint16_t count = 0;
    if (esp_wifi_scan_get_ap_num(&count) != ESP_OK) {
        esp_wifi_clear_ap_list();
        log_scan_heap("count-failed");
        return send_error(request, "500 Internal Server Error", "无法读取扫描结果");
    }
    count = std::min<uint16_t>(count, kMaxScanNetworks);
    httpd_resp_set_type(request, "application/json");
    esp_err_t send_result = httpd_resp_sendstr_chunk(request, "{\"networks\":[");
    char emitted[kMaxScanNetworks][33] = {};
    uint8_t emitted_count = 0;
    for (uint16_t index = 0;
         send_result == ESP_OK && index < count && emitted_count < kMaxScanNetworks; ++index) {
        wifi_ap_record_t record = {};
        if (esp_wifi_scan_get_ap_record(&record) != ESP_OK) break;
        char ssid[33] = {};
        strlcpy(ssid, reinterpret_cast<const char*>(record.ssid),
                sizeof(ssid));
        if (!ssid[0]) continue;
        bool duplicate = false;
        for (uint8_t emitted_index = 0; emitted_index < emitted_count;
             ++emitted_index) {
            if (std::strcmp(emitted[emitted_index], ssid) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        strlcpy(emitted[emitted_count], ssid, sizeof(emitted[emitted_count]));
        char escaped_ssid[67];
        json_escape(escaped_ssid, sizeof(escaped_ssid), ssid);
        char item[160];
        std::snprintf(item, sizeof(item), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"channel\":%u,\"secure\":%s}",
                      emitted_count ? "," : "", escaped_ssid,
                      record.rssi, record.primary,
                      record.authmode == WIFI_AUTH_OPEN ? "false" : "true");
        send_result = httpd_resp_sendstr_chunk(request, item);
        if (send_result == ESP_OK) ++emitted_count;
    }
    esp_wifi_clear_ap_list();
    if (send_result == ESP_OK) {
        send_result = httpd_resp_sendstr_chunk(request, "]}");
    }
    if (send_result == ESP_OK) {
        send_result = httpd_resp_send_chunk(request, nullptr, 0);
    }
    log_scan_heap("after");
    return send_result;
}

esp_err_t bambu_status_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    const auto state = bambu_cloud_portal();
    cJSON* root = cJSON_CreateObject();
    if (!root) return send_error(request, "503 Service Unavailable", "内存不足");
    cJSON_AddBoolToObject(root, "china", state.china);
    cJSON_AddBoolToObject(root, "signedIn", state.signed_in);
    cJSON_AddBoolToObject(root, "busy", state.busy);
    cJSON_AddBoolToObject(root, "awaitingCode", state.awaiting_code);
    cJSON_AddBoolToObject(root, "smsCode", state.sms_code);
    cJSON_AddStringToObject(root, "previewStatus", bambu_cloud_thumbnail_status());
    cJSON_AddStringToObject(root, "message", state.message);
    cJSON_AddStringToObject(root, "serial", state.serial);
    cJSON* devices = cJSON_AddArrayToObject(root, "devices");
    if (devices) {
        for (unsigned i = 0; i < state.device_count; ++i) {
            const auto& device = state.devices[i];
            cJSON* item = cJSON_CreateObject();
            if (!item) break;
            cJSON_AddItemToArray(devices, item);
            cJSON_AddStringToObject(item, "serial", device.serial);
            cJSON_AddStringToObject(item, "name", device.name);
            cJSON_AddStringToObject(item, "model", device.model);
            cJSON_AddBoolToObject(item, "online", device.online);
        }
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return send_error(request, "503 Service Unavailable", "内存不足");
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    const auto sent = httpd_resp_sendstr(request, json);
    cJSON_free(json);
    return sent;
}

esp_err_t bambu_action_handler(httpd_req_t* request) {
    if (require_basic_auth(request) != ESP_OK) return ESP_FAIL;
    // JSON is not a simple cross-origin form request. The local server does not
    // grant CORS, so another website cannot submit this credential action.
    char type[48]{};
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        std::strcmp(type, "application/json") != 0)
        return send_error(request, "415 Unsupported Media Type", "仅接受 JSON 请求");
    const size_t length = request->content_len;
    if (!length || length > BAMBU_TOKEN_MAX + 256)
        return send_error(request, "413 Payload Too Large", "请求内容过长");

    char* body = static_cast<char*>(heap_caps_malloc(length + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) return send_error(request, "503 Service Unavailable", "内存不足");
    size_t used = 0;
    while (used < length) {
        const int received = httpd_req_recv(request, body + used, length - used);
        if (received <= 0) {
            std::memset(body, 0, length + 1);
            heap_caps_free(body);
            return send_error(request, "400 Bad Request", "未收到完整请求");
        }
        used += received;
    }
    body[length] = 0;
    cJSON* json = cJSON_ParseWithLengthOpts(body, length + 1, nullptr, true);
    std::memset(body, 0, length + 1);
    heap_caps_free(body);
    const char* action = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "action"));
    char* value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "value"));
    const auto* region = cJSON_GetObjectItemCaseSensitive(json, "china");
    struct ActionName { const char* name; BambuAction action; };
    constexpr ActionName actions[]{
        {"send", BambuAction::SEND_CODE}, {"verify", BambuAction::VERIFY},
        {"token", BambuAction::TOKEN}, {"devices", BambuAction::DEVICES},
        {"select", BambuAction::SELECT}, {"clear", BambuAction::CLEAR},
    };
    auto result = ESP_ERR_INVALID_ARG;
    if (action && cJSON_IsBool(region)) {
        for (const auto& item : actions) {
            if (std::strcmp(action, item.name)) continue;
            result = bambu_cloud_submit(item.action, cJSON_IsTrue(region), value);
            break;
        }
    }
    if (value) std::memset(value, 0, std::strlen(value));
    cJSON_Delete(json);
    if (result == ESP_ERR_INVALID_ARG)
        return send_error(request, "400 Bad Request", "请检查手机号、邮箱、六位验证码或访问令牌");
    if (result == ESP_ERR_INVALID_STATE)
        return send_error(request, "409 Conflict", "应用不可用或正在处理另一项请求");
    if (result != ESP_OK)
        return send_error(request, "503 Service Unavailable", "当前无法处理请求");
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "正在处理");
}

esp_err_t wifi_settings_handler(httpd_req_t* request) {
    char form[2048] = {};
    const bool has_form = std::strcmp(request->uri, "/save") == 0 && read_form(request, form, sizeof(form));
    AppSnapshot state = app_snapshot_copy();
    char value[193] = {};
    bool is_authorized = authorized(request);
    // Legacy /save forms carry the current password in their POST body, never
    // in a URL query string (which can be retained by proxies and browser history).
    if (!is_authorized && has_form && form_value(form, "curPass", value, sizeof(value)))
        is_authorized = std::strcmp(value, state.settings.wifi_admin_password) == 0;
    if (!is_authorized) return send_error(request, "401 Unauthorized", "密码错误");
    const auto value_from_request = [&](const char* key) {
        return form_value(has_form ? form : nullptr, key, value, sizeof(value)) ||
               request_value(request, key, value, sizeof(value));
    };
    char requested_ssid[33] = {};
    char requested_password[65] = {};
    char delete_ssid[33] = {};
    const bool has_ssid = request_value(request, "ssid", requested_ssid,
                                        sizeof(requested_ssid)) ||
        form_value(has_form ? form : nullptr, "ssid", requested_ssid,
                   sizeof(requested_ssid));
    const bool has_password = request_value(request, "password",
                                            requested_password,
                                            sizeof(requested_password)) ||
        form_value(has_form ? form : nullptr, "staPass", requested_password,
                   sizeof(requested_password));
    const bool has_delete = request_value(request, "deleteSsid", delete_ssid,
                                          sizeof(delete_ssid)) ||
        form_value(has_form ? form : nullptr, "deleteSsid", delete_ssid,
                   sizeof(delete_ssid));
    const bool has_ap_enabled = value_from_request(has_form ? "apEnabled" : "ap");
    const bool requested_ap_enabled = has_ap_enabled && std::strcmp(value, "0") != 0;
    bool network_settings_changed = has_delete || has_ssid;
    if (has_delete) {
        if (!remove_wifi_profile(state.settings, delete_ssid)) {
            return send_error(request, "404 Not Found", "未找到该 Wi-Fi 配置");
        }
    } else if (has_ssid) {
        if (!requested_ssid[0]) {
            return send_error(request, "400 Bad Request", "Wi-Fi 名称不能为空");
        }
        const int existing = find_wifi_profile(state.settings, requested_ssid);
        if (!has_password && existing >= 0) {
            strlcpy(requested_password,
                    state.settings.wifi_profiles[existing].password,
                    sizeof(requested_password));
        }
        if (!upsert_wifi_profile(state.settings, requested_ssid,
                                 requested_password)) {
            return send_error(request, "409 Conflict", "最多保存 5 个 Wi-Fi");
        }
    }
    if (value_from_request(has_form ? "wifiEnabled" : "enabled")) {
        state.settings.wifi_enabled = std::strcmp(value, "0") != 0;
        network_settings_changed = true;
    }
    if (has_ap_enabled) {
        state.settings.wifi_ap_enabled = requested_ap_enabled;
        network_settings_changed = true;
    }
    if (value_from_request("bmsName") && value[0]) strlcpy(state.settings.bms_name, value, sizeof(state.settings.bms_name));
    if (value_from_request("brightness")) state.settings.brightness = std::clamp(std::atoi(value), 25, 100);
    if (value_from_request("displayOrientation")) {
        if (value[0] >= '0' && value[0] <= '3' && value[1] == '\0')
            state.settings.display_orientation = static_cast<DisplayOrientation>(value[0] - '0');
    } else if (value_from_request("displayRotation180")) {
        state.settings.display_orientation = std::strcmp(value, "0") != 0 ?
            DisplayOrientation::PORTRAIT_REVERSED : DisplayOrientation::PORTRAIT;
    }
    if (value_from_request("sleepSec")) state.settings.sleep_sec = std::max(0, std::atoi(value));
    if (value_from_request("screenSleepSec")) state.settings.screen_sleep_sec = std::max(0, std::atoi(value));
    if (value_from_request("gpsHz")) {
        const int hz = std::atoi(value);
        if (hz == 1 || hz == 2 || hz == 5 || hz == 10) state.settings.gps_update_hz = hz;
    }
    if (value_from_request("slideshowSec")) state.settings.slideshow_sec = std::clamp(std::atoi(value), 5, 60);
    if (value_from_request("nasUrl")) strlcpy(state.settings.nas_url, value, sizeof(state.settings.nas_url));
    if (value_from_request("cameraEnabled")) state.settings.camera_enabled = std::strcmp(value, "0") != 0;
    if (value_from_request("cameraResolution")) state.settings.camera_resolution = std::atoi(value) == 1 ? 1 : 0;
    if (value_from_request("cameraMirror")) state.settings.camera_mirror = std::strcmp(value, "0") != 0;
    if (value_from_request("cameraFlip")) state.settings.camera_flip = std::strcmp(value, "0") != 0;
    if (value_from_request("nasUser")) strlcpy(state.settings.nas_username, value, sizeof(state.settings.nas_username));
    if (value_from_request("nasPass") && value[0]) strlcpy(state.settings.nas_password, value, sizeof(state.settings.nas_password));
    if (value_from_request("historyUploadEnabled"))
        state.settings.history_upload_enabled = std::strcmp(value, "0") != 0;
    if (value_from_request("influxUrl")) {
        const bool has_http_scheme = std::strncmp(value, "http://", 7) == 0 ||
                                     std::strncmp(value, "https://", 8) == 0;
        if (value[0] && !has_http_scheme && std::strstr(value, "://") == nullptr) {
            // A bare host is normally a public reverse-proxy hostname. Prefer
            // HTTPS; users of an unencrypted LAN InfluxDB can explicitly type
            // http:// instead.
            const int written = std::snprintf(state.settings.influx_url,
                                              sizeof(state.settings.influx_url),
                                              "https://%s", value);
            if (written < 0 || static_cast<size_t>(written) >=
                                   sizeof(state.settings.influx_url)) {
                return send_error(request, "400 Bad Request", "InfluxDB 地址过长");
            }
        } else {
            strlcpy(state.settings.influx_url, value, sizeof(state.settings.influx_url));
        }
    }
    if (value_from_request("influxOrg"))
        strlcpy(state.settings.influx_org, value, sizeof(state.settings.influx_org));
    if (value_from_request("influxBucket"))
        strlcpy(state.settings.influx_bucket, value, sizeof(state.settings.influx_bucket));
    if (value_from_request("influxToken") && value[0])
        strlcpy(state.settings.influx_token, value, sizeof(state.settings.influx_token));
    if (value_from_request("adminPass") && std::strlen(value) >= 4)
        strlcpy(state.settings.wifi_admin_password, value, sizeof(state.settings.wifi_admin_password));
    if (value_from_request("adminUser") && value[0])
        strlcpy(state.settings.admin_username, value, sizeof(state.settings.admin_username));
    if (value_from_request("apPass") && value[0]) {
        if (std::strlen(value) < 8) {
            return send_error(request, "400 Bad Request", "热点密码至少 8 位");
        }
        strlcpy(state.settings.wifi_ap_password, value, sizeof(state.settings.wifi_ap_password));
        network_settings_changed = true;
    }
    const esp_err_t result = app_storage_save(state.settings);
    if (result != ESP_OK) return send_error(request, "500 Internal Server Error", "配置保存失败");
    // Commit the runtime copy before sending the response. If a client drops
    // the TCP socket while it is being sent, the successfully persisted Wi-Fi
    // profile must still appear in the next status response.
    app_settings_request_update(state.settings, network_settings_changed);
    return httpd_resp_sendstr(request, "配置已保存，正在应用");
}
}

esp_err_t web_server_start() {
    if (server) return ESP_OK;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    // The management page now serves several authenticated API endpoints.
    // A browser opening the captive portal can request them in quick
    // succession; 6 KiB is not enough for the HTTP handler call chain.
    config.stack_size = 10240;
    // LittleFS reads temporarily disable the Flash cache. ESP-IDF requires
    // the task initiating such a read to have its stack in internal RAM, so
    // do not move the HTTP server task stack to PSRAM here.
    // Three server sockets plus three browser sessions leaves four of the
    // default ten lwIP sockets for NAS, MQTT, DNS and history uploads.
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.max_uri_handlers = 22;
    ESP_RETURN_ON_ERROR(httpd_start(&server, &config), TAG, "start server");
    const httpd_uri_t index = {.uri = "/", .method = HTTP_GET, .handler = index_handler, .user_ctx = nullptr};
    const httpd_uri_t status = {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler, .user_ctx = nullptr};
    const httpd_uri_t storage = {.uri = "/api/storage", .method = HTTP_GET, .handler = storage_handler, .user_ctx = nullptr};
    const httpd_uri_t list = {.uri = "/api/images", .method = HTTP_GET, .handler = list_handler, .user_ctx = nullptr};
    const httpd_uri_t upload = {.uri = "/api/image", .method = HTTP_POST, .handler = upload_handler, .user_ctx = nullptr};
    const httpd_uri_t remove = {.uri = "/api/image/delete", .method = HTTP_POST, .handler = delete_handler, .user_ctx = nullptr};
    const httpd_uri_t rename = {.uri = "/api/image/rename", .method = HTTP_POST, .handler = rename_handler, .user_ctx = nullptr};
    const httpd_uri_t wifi_scan = {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = wifi_scan_handler, .user_ctx = nullptr};
    const httpd_uri_t wifi_settings = {.uri = "/api/settings/wifi", .method = HTTP_POST, .handler = wifi_settings_handler, .user_ctx = nullptr};
    const httpd_uri_t bambu_status = {.uri = "/api/bambu", .method = HTTP_GET, .handler = bambu_status_handler, .user_ctx = nullptr};
    const httpd_uri_t bambu_action = {.uri = "/api/bambu", .method = HTTP_POST, .handler = bambu_action_handler, .user_ctx = nullptr};
    // Keep the old management-page endpoints working while the UI migrates to /api/.
    const httpd_uri_t legacy_status = {.uri = "/status", .method = HTTP_GET, .handler = status_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_space = {.uri = "/space", .method = HTTP_GET, .handler = storage_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_list = {.uri = "/list", .method = HTTP_GET, .handler = list_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_scan = {.uri = "/scan", .method = HTTP_GET, .handler = wifi_scan_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_upload = {.uri = "/upload", .method = HTTP_POST, .handler = upload_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_delete = {.uri = "/delete", .method = HTTP_POST, .handler = delete_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_rename = {.uri = "/rename", .method = HTTP_POST, .handler = rename_handler, .user_ctx = nullptr};
    const httpd_uri_t legacy_save = {.uri = "/save", .method = HTTP_POST, .handler = wifi_settings_handler, .user_ctx = nullptr};
    httpd_register_uri_handler(server, &index);
    httpd_register_uri_handler(server, &status);
    httpd_register_uri_handler(server, &storage);
    httpd_register_uri_handler(server, &list);
    httpd_register_uri_handler(server, &upload);
    httpd_register_uri_handler(server, &remove);
    httpd_register_uri_handler(server, &rename);
    httpd_register_uri_handler(server, &wifi_scan);
    httpd_register_uri_handler(server, &wifi_settings);
    httpd_register_uri_handler(server, &bambu_status);
    httpd_register_uri_handler(server, &bambu_action);
    httpd_register_uri_handler(server, &legacy_status);
    httpd_register_uri_handler(server, &legacy_space);
    httpd_register_uri_handler(server, &legacy_list);
    httpd_register_uri_handler(server, &legacy_scan);
    httpd_register_uri_handler(server, &legacy_upload);
    httpd_register_uri_handler(server, &legacy_delete);
    httpd_register_uri_handler(server, &legacy_rename);
    httpd_register_uri_handler(server, &legacy_save);
    return ESP_OK;
}

void web_server_stop() {
    if (!server) return;
    httpd_stop(server);
    server = nullptr;
}

bool web_server_running() { return server != nullptr; }
