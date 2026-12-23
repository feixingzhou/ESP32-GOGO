#include "app_storage.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_check.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "settings_patch.h"

namespace {
constexpr const char* TAG = "storage";
constexpr const char* kNamespace = "bmsmon";
constexpr const char* kMountPath = "/littlefs";
constexpr uint16_t kSettingsVersion = 10;
bool mounted;
StaticSemaphore_t save_mutex_storage;
SemaphoreHandle_t save_mutex;

template <size_t N>
void get_string(nvs_handle_t handle, const char* key, char (&value)[N]) {
    size_t length = N;
    if (nvs_get_str(handle, key, value, &length) != ESP_OK) value[0] = '\0';
}

template <size_t N>
esp_err_t set_string(nvs_handle_t handle, const char* key, const char (&value)[N]) {
    return nvs_set_str(handle, key, value);
}
}

esp_err_t app_storage_init() {
    save_mutex = xSemaphoreCreateMutexStatic(&save_mutex_storage);
    esp_err_t result = nvs_flash_init();
    if (result == ESP_ERR_NVS_NO_FREE_PAGES ||
        result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // Preserve credentials, BMS identities and acknowledged upload state.
        // Recovery/erase is an explicit maintenance operation, not automatic.
        ESP_LOGE(TAG, "NVS needs maintenance; refusing to erase saved data");
        return result;
    }
    ESP_RETURN_ON_ERROR(result, TAG, "initialize NVS");

    const esp_vfs_littlefs_conf_t config = {
        .base_path = kMountPath,
        .partition_label = "littlefs",
        .partition = nullptr,
        .blockdev = nullptr,
        .format_if_mount_failed = false,
        .read_only = false,
        .dont_mount = false,
        .grow_on_mount = false,
    };
    result = esp_vfs_littlefs_register(&config);
    if (result == ESP_OK) {
        mounted = true;
        size_t total = 0;
        size_t used = 0;
        if (esp_littlefs_info("littlefs", &total, &used) == ESP_OK) {
            ESP_LOGI(TAG, "LittleFS mounted: %u/%u bytes used",
                     static_cast<unsigned>(used), static_cast<unsigned>(total));
        }
    } else {
        ESP_LOGW(TAG, "LittleFS unavailable (%s); settings remain available",
                 esp_err_to_name(result));
    }
    return ESP_OK;
}

esp_err_t app_storage_load(Settings& value) {
    Settings loaded;
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        value = loaded;
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(result, TAG, "open settings");

    uint32_t u32;
    uint16_t u16;
    uint8_t u8;
    int8_t i8;
    size_t size;
    uint16_t version = 0;
    nvs_get_u16(handle, "cfgVer", &version);
    if (nvs_get_u32(handle, "sleepSec", &u32) == ESP_OK) loaded.sleep_sec = u32;
    if (nvs_get_u32(handle, "screenSleep", &u32) == ESP_OK) loaded.screen_sleep_sec = u32;
    get_string(handle, "bmsName", loaded.bms_name);
    if (loaded.bms_name[0] == '\0') std::strcpy(loaded.bms_name, "JK_BMS");
    strlcpy(loaded.bms_names[0], loaded.bms_name, sizeof(loaded.bms_names[0]));
    if (version >= 9) {
        for (size_t index = 0; index < APP_BMS_PROFILE_COUNT; ++index) {
            char key[16];
            std::snprintf(key, sizeof(key), "bmsName%u", static_cast<unsigned>(index));
            get_string(handle, key, loaded.bms_names[index]);
            std::snprintf(key, sizeof(key), "bmsMac%u", static_cast<unsigned>(index));
            get_string(handle, key, loaded.bms_addresses[index]);
        }
        if (nvs_get_u8(handle, "bmsSel", &u8) == ESP_OK && u8 < APP_BMS_PROFILE_COUNT)
            loaded.bms_selected = u8;
    }
    if (nvs_get_u32(handle, "bright", &u32) == ESP_OK) loaded.brightness = std::min<uint32_t>(u32, 100);
    if (version >= 10 && nvs_get_u8(handle, "scrRot", &u8) == ESP_OK &&
        is_display_orientation(u8)) {
        loaded.display_orientation = static_cast<DisplayOrientation>(u8);
    } else if (nvs_get_i8(handle, "rot180", &i8) == ESP_OK && i8 != 0) {
        loaded.display_orientation = DisplayOrientation::PORTRAIT_REVERSED;
    }
    if (nvs_get_u8(handle, "gpsHz", &u8) == ESP_OK) loaded.gps_update_hz = u8;
    if (loaded.gps_update_hz != 1 && loaded.gps_update_hz != 2 &&
        loaded.gps_update_hz != 5 && loaded.gps_update_hz != 10) loaded.gps_update_hz = 10;
    get_string(handle, "wifiPass", loaded.wifi_admin_password);
    if (loaded.wifi_admin_password[0] == '\0') std::strcpy(loaded.wifi_admin_password, "admin8888");
    get_string(handle, "admUser", loaded.admin_username);
    if (loaded.admin_username[0] == '\0') std::strcpy(loaded.admin_username, "admin");
    get_string(handle, "apPass", loaded.wifi_ap_password);
    if (std::strlen(loaded.wifi_ap_password) < 8) std::strcpy(loaded.wifi_ap_password, "12345678");
    if (version >= 4) {
        // wifiCnt records how many slots were actually written; slots beyond
        // it are always empty strings and can be skipped.
        uint8_t stored_profiles = APP_WIFI_PROFILE_COUNT;
        nvs_get_u8(handle, "wifiCnt", &stored_profiles);
        const size_t scan_slots = std::min<size_t>(stored_profiles,
                                                   APP_WIFI_PROFILE_COUNT);
        for (size_t index = 0; index < scan_slots; ++index) {
            char ssid_key[16];
            char pass_key[16];
            std::snprintf(ssid_key, sizeof(ssid_key), "staSsid%u",
                          static_cast<unsigned>(index));
            std::snprintf(pass_key, sizeof(pass_key), "staPass%u",
                          static_cast<unsigned>(index));
            WifiProfile profile;
            size_t ssid_size = sizeof(profile.ssid);
            size_t pass_size = sizeof(profile.password);
            if (nvs_get_str(handle, ssid_key, profile.ssid, &ssid_size) == ESP_OK &&
                profile.ssid[0]) {
                nvs_get_str(handle, pass_key, profile.password, &pass_size);
                loaded.wifi_profiles[loaded.wifi_profile_count++] = profile;
            }
        }
        if (nvs_get_u8(handle, "wifiLast", &u8) == ESP_OK &&
            u8 < loaded.wifi_profile_count) {
            loaded.wifi_last_success_index = u8;
        }
    }
    if (loaded.wifi_profile_count == 0) {
        WifiProfile legacy;
        get_string(handle, "staSsid", legacy.ssid);
        get_string(handle, "staPass", legacy.password);
        if (legacy.ssid[0]) {
            loaded.wifi_profiles[0] = legacy;
            loaded.wifi_profile_count = 1;
            loaded.wifi_last_success_index = 0;
        }
    }
    if (nvs_get_i8(handle, "wifiOn", &i8) == ESP_OK) loaded.wifi_enabled = i8 != 0;
    if (nvs_get_i8(handle, "apOn", &i8) == ESP_OK) loaded.wifi_ap_enabled = i8 != 0;
    if (nvs_get_u16(handle, "slideSec", &u16) == ESP_OK) loaded.slideshow_sec = u16;
    if (nvs_get_i8(handle, "locValid", &i8) == ESP_OK) loaded.location_valid = i8 != 0;
    size = sizeof(loaded.latitude);
    nvs_get_blob(handle, "locLat", &loaded.latitude, &size);
    size = sizeof(loaded.longitude);
    nvs_get_blob(handle, "locLon", &loaded.longitude, &size);
    get_string(handle, "locDistrict", loaded.district);
    if (nvs_get_i8(handle, "wxValid", &i8) == ESP_OK) loaded.weather_cache_valid = i8 != 0;
    get_string(handle, "wxDistrict", loaded.weather_district);
    size = sizeof(loaded.weather_temperature_c);
    nvs_get_blob(handle, "wxTemp", &loaded.weather_temperature_c, &size);
    size = sizeof(loaded.weather_apparent_c);
    nvs_get_blob(handle, "wxFeel", &loaded.weather_apparent_c, &size);
    if (nvs_get_u8(handle, "wxHum", &u8) == ESP_OK) loaded.weather_humidity = u8;
    if (nvs_get_u8(handle, "wxCode", &u8) == ESP_OK) loaded.weather_code = u8;
    if (nvs_get_u32(handle, "wxUpdated", &u32) == ESP_OK) loaded.weather_updated_epoch = u32;
    if (nvs_get_u8(handle, "wxHrCount", &u8) == ESP_OK) loaded.weather_hourly_count = std::min<uint8_t>(u8, APP_WEATHER_HOURS);
    size = sizeof(loaded.weather_hourly_c);
    nvs_get_blob(handle, "wxHourly", loaded.weather_hourly_c, &size);
    size = sizeof(loaded.weather_hourly_humidity);
    nvs_get_blob(handle, "wxHrHum", loaded.weather_hourly_humidity, &size);
    size = sizeof(loaded.weather_hourly_precipitation_probability);
    nvs_get_blob(handle, "wxRainP", loaded.weather_hourly_precipitation_probability, &size);
    size = sizeof(loaded.weather_hourly_precipitation_mm);
    nvs_get_blob(handle, "wxRainM", loaded.weather_hourly_precipitation_mm, &size);
    size = sizeof(loaded.weather_wind_speed_kmh);
    nvs_get_blob(handle, "wxWind", &loaded.weather_wind_speed_kmh, &size);
    size = sizeof(loaded.weather_wind_gust_kmh);
    nvs_get_blob(handle, "wxGust", &loaded.weather_wind_gust_kmh, &size);
    size = sizeof(loaded.weather_surface_pressure_hpa);
    nvs_get_blob(handle, "wxPress", &loaded.weather_surface_pressure_hpa, &size);
    size = sizeof(loaded.weather_visibility_km);
    nvs_get_blob(handle, "wxVis", &loaded.weather_visibility_km, &size);
    nvs_get_i16(handle, "wxAqi", &loaded.weather_us_aqi);
    if (nvs_get_u16(handle, "wxWindDir", &u16) == ESP_OK) loaded.weather_wind_direction_deg = u16;
    if (nvs_get_u8(handle, "wxCloud", &u8) == ESP_OK) loaded.weather_cloud_cover = u8;
    if (version >= 6) {
        get_string(handle, "nasUrl", loaded.nas_url);
        get_string(handle, "nasUser", loaded.nas_username);
        get_string(handle, "nasPass", loaded.nas_password);
    }
    if (version >= 7) {
        if (nvs_get_i8(handle, "camOn", &i8) == ESP_OK) loaded.camera_enabled = i8 != 0;
        if (nvs_get_u8(handle, "camRes", &u8) == ESP_OK) loaded.camera_resolution = u8 == 1 ? 1 : 0;
        if (nvs_get_i8(handle, "camMir", &i8) == ESP_OK) loaded.camera_mirror = i8 != 0;
        if (nvs_get_i8(handle, "camFlip", &i8) == ESP_OK) loaded.camera_flip = i8 != 0;
    }
    if (version >= 8) {
        if (nvs_get_i8(handle, "histOn", &i8) == ESP_OK) loaded.history_upload_enabled = i8 != 0;
        get_string(handle, "histUrl", loaded.influx_url);
        get_string(handle, "histOrg", loaded.influx_org);
        get_string(handle, "histBucket", loaded.influx_bucket);
        get_string(handle, "histToken", loaded.influx_token);
        if (loaded.influx_bucket[0] == '\0') std::strcpy(loaded.influx_bucket, "gogo");
    }
    if (version < kSettingsVersion) {
        ESP_LOGI(TAG, "migrating legacy bmsmon settings to v%u", kSettingsVersion);
        nvs_close(handle);
        value = loaded;
        return app_storage_save(value);
    }
    nvs_close(handle);
    value = loaded;
    return ESP_OK;
}

static esp_err_t save_settings_unlocked(const Settings& value) {
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(kNamespace, NVS_READWRITE, &handle), TAG, "open settings");
    esp_err_t result = ESP_OK;
#define SAVE(call) do { if (result == ESP_OK) result = (call); } while (0)
    SAVE(nvs_set_u32(handle, "sleepSec", value.sleep_sec));
    SAVE(nvs_set_u32(handle, "screenSleep", value.screen_sleep_sec));
    SAVE(set_string(handle, "bmsName", value.bms_name));
    for (size_t index = 0; index < APP_BMS_PROFILE_COUNT; ++index) {
        char key[16];
        std::snprintf(key, sizeof(key), "bmsName%u", static_cast<unsigned>(index));
        SAVE(nvs_set_str(handle, key, value.bms_names[index]));
        std::snprintf(key, sizeof(key), "bmsMac%u", static_cast<unsigned>(index));
        SAVE(nvs_set_str(handle, key, value.bms_addresses[index]));
    }
    SAVE(nvs_set_u8(handle, "bmsSel", value.bms_selected < APP_BMS_PROFILE_COUNT ? value.bms_selected : 0));
    SAVE(nvs_set_u32(handle, "bright", value.brightness));
    SAVE(nvs_set_u8(handle, "scrRot", static_cast<uint8_t>(value.display_orientation)));
    SAVE(nvs_set_i8(handle, "rot180",
                    value.display_orientation == DisplayOrientation::PORTRAIT_REVERSED));
    SAVE(nvs_set_u8(handle, "gpsHz", value.gps_update_hz));
    SAVE(set_string(handle, "wifiPass", value.wifi_admin_password));
    SAVE(set_string(handle, "admUser", value.admin_username));
    SAVE(set_string(handle, "apPass", value.wifi_ap_password));
    const uint8_t profile_count = std::min<uint8_t>(
        value.wifi_profile_count,
        static_cast<uint8_t>(APP_WIFI_PROFILE_COUNT));
    for (size_t index = 0; index < APP_WIFI_PROFILE_COUNT; ++index) {
        char ssid_key[16];
        char pass_key[16];
        std::snprintf(ssid_key, sizeof(ssid_key), "staSsid%u",
                      static_cast<unsigned>(index));
        std::snprintf(pass_key, sizeof(pass_key), "staPass%u",
                      static_cast<unsigned>(index));
        SAVE(nvs_set_str(handle, ssid_key,
                         index < profile_count ? value.wifi_profiles[index].ssid : ""));
        SAVE(nvs_set_str(handle, pass_key,
                         index < profile_count ? value.wifi_profiles[index].password : ""));
    }
    SAVE(nvs_set_u8(handle, "wifiCnt", profile_count));
    SAVE(nvs_set_u8(handle, "wifiLast",
                    value.wifi_last_success_index < profile_count
                        ? value.wifi_last_success_index : 0));
    // Keep the legacy single-network keys mirrored to slot 0 so older firmware
    // can still recover a usable network after a rollback.
    SAVE(nvs_set_str(handle, "staSsid",
                     profile_count ? value.wifi_profiles[0].ssid : ""));
    SAVE(nvs_set_str(handle, "staPass",
                     profile_count ? value.wifi_profiles[0].password : ""));
    SAVE(nvs_set_i8(handle, "wifiOn", value.wifi_enabled));
    SAVE(nvs_set_i8(handle, "apOn", value.wifi_ap_enabled));
    // Removed in v5: erase the unused setting left by older firmware. A
    // fresh device does not have this key, which is already the desired state.
    if (result == ESP_OK) {
        const esp_err_t erase_result = nvs_erase_key(handle, "wifiSleep");
        if (erase_result != ESP_OK && erase_result != ESP_ERR_NVS_NOT_FOUND) {
            result = erase_result;
        }
    }
    SAVE(nvs_set_u16(handle, "slideSec", value.slideshow_sec));
    SAVE(nvs_set_i8(handle, "locValid", value.location_valid));
    SAVE(nvs_set_blob(handle, "locLat", &value.latitude, sizeof(value.latitude)));
    SAVE(nvs_set_blob(handle, "locLon", &value.longitude, sizeof(value.longitude)));
    SAVE(set_string(handle, "locDistrict", value.district));
    SAVE(nvs_set_i8(handle, "wxValid", value.weather_cache_valid));
    SAVE(set_string(handle, "wxDistrict", value.weather_district));
    SAVE(nvs_set_blob(handle, "wxTemp", &value.weather_temperature_c, sizeof(value.weather_temperature_c)));
    SAVE(nvs_set_blob(handle, "wxFeel", &value.weather_apparent_c, sizeof(value.weather_apparent_c)));
    SAVE(nvs_set_u8(handle, "wxHum", value.weather_humidity));
    SAVE(nvs_set_u8(handle, "wxCode", value.weather_code));
    SAVE(nvs_set_u32(handle, "wxUpdated", value.weather_updated_epoch));
    SAVE(nvs_set_u8(handle, "wxHrCount", value.weather_hourly_count));
    SAVE(nvs_set_blob(handle, "wxHourly", value.weather_hourly_c, sizeof(value.weather_hourly_c)));
    SAVE(nvs_set_blob(handle, "wxHrHum", value.weather_hourly_humidity, sizeof(value.weather_hourly_humidity)));
    SAVE(nvs_set_blob(handle, "wxRainP", value.weather_hourly_precipitation_probability, sizeof(value.weather_hourly_precipitation_probability)));
    SAVE(nvs_set_blob(handle, "wxRainM", value.weather_hourly_precipitation_mm, sizeof(value.weather_hourly_precipitation_mm)));
    SAVE(nvs_set_blob(handle, "wxWind", &value.weather_wind_speed_kmh, sizeof(value.weather_wind_speed_kmh)));
    SAVE(nvs_set_blob(handle, "wxGust", &value.weather_wind_gust_kmh, sizeof(value.weather_wind_gust_kmh)));
    SAVE(nvs_set_blob(handle, "wxPress", &value.weather_surface_pressure_hpa, sizeof(value.weather_surface_pressure_hpa)));
    SAVE(nvs_set_blob(handle, "wxVis", &value.weather_visibility_km, sizeof(value.weather_visibility_km)));
    SAVE(nvs_set_i16(handle, "wxAqi", value.weather_us_aqi));
    SAVE(nvs_set_u16(handle, "wxWindDir", value.weather_wind_direction_deg));
    SAVE(nvs_set_u8(handle, "wxCloud", value.weather_cloud_cover));
    SAVE(set_string(handle, "nasUrl", value.nas_url));
    SAVE(set_string(handle, "nasUser", value.nas_username));
    SAVE(set_string(handle, "nasPass", value.nas_password));
    SAVE(nvs_set_i8(handle, "camOn", value.camera_enabled));
    SAVE(nvs_set_u8(handle, "camRes", value.camera_resolution == 1 ? 1 : 0));
    SAVE(nvs_set_i8(handle, "camMir", value.camera_mirror));
    SAVE(nvs_set_i8(handle, "camFlip", value.camera_flip));
    SAVE(nvs_set_i8(handle, "histOn", value.history_upload_enabled));
    SAVE(set_string(handle, "histUrl", value.influx_url));
    SAVE(set_string(handle, "histOrg", value.influx_org));
    SAVE(set_string(handle, "histBucket", value.influx_bucket));
    SAVE(set_string(handle, "histToken", value.influx_token));
    SAVE(nvs_set_u16(handle, "cfgVer", kSettingsVersion));
    if (result == ESP_OK) result = nvs_commit(handle);
#undef SAVE
    nvs_close(handle);
    return result;
}

esp_err_t app_storage_save(const Settings& value) {
    xSemaphoreTake(save_mutex, portMAX_DELAY);
    const esp_err_t result = save_settings_unlocked(value);
    xSemaphoreGive(save_mutex);
    return result;
}

esp_err_t app_storage_apply_patch(const Settings& base, const Settings& edit, bool network_changed) {
    xSemaphoreTake(save_mutex, portMAX_DELAY);
    Settings merged = app_settings_copy();
    apply_settings_patch(merged, base, edit);
    const esp_err_t result = save_settings_unlocked(merged);
    if (result == ESP_OK) app_settings_request_update(merged, network_changed);
    xSemaphoreGive(save_mutex);
    return result;
}

esp_err_t app_storage_unmount() {
    if (!mounted) return ESP_OK;
    const esp_err_t result = esp_vfs_littlefs_unregister("littlefs");
    if (result == ESP_OK) mounted = false;
    return result;
}

const char* app_storage_mount_path() { return kMountPath; }
