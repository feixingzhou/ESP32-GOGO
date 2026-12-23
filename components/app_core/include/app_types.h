#pragma once

#include <cstddef>
#include <cstdint>

constexpr std::size_t APP_MAX_CELLS = 32;
constexpr std::size_t APP_WEATHER_HOURS = 13;
constexpr std::size_t APP_WIFI_PROFILE_COUNT = 5;
constexpr std::size_t APP_BMS_PROFILE_COUNT = 2;
constexpr std::size_t APP_NAS_DISK_COUNT = 6;
constexpr std::size_t APP_MAX_LAUNCHER_APPS = 8;

struct WifiProfile {
    char ssid[33] = {};
    char password[65] = {};
};

enum class DisplayOrientation : uint8_t {
    PORTRAIT, LANDSCAPE, PORTRAIT_REVERSED, LANDSCAPE_REVERSED
};

constexpr bool is_display_orientation(uint8_t value) {
    return value <= static_cast<uint8_t>(DisplayOrientation::LANDSCAPE_REVERSED);
}

struct Settings {
    uint32_t sleep_sec = 300;
    uint32_t screen_sleep_sec = 60;
    char bms_name[32] = "JK_BMS";
    // Slot 0 inherits the legacy name on migration. Prefer MAC binding when
    // both boards advertise the same name; an empty MAC uses the name filter.
    char bms_names[APP_BMS_PROFILE_COUNT][32] = {"JK_BMS", ""};
    char bms_addresses[APP_BMS_PROFILE_COUNT][18] = {};
    uint8_t bms_selected = 0;
    uint8_t brightness = 100;
    DisplayOrientation display_orientation = DisplayOrientation::PORTRAIT;
    uint8_t gps_update_hz = 10;
    char admin_username[32] = "admin";
    char wifi_admin_password[64] = "admin8888";
    // WPA2 requires 8-63 characters. Shorter input is rejected on apply and
    // the previous password stays in effect.
    char wifi_ap_password[65] = "12345678";
    WifiProfile wifi_profiles[APP_WIFI_PROFILE_COUNT] = {};
    uint8_t wifi_profile_count = 0;
    uint8_t wifi_last_success_index = 0;
    bool wifi_enabled = true;
    // A fresh device exposes its configuration AP. Once saved, AP lifetime is
    // controlled exclusively by this user setting and never by app changes.
    bool wifi_ap_enabled = true;
    uint16_t slideshow_sec = 10;
    bool location_valid = false;
    double latitude = 0.0;
    double longitude = 0.0;
    char district[64] = {};
    bool weather_cache_valid = false;
    char weather_district[64] = {};
    float weather_temperature_c = 0.0f;
    float weather_apparent_c = 0.0f;
    uint8_t weather_humidity = 0;
    uint8_t weather_code = 0;
    uint32_t weather_updated_epoch = 0;
    uint8_t weather_hourly_count = 0;
    float weather_hourly_c[APP_WEATHER_HOURS] = {};
    uint8_t weather_hourly_humidity[APP_WEATHER_HOURS] = {};
    uint8_t weather_hourly_precipitation_probability[APP_WEATHER_HOURS] = {};
    float weather_hourly_precipitation_mm[APP_WEATHER_HOURS] = {};
    float weather_wind_speed_kmh = 0.0f;
    float weather_wind_gust_kmh = 0.0f;
    float weather_surface_pressure_hpa = 0.0f;
    float weather_visibility_km = 0.0f;
    int16_t weather_us_aqi = -1;
    uint16_t weather_wind_direction_deg = 0;
    uint8_t weather_cloud_cover = 0;
    char nas_url[160] = {};
    char nas_username[32] = {};
    char nas_password[64] = {};
    bool camera_enabled = true;
    // 0: 320 x 240; 1: 160 x 120. Capture JPEG in PSRAM, decode and rotate
    // RGB565 for the portrait display.
    uint8_t camera_resolution = 0;
    bool camera_mirror = false;
    bool camera_flip = false;
    bool history_upload_enabled = false;
    char influx_url[160] = {};
    char influx_org[64] = {};
    char influx_bucket[64] = "gogo";
    char influx_token[192] = {};
};

struct BmsData {
    bool valid = false;
    float total_voltage = 0.0f;
    float current = 0.0f;
    float power = 0.0f;
    uint8_t soc = 0;
    uint16_t cell_count = 0;
    float cell_voltage[APP_MAX_CELLS] = {};
    float min_cell = 0.0f;
    float max_cell = 0.0f;
    uint8_t min_cell_index = 0;
    uint8_t max_cell_index = 0;
    float cell_diff_mv = 0.0f;
    float temperature_c[4] = {};
    bool charge_mos = false;
    bool discharge_mos = false;
    uint32_t remaining_capacity_mah = 0;
    uint16_t cycle_count = 0;
    uint32_t fault_code = 0;
};

struct GpsState {
    bool valid = false;
    bool speed_valid = false;
    bool details_valid = false;
    bool has_fix = false;
    float speed_kmh = 0.0f;
    float max_speed_kmh = 0.0f;
    float trip_km = 0.0f;
    float heading_deg = 0.0f;
    float altitude_m = 0.0f;
    uint8_t satellites = 0;
    uint16_t hdop_x10 = 0;
    double latitude = 0.0;
    double longitude = 0.0;
};

struct WeatherState {
    bool online = false;
    bool valid = false;
    bool fetched_online = false;
    float temperature_c = 0.0f;
    float apparent_temperature_c = 0.0f;
    uint8_t humidity = 0;
    uint8_t weather_code = 0;
    float wind_speed_kmh = 0.0f;
    float wind_gust_kmh = 0.0f;
    float surface_pressure_hpa = 0.0f;
    float visibility_km = 0.0f;
    int16_t us_aqi = -1;
    uint16_t wind_direction_deg = 0;
    uint8_t cloud_cover = 0;
    uint32_t updated_epoch = 0;
    uint8_t hourly_count = 0;
    float hourly_temperature_c[APP_WEATHER_HOURS] = {};
    uint8_t hourly_humidity[APP_WEATHER_HOURS] = {};
    uint8_t hourly_precipitation_probability[APP_WEATHER_HOURS] = {};
    float hourly_precipitation_mm[APP_WEATHER_HOURS] = {};
    char district[64] = {};
};

struct NasState {
    bool configured = false;
    bool connected = false;
    bool valid = false;
    float cpu_percent = 0.0f;
    float memory_percent = 0.0f;
    float cpu_temperature_c = 0.0f;
    uint32_t cpu_frequency_mhz = 0;
    uint64_t memory_total_bytes = 0;
    uint64_t memory_available_bytes = 0;
    uint16_t fan_rpm = 0;
    uint32_t lan_rx_bps = 0;
    uint32_t lan_tx_bps = 0;
    float disk_used_percent[APP_NAS_DISK_COUNT] = {};
    bool disk_online[APP_NAS_DISK_COUNT] = {};
    uint64_t disk_total_bytes[APP_NAS_DISK_COUNT] = {};
    uint64_t disk_available_bytes[APP_NAS_DISK_COUNT] = {};
    char disk_name[APP_NAS_DISK_COUNT][16] = {};
};

enum class AppPage : uint8_t {
    CLOCK,
    INSTRUMENT,
    BMS,
    CELLS,
    GPS,
    NAS,
    CAMERA,
    SETTINGS,
    GALLERY,
    BAMBU,
};

struct AppSnapshot {
    Settings settings;
    BmsData bms;
    GpsState gps;
    WeatherState weather;
    NasState nas;
    AppPage page = AppPage::CLOCK;
    bool wifi_connected = false;
    char wifi_ipv4[16] = "0.0.0.0";
    bool wifi_ipv6_ready = false;
    char wifi_ipv6[46] = "::";
    bool ble_connected = false;
    uint32_t bms_revision = 0;
    uint32_t gps_revision = 0;
    uint32_t weather_revision = 0;
    uint32_t nas_revision = 0;
    uint8_t nas_page = 0;
    uint8_t bambu_panel = 0;
    bool launcher_visible = false;
    bool weather_rain_visible = false;
    const char* launcher_app_name = "";
    uint8_t launcher_selected = 0;
    uint8_t launcher_count = 0;
    const char* launcher_app_names[APP_MAX_LAUNCHER_APPS] = {};
    uint8_t launcher_app_ids[APP_MAX_LAUNCHER_APPS] = {};
    uint8_t settings_selected = 0;
    bool settings_editing = false;
};

AppSnapshot app_snapshot_copy();
Settings app_settings_copy();
void app_snapshot_update(const AppSnapshot& snapshot);
void app_settings_request_update(const Settings& settings, bool network_changed = false);
bool app_settings_take_pending(Settings& settings, bool& network_changed);
