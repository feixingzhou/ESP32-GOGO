#include <algorithm>
#include <array>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>

#include "app_shell.h"
#include "app_module.h"
#include "app_storage.h"
#include "app_types.h"
#include "app_ui.h"
#include "bms_ble.h"
#include "bms_history.h"
#include "bms_selection.h"
#include "board_config.h"
#include "board_power.h"
#include "button.h"
#if CONFIG_BOARD_VARIANT_GOGO
#include "camera_app.h"
#endif
#include "display.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gallery.h"
#include "gps.h"
#include "network.h"
#include "nas_monitor.h"
#include "bambu_cloud.h"
#include "weather.h"
#include "web_server.h"

namespace {
constexpr const char* TAG = "app";

enum SettingItem : uint8_t {
    SETTING_AUTO_SLEEP,
    SETTING_SCREEN_SLEEP,
    SETTING_BRIGHTNESS,
    SETTING_DISPLAY_ROTATION,
    SETTING_GPS_RATE,
    SETTING_WIFI_ENABLE,
    SETTING_WIFI_AP,
    SETTING_SLIDESHOW,
    SETTING_SAVE_EXIT,
    SETTING_COUNT,
};

constexpr uint32_t kAutoSleepOptions[] = {0, 60, 180, 300, 600, 1800};
constexpr uint32_t kScreenSleepOptions[] = {0, 10, 30, 60, 120, 300, 600, 1800};
constexpr uint8_t kBrightnessOptions[] = {25, 50, 75, 100};
constexpr uint8_t kGpsRateOptions[] = {1, 2, 5, 10};
constexpr uint16_t kSlideshowOptions[] = {5, 10, 20, 30, 60};
constexpr uint32_t kClockWifiRefreshMs = 30 * 60 * 1000UL;
constexpr uint32_t kClockWifiStartRetryMs = 10000;
constexpr uint32_t kClockWifiMinSessionMs = 15000;
constexpr uint32_t kClockWifiMaxSessionMs = 60000;
constexpr uint32_t kClockWifiHistoryMaxSessionMs = 5 * 60 * 1000UL;

AppSnapshot snapshot;
AppShell app_shell;
uint8_t bms_page;
uint8_t nas_page_index;
uint8_t setting_selected;
bool setting_editing;
bool weather_rain_visible;
uint32_t last_activity_ms;
uint32_t last_render_ms;
uint32_t last_publish_ms;
uint32_t last_rendered_bms_revision;
uint32_t last_rendered_gps_revision;
uint32_t last_rendered_weather_revision;
uint32_t last_rendered_nas_revision;
uint32_t last_rendered_bambu_revision;
uint8_t bambu_panel;
uint32_t ui_status_revision;
uint32_t last_rendered_status_revision;
uint32_t last_render_failure_log_ms;
uint32_t last_bms_health_log_ms;
uint32_t last_weather_location_save_ms;
bool weather_location_save_attempted;
bool wifi_was_connected;
bool button_hold_active;
bool screen_asleep;
bool screen_wake_consumes_input;
bool wifi_session_active;
bool wifi_session_saw_connection;
uint32_t wifi_session_started_ms;
uint32_t wifi_session_fetch_revision;
uint32_t next_clock_wifi_refresh_ms;
uint32_t next_continuous_wifi_retry_ms;
Settings pending_settings;
uint32_t bms_notice_until_ms;

AppPage clock_page();
AppPage bms_page_id();
AppPage settings_page();
AppPage gallery_page();
AppPage nas_page();
esp_err_t start_noop();
esp_err_t start_bms_module();
esp_err_t start_settings_module();
esp_err_t start_gallery_module();
esp_err_t start_nas_module();
void stop_noop(AppStopReason reason);
void stop_bms_module(AppStopReason reason);
void stop_settings_module(AppStopReason reason);
void stop_gallery_module(AppStopReason reason);
void stop_nas_module(AppStopReason reason);
void update_clock_module(uint32_t current_ms);
void update_bms_module(uint32_t current_ms);
void update_settings_module(uint32_t current_ms);
void update_gallery_module(uint32_t current_ms);
void update_nas_module(uint32_t current_ms);
void button_clock_module(button_event_t event);
void button_bms_module(button_event_t event);
void button_settings_module(button_event_t event);
void button_gallery_module(button_event_t event);
void button_nas_module(button_event_t event);
#if CONFIG_BOARD_VARIANT_GOGO
AppPage camera_page();
esp_err_t start_camera_module();
void stop_camera_module(AppStopReason reason);
void update_camera_module(uint32_t current_ms);
void button_camera_module(button_event_t event);
#endif
AppPage bambu_page_id();
esp_err_t start_bambu_module();
void stop_bambu_module(AppStopReason reason);
void update_bambu_module(uint32_t current_ms);
void button_bambu_module(button_event_t event);
bool render_lvgl_module(const AppSnapshot& current_snapshot);
bool render_owned_module(const AppSnapshot& current_snapshot);

constexpr AppModule kAppModules[] = {
    {{AppId::CLOCK, "时钟", false}, clock_page, start_noop, stop_noop,
     update_clock_module, button_clock_module, render_lvgl_module,
     AppNetworkPolicy::CLOCK_REFRESH, false},
    {{AppId::BMS, "仪表", true}, bms_page_id, start_bms_module, stop_bms_module,
     update_bms_module, button_bms_module, render_lvgl_module,
     AppNetworkPolicy::OFFLINE, true},
    {{AppId::SETTINGS, "设置", true}, settings_page, start_settings_module,
     stop_settings_module, update_settings_module, button_settings_module,
     render_lvgl_module, AppNetworkPolicy::OFFLINE, false},
    {{AppId::GALLERY, "相册", true}, gallery_page, start_gallery_module,
     stop_gallery_module, update_gallery_module, button_gallery_module,
     render_owned_module, AppNetworkPolicy::OFFLINE, false},
    {{AppId::NAS, "NAS", true}, nas_page, start_nas_module, stop_nas_module,
     update_nas_module, button_nas_module, render_lvgl_module,
     AppNetworkPolicy::CONTINUOUS, false},
#if CONFIG_BOARD_VARIANT_GOGO
    {{AppId::CAMERA, "相机", true}, camera_page, start_camera_module,
     stop_camera_module, update_camera_module, button_camera_module,
     render_owned_module, AppNetworkPolicy::OFFLINE, false},
#endif
    {{AppId::BAMBU, "拓竹打印机", true}, bambu_page_id, start_bambu_module, stop_bambu_module,
     update_bambu_module, button_bambu_module, render_lvgl_module,
     AppNetworkPolicy::CONTINUOUS, false},
};

template <std::size_t N>
constexpr std::array<AppDescriptor, N> module_descriptors(
    const AppModule (&modules)[N]) {
    std::array<AppDescriptor, N> descriptors = {};
    for (std::size_t index = 0; index < N; ++index) {
        descriptors[index] = modules[index].descriptor;
    }
    return descriptors;
}

constexpr auto kAppDescriptors = module_descriptors(kAppModules);

const AppModule& module_for(AppId id) {
    for (const auto& module : kAppModules) {
        if (module.descriptor.id == id) return module;
    }
    return kAppModules[0];
}

const AppModule& current_module() { return module_for(app_shell.current()); }

uint32_t now_ms() { return esp_timer_get_time() / 1000ULL; }

template <typename T, std::size_t N>
T next_option(T current, const T (&options)[N]) {
    for (std::size_t index = 0; index < N; ++index) {
        if (options[index] == current) return options[(index + 1) % N];
    }
    return options[0];
}

void sync_navigation_snapshot() {
    snapshot.launcher_visible = app_shell.launcher_visible();
    snapshot.launcher_app_name = app_shell.selected().name;
    snapshot.launcher_selected = app_shell.selected_enabled_index();
    snapshot.launcher_count = app_shell.enabled_count();
    for (uint8_t index = 0;
         index < snapshot.launcher_count && index < APP_MAX_LAUNCHER_APPS; ++index) {
        const AppDescriptor& app = app_shell.enabled_at(index);
        snapshot.launcher_app_names[index] = app.name;
        snapshot.launcher_app_ids[index] = static_cast<uint8_t>(app.id);
    }
    snapshot.settings_selected = setting_selected;
    snapshot.settings_editing = setting_editing;
    snapshot.weather_rain_visible = weather_rain_visible;
    snapshot.nas_page = nas_page_index;
    snapshot.bambu_panel = bambu_panel;

    snapshot.page = current_module().page();
}

void publish_snapshot() {
    sync_navigation_snapshot();
    app_snapshot_update(snapshot);
    last_publish_ms = now_ms();
}

void render_current() {
    publish_snapshot();
    if (screen_asleep) return;
    if (app_shell.current() == AppId::BMS && bms_notice_until_ms &&
        static_cast<int32_t>(now_ms() - bms_notice_until_ms) < 0) return;
    const uint32_t printer_revision = bambu_cloud_revision();
    const bool rendered = current_module().render(snapshot);
    if (!rendered) {
        const uint32_t now = now_ms();
        if (now - last_render_failure_log_ms >= 5000) {
            last_render_failure_log_ms = now;
            ESP_LOGW(TAG, "UI render deferred: page=%u bms=%lu drawn=%lu; retry pending",
                     static_cast<unsigned>(snapshot.page),
                     static_cast<unsigned long>(snapshot.bms_revision),
                     static_cast<unsigned long>(last_rendered_bms_revision));
        }
        return;
    }
    last_render_ms = now_ms();
    last_rendered_bms_revision = snapshot.bms_revision;
    last_rendered_gps_revision = snapshot.gps_revision;
    last_rendered_weather_revision = snapshot.weather_revision;
    last_rendered_nas_revision = snapshot.nas_revision;
    last_rendered_bambu_revision = printer_revision;
    last_rendered_status_revision = ui_status_revision;
}

void update_gps_lifecycle() {
    const esp_err_t result = !screen_asleep && current_module().keeps_gps_active
                                 ? gps_start()
                                 : (gps_stop(), ESP_OK);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "update GPS lifecycle: %s", esp_err_to_name(result));
    }
}

NetworkStaPowerSave active_sta_power_save() {
    return current_module().network_policy == AppNetworkPolicy::CONTINUOUS
               ? NetworkStaPowerSave::NONE
               : NetworkStaPowerSave::MIN_MODEM;
}

void sync_web_server() {
    const bool sta_available = wifi_session_active && snapshot.settings.wifi_enabled &&
                               snapshot.settings.wifi_profile_count > 0;
    if (snapshot.settings.wifi_ap_enabled || sta_available) {
        const esp_err_t result = web_server_start();
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "start web server: %s", esp_err_to_name(result));
        }
    } else {
        web_server_stop();
    }
}

void stop_wifi_session() {
    weather_set_network_active(false);
    bms_history_end_upload_window();
    if (!wifi_session_active) return;
    wifi_session_active = false;
    wifi_session_saw_connection = false;
    wifi_was_connected = false;
    const esp_err_t result = network_set_sta_active(
        false, NetworkStaPowerSave::MIN_MODEM);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "stop STA session: %s", esp_err_to_name(result));
    }
    // AP lifetime is user-owned and is intentionally untouched here.
    sync_web_server();
    ++ui_status_revision;
}

void request_clock_wifi_refresh(uint32_t current_ms) {
    if (current_module().network_policy != AppNetworkPolicy::CLOCK_REFRESH ||
        wifi_session_active ||
        !snapshot.settings.wifi_enabled || !nas_monitor_transport_idle() ||
        !bambu_cloud_transport_idle()) return;
    wifi_session_fetch_revision = weather_fetch_revision();
    wifi_session_started_ms = current_ms;
    wifi_session_saw_connection = false;
    wifi_session_active = true;
    bms_history_begin_upload_window();
    const esp_err_t result = network_set_sta_active(
        true, NetworkStaPowerSave::MIN_MODEM);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "start clock Wi-Fi session: %s", esp_err_to_name(result));
        bms_history_end_upload_window();
        wifi_session_active = false;
        next_clock_wifi_refresh_ms = current_ms + kClockWifiStartRetryMs;
        return;
    }
    weather_request_refresh();
    weather_set_network_active(true);
    sync_web_server();
    ESP_LOGI(TAG, "clock Wi-Fi refresh window started");
    ++ui_status_revision;
}

void update_wireless_lifecycle(uint32_t current_ms) {
    const AppNetworkPolicy policy = current_module().network_policy;
    if (policy == AppNetworkPolicy::CONTINUOUS) {
        if (!wifi_session_active && snapshot.settings.wifi_enabled &&
            (!next_continuous_wifi_retry_ms ||
             static_cast<int32_t>(current_ms - next_continuous_wifi_retry_ms) >= 0)) {
            next_continuous_wifi_retry_ms = 0;
            wifi_session_active = true;
            bms_history_begin_upload_window();
            const esp_err_t result = network_set_sta_active(
                true, NetworkStaPowerSave::NONE);
            if (result != ESP_OK) {
                bms_history_end_upload_window();
                wifi_session_active = false;
                next_continuous_wifi_retry_ms = current_ms + 2000;
                ESP_LOGW(TAG, "start app STA session: %s", esp_err_to_name(result));
            }
            sync_web_server();
        }
        const AppId app = app_shell.current();
        // Wait for the previous app to release its transport before allocating
        // another one. The UI continues to run while the network workers stop.
        nas_monitor_set_active(app == AppId::NAS && weather_transport_idle() &&
                               bambu_cloud_transport_idle());
        bambu_cloud_set_active(app == AppId::BAMBU && weather_transport_idle() &&
                               nas_monitor_transport_idle());
        return;
    }
    nas_monitor_set_active(false);
    bambu_cloud_set_active(false);
    if (policy != AppNetworkPolicy::CLOCK_REFRESH) {
        if (wifi_session_active) stop_wifi_session();
        return;
    }
    if (!wifi_session_active &&
        static_cast<int32_t>(current_ms - next_clock_wifi_refresh_ms) >= 0) {
        request_clock_wifi_refresh(current_ms);
        return;
    }
    if (!wifi_session_active) return;
    if (network_sta_connected()) wifi_session_saw_connection = true;
    const bool weather_attempt_finished = wifi_session_saw_connection &&
        weather_fetch_revision() != wifi_session_fetch_revision;
    const bool time_synchronized = network_time_synchronized();
    const bool history_needs_network = bms_history_should_keep_network();
    const uint32_t elapsed = current_ms - wifi_session_started_ms;
    const uint32_t maximum_session = history_needs_network
        ? kClockWifiHistoryMaxSessionMs : kClockWifiMaxSessionMs;
    if ((!history_needs_network && weather_attempt_finished &&
         time_synchronized && elapsed >= kClockWifiMinSessionMs) ||
        elapsed >= maximum_session) {
        stop_wifi_session();
        next_clock_wifi_refresh_ms = current_ms + kClockWifiRefreshMs;
        ESP_LOGI(TAG, "clock Wi-Fi refresh window finished");
    }
}

void persist_runtime_state() {
    const Settings base = app_settings_copy();
    snapshot.settings = base;
    snapshot.weather = weather_state_copy();
    if (snapshot.weather.valid) {
        snapshot.settings.weather_cache_valid = true;
        strlcpy(snapshot.settings.weather_district, snapshot.weather.district,
                sizeof(snapshot.settings.weather_district));
        snapshot.settings.weather_temperature_c = snapshot.weather.temperature_c;
        snapshot.settings.weather_apparent_c = snapshot.weather.apparent_temperature_c;
        snapshot.settings.weather_humidity = snapshot.weather.humidity;
        snapshot.settings.weather_code = snapshot.weather.weather_code;
        snapshot.settings.weather_updated_epoch = snapshot.weather.updated_epoch;
        snapshot.settings.weather_hourly_count = snapshot.weather.hourly_count;
        std::copy_n(snapshot.weather.hourly_temperature_c, APP_WEATHER_HOURS,
                    snapshot.settings.weather_hourly_c);
        std::copy_n(snapshot.weather.hourly_humidity, APP_WEATHER_HOURS,
                    snapshot.settings.weather_hourly_humidity);
        std::copy_n(snapshot.weather.hourly_precipitation_probability, APP_WEATHER_HOURS,
                    snapshot.settings.weather_hourly_precipitation_probability);
        std::copy_n(snapshot.weather.hourly_precipitation_mm, APP_WEATHER_HOURS,
                    snapshot.settings.weather_hourly_precipitation_mm);
        snapshot.settings.weather_wind_speed_kmh = snapshot.weather.wind_speed_kmh;
        snapshot.settings.weather_wind_gust_kmh = snapshot.weather.wind_gust_kmh;
        snapshot.settings.weather_surface_pressure_hpa = snapshot.weather.surface_pressure_hpa;
        snapshot.settings.weather_visibility_km = snapshot.weather.visibility_km;
        snapshot.settings.weather_us_aqi = snapshot.weather.us_aqi;
        snapshot.settings.weather_wind_direction_deg = snapshot.weather.wind_direction_deg;
        snapshot.settings.weather_cloud_cover = snapshot.weather.cloud_cover;
    }
    app_storage_apply_patch(base, snapshot.settings);
}

bool weather_position_moved(const GpsState& gps, const Settings& saved) {
    if (!gps.valid || !gps.has_fix || !std::isfinite(gps.latitude) ||
        !std::isfinite(gps.longitude) || std::fabs(gps.latitude) > 90 ||
        std::fabs(gps.longitude) > 180) return false;
    if (!saved.location_valid) return true;
    constexpr double radians_per_degree = 0.017453292519943295;
    const double lat_delta = gps.latitude - saved.latitude;
    const double lon_delta = std::remainder(gps.longitude - saved.longitude, 360.0) *
                             std::cos(gps.latitude * radians_per_degree);
    return std::hypot(lat_delta, lon_delta) * 111195.0 >= 1000.0;
}

[[gnu::noinline]] void save_weather_position(uint32_t now) {
    if (weather_location_save_attempted && now - last_weather_location_save_ms < 60000) return;
    weather_location_save_attempted = true;
    last_weather_location_save_ms = now;
    const Settings base = app_settings_copy();
    if (!weather_position_moved(snapshot.gps, base)) return;
    snapshot.settings = base;
    snapshot.settings.location_valid = true;
    snapshot.settings.latitude = snapshot.gps.latitude;
    snapshot.settings.longitude = snapshot.gps.longitude;
    snapshot.settings.district[0] = 0;
    snapshot.settings.weather_cache_valid = false;
    if (app_storage_apply_patch(base, snapshot.settings) != ESP_OK) {
        snapshot.settings = base;
        ESP_LOGW(TAG, "Could not save GPS weather location");
        return;
    }
    weather_set_location(true, snapshot.settings.latitude, snapshot.settings.longitude, "");
    next_clock_wifi_refresh_ms = now;
}

[[gnu::noinline]] void save_weather_district() {
    const Settings base = app_settings_copy();
    if (!base.location_valid) return;
    char district[64]{};
    if (!weather_gps_district(base.latitude, base.longitude, district) ||
        std::strcmp(base.district, district) == 0) return;
    snapshot.settings = base;
    strlcpy(snapshot.settings.district, district, sizeof(snapshot.settings.district));
    if (app_storage_apply_patch(base, snapshot.settings) != ESP_OK) {
        snapshot.settings = base;
        ESP_LOGW(TAG, "Could not save weather district");
    }
}

AppPage clock_page() { return AppPage::CLOCK; }

AppPage bms_page_id() {
    constexpr AppPage pages[] = {
        AppPage::INSTRUMENT, AppPage::BMS, AppPage::CELLS, AppPage::GPS,
    };
    return pages[bms_page % std::size(pages)];
}

AppPage settings_page() { return AppPage::SETTINGS; }
AppPage gallery_page() { return AppPage::GALLERY; }
AppPage nas_page() { return AppPage::NAS; }

esp_err_t start_noop() { return ESP_OK; }
void stop_noop(AppStopReason) {}

esp_err_t start_bms_module() {
    bms_notice_until_ms = 0;
    stop_wifi_session();
    bms_page = 0;
    const uint8_t selected = snapshot.settings.bms_selected;
    bms_ble_set_target(snapshot.settings.bms_names[selected], snapshot.settings.bms_addresses[selected],
                       bms_excluded_mac(snapshot.settings));
    bms_ble_start();
    return ESP_OK;
}

void stop_bms_module(AppStopReason) {
    bms_ble_stop();
    gps_stop();
}

esp_err_t start_settings_module() {
    stop_wifi_session();
    setting_selected = 0;
    setting_editing = false;
    return ESP_OK;
}

void stop_settings_module(AppStopReason reason) {
    // Individual setting changes are already persisted atomically.
}

esp_err_t start_gallery_module() {
    stop_wifi_session();
    return gallery_enter(snapshot.settings.slideshow_sec);
}

void stop_gallery_module(AppStopReason) { gallery_exit(); }

esp_err_t start_nas_module() {
    nas_page_index = 0;
    return ESP_OK;
}

void stop_nas_module(AppStopReason) {
    nas_monitor_set_active(false);
    bms_history_end_upload_window();
    // The AP is user-owned. Leave the STA association intact and let the
    // clock module decide when its next bounded refresh window begins.
    wifi_session_active = false;
    wifi_session_saw_connection = false;
    wifi_was_connected = false;
}


#if CONFIG_BOARD_VARIANT_GOGO
AppPage camera_page() { return AppPage::CAMERA; }

esp_err_t start_camera_module() {
    stop_wifi_session();
    const esp_err_t result = camera_app_start(snapshot.settings);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "start camera: %s", esp_err_to_name(result));
        app_ui_show_message("相机不可用", "请检查相机模块与网页设置");
    }
    return result;
}

void stop_camera_module(AppStopReason) { camera_app_stop(); }
#endif

AppPage bambu_page_id() { return AppPage::BAMBU; }

esp_err_t start_bambu_module() {
    bambu_panel = 0;
    return ESP_OK;
}

void stop_bambu_module(AppStopReason) {
    bambu_cloud_set_active(false);
    bms_history_end_upload_window();
    wifi_session_active = false;
    wifi_session_saw_connection = false;
    wifi_was_connected = false;
}

bool render_lvgl_module(const AppSnapshot& current_snapshot) {
    return app_ui_render(current_snapshot);
}

bool render_owned_module(const AppSnapshot&) {
    // The gallery worker draws directly to the panel while it is active.
    return true;
}

void go_home() {
    const AppModule& previous = current_module();
    app_shell.go_home();
    previous.stop(AppStopReason::NAVIGATION);
    update_gps_lifecycle();
    next_clock_wifi_refresh_ms = now_ms();
    setting_editing = false;
    render_current();
}

void enter_selected_app() {
    if (!app_shell.launcher_visible()) {
        app_shell.show_or_select_next(now_ms());
        render_current();
        return;
    }
    const AppModule& module = module_for(app_shell.selected().id);
    weather_set_network_active(false);
    const esp_err_t result = module.start();
    if (result != ESP_OK) {
        weather_set_network_active(wifi_session_active && snapshot.settings.wifi_enabled);
        return;
    }
    app_shell.enter(module.descriptor.id);
    update_gps_lifecycle();
    render_current();
}

void apply_network_settings() {
    const esp_err_t result = network_apply(snapshot.settings);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "apply network settings: %s", esp_err_to_name(result));
        return;
    }
    const esp_err_t sta_result = network_set_sta_active(
        wifi_session_active, active_sta_power_save());
    if (sta_result != ESP_OK) {
        ESP_LOGW(TAG, "apply STA runtime policy: %s", esp_err_to_name(sta_result));
    }
    sync_web_server();
    ESP_LOGI(TAG, "network settings applied: main stack minimum=%u bytes; internal free=%u largest=%u",
        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

lv_display_rotation_t panel_rotation(DisplayOrientation orientation) {
    switch (orientation) {
        case DisplayOrientation::LANDSCAPE: return LV_DISPLAY_ROTATION_90;
        case DisplayOrientation::PORTRAIT_REVERSED: return LV_DISPLAY_ROTATION_180;
        case DisplayOrientation::LANDSCAPE_REVERSED: return LV_DISPLAY_ROTATION_270;
        default: return LV_DISPLAY_ROTATION_0;
    }
}

void apply_display_orientation() {
#if CONFIG_BOARD_VARIANT_GOGO
    // The camera owns the panel until its preview worker stops.
    if (snapshot.page == AppPage::CAMERA) return;
#endif
    const lv_display_rotation_t rotation = panel_rotation(snapshot.settings.display_orientation);
    if (rotation == display_get_rotation()) return;
    static uint32_t last_failure;
    const uint32_t current_ms = now_ms();
    if (last_failure && current_ms - last_failure < 300) return;
    const esp_err_t result = display_set_rotation(rotation);
    if (result != ESP_OK) {
        last_failure = current_ms;
        ESP_LOGW(TAG, "display orientation: %s", esp_err_to_name(result));
        return;
    }
    last_failure = 0;
    ++ui_status_revision;
    if (snapshot.page == AppPage::GALLERY) gallery_relayout();
}

void modify_selected_setting() {
    const Settings base = app_settings_copy();
    snapshot.settings = base;
    switch (setting_selected) {
        case SETTING_AUTO_SLEEP:
            snapshot.settings.sleep_sec = next_option(snapshot.settings.sleep_sec,
                                                       kAutoSleepOptions);
            break;
        case SETTING_SCREEN_SLEEP:
            snapshot.settings.screen_sleep_sec = next_option(
                snapshot.settings.screen_sleep_sec, kScreenSleepOptions);
            break;
        case SETTING_BRIGHTNESS:
            snapshot.settings.brightness = next_option(snapshot.settings.brightness,
                                                        kBrightnessOptions);
            display_set_brightness(snapshot.settings.brightness);
            break;
        case SETTING_DISPLAY_ROTATION:
            snapshot.settings.display_orientation = static_cast<DisplayOrientation>(
                (static_cast<uint8_t>(snapshot.settings.display_orientation) + 1) % 4);
            break;
        case SETTING_GPS_RATE:
            snapshot.settings.gps_update_hz = next_option(snapshot.settings.gps_update_hz,
                                                          kGpsRateOptions);
            gps_set_update_rate(snapshot.settings.gps_update_hz);
            break;
        case SETTING_WIFI_ENABLE:
            snapshot.settings.wifi_enabled = !snapshot.settings.wifi_enabled;
            break;
        case SETTING_WIFI_AP:
            snapshot.settings.wifi_ap_enabled = !snapshot.settings.wifi_ap_enabled;
            break;
        case SETTING_SLIDESHOW:
            snapshot.settings.slideshow_sec = next_option(snapshot.settings.slideshow_sec,
                                                           kSlideshowOptions);
            break;
        case SETTING_SAVE_EXIT:
        case SETTING_COUNT:
            break;
    }
    const bool network_changed = base.wifi_enabled != snapshot.settings.wifi_enabled ||
                                 base.wifi_ap_enabled != snapshot.settings.wifi_ap_enabled;
    if (app_storage_apply_patch(base, snapshot.settings, network_changed) != ESP_OK) {
        snapshot.settings = base;
        ESP_LOGW(TAG, "setting save failed");
    } else if (base.display_orientation != snapshot.settings.display_orientation) {
        apply_display_orientation();
    }
}

void save_and_exit_settings() {
    setting_editing = false;
    go_home();
}

void enter_sleep() {
    const AppModule& sleeping_module = current_module();
    sleeping_module.stop(AppStopReason::SLEEP);
    app_ui_show_message("正在休眠", "松开按键后进入低功耗模式");
    if (board_power_wait_for_button_release(2000) != ESP_OK) {
        ESP_LOGW(TAG, "sleep cancelled because wake input is still active");
        const esp_err_t restart_result = sleeping_module.start();
        if (restart_result != ESP_OK) {
            ESP_LOGW(TAG, "resume app after cancelled sleep: %s",
                     esp_err_to_name(restart_result));
            app_shell.go_home();
        }
        update_gps_lifecycle();
        render_current();
        last_activity_ms = now_ms();
        return;
    }
    persist_runtime_state();
    web_server_stop();
    weather_stop();
    bms_ble_stop();
    gps_stop();
    if (!bms_history_flush(2000)) {
        ESP_LOGW(TAG, "BMS history flush timed out before sleep");
    }
    network_stop();
    display_prepare_deep_sleep();
    ESP_ERROR_CHECK(board_power_prepare_deep_sleep());
    board_power_enter_deep_sleep();
}

void wake_screen(uint32_t current_ms) {
    if (!screen_asleep) return;
    const esp_err_t result = display_wake();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "wake screen: %s", esp_err_to_name(result));
        return;
    }
    screen_asleep = false;
    last_activity_ms = current_ms;
    ++ui_status_revision;
    if (app_shell.current() != AppId::GALLERY) {
        display_resume_ui();
        render_current();
    }
    update_gps_lifecycle();
}

void sleep_screen() {
    const esp_err_t result = display_sleep();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "sleep screen: %s", esp_err_to_name(result));
        return;
    }
    screen_asleep = true;
    update_gps_lifecycle();
}

void handle_button(button_event_t event) {
    last_activity_ms = now_ms();
    if (screen_wake_consumes_input) {
        screen_wake_consumes_input = false;
        return;
    }
    if (event == BUTTON_EVENT_VERY_LONG) {
        enter_sleep();
        return;
    }

    current_module().button(event);
}

void button_clock_module(button_event_t event) {
    // Foreground clock interaction requests fresh time/weather rather than
    // waiting for the normal 30-minute cadence.
    request_clock_wifi_refresh(now_ms());
    if (event == BUTTON_EVENT_SHORT) {
        app_shell.show_or_select_next(now_ms());
        render_current();
    } else if (event == BUTTON_EVENT_LONG) {
        if (app_shell.launcher_visible()) enter_selected_app();
        else if (!weather_rain_visible) {
            // The rain view is a child page of the home clock/weather app:
            // hold enters it; double-click below exits it, like other apps.
            weather_rain_visible = true;
            render_current();
        }
    } else if (event == BUTTON_EVENT_DOUBLE) {
        if (weather_rain_visible) weather_rain_visible = false;
        else app_shell.hide_launcher();
        render_current();
    }
}

void button_bms_module(button_event_t event) {
    bms_notice_until_ms = 0;
    if (event == BUTTON_EVENT_SHORT) {
        bms_page = (bms_page + 1) % 4;
        render_current();
    } else if (event == BUTTON_EVENT_DOUBLE) {
        go_home();
    } else if (event == BUTTON_EVENT_LONG) {
        const Settings base = app_settings_copy();
        uint8_t peer[6] = {};
        const uint8_t current = base.bms_selected;
        const bool peer_matches_settings = current == snapshot.settings.bms_selected &&
            !std::strcmp(base.bms_names[current], snapshot.settings.bms_names[current]) &&
            !std::strcmp(base.bms_addresses[current], snapshot.settings.bms_addresses[current]);
        const bool have_peer = peer_matches_settings && bms_ble_connected() &&
            bms_ble_has_device_info() && bms_ble_peer_address_copy(peer);
        snapshot.settings = base;
        const BmsSwitchResult result = prepare_bms_switch(snapshot.settings, have_peer ? peer : nullptr);
        if (result != BmsSwitchResult::READY) {
            bms_notice_until_ms = now_ms() + 2000;
            ++ui_status_revision;
            app_ui_show_message("BMS", result == BmsSwitchResult::SAME_DEVICE ?
                "BMS 重复 请修改配置" : "等待当前 BMS 连接");
            return;
        }
        const uint8_t selected = snapshot.settings.bms_selected;
        if (app_storage_apply_patch(base, snapshot.settings) != ESP_OK) {
            snapshot.settings = base;
            bms_notice_until_ms = now_ms() + 2000;
            ++ui_status_revision;
            app_ui_show_message("BMS", "配置保存失败");
            return;
        }
        bms_ble_set_target(snapshot.settings.bms_names[selected], snapshot.settings.bms_addresses[selected],
                           bms_excluded_mac(snapshot.settings));
        ESP_LOGI(TAG, "switch BMS %u -> %u (%s)", current + 1, selected + 1,
                 snapshot.settings.bms_addresses[selected][0] ? "bound device" : "discover other device");
        snapshot.bms = {};
        snapshot.ble_connected = false;
        ++ui_status_revision;
        render_current();
    }
}

void button_settings_module(button_event_t event) {
    if (event == BUTTON_EVENT_SHORT) {
        if (setting_editing) modify_selected_setting();
        else setting_selected = (setting_selected + 1) % SETTING_COUNT;
        render_current();
    } else if (event == BUTTON_EVENT_LONG) {
        if (setting_editing) setting_editing = false;
        else if (setting_selected == SETTING_SAVE_EXIT) {
            save_and_exit_settings();
            return;
        } else setting_editing = true;
        render_current();
    } else if (event == BUTTON_EVENT_DOUBLE) {
        save_and_exit_settings();
    }
}

void button_gallery_module(button_event_t event) {
    if (event == BUTTON_EVENT_SHORT) gallery_next();
    else if (event == BUTTON_EVENT_LONG) gallery_rescan();
    else if (event == BUTTON_EVENT_DOUBLE) go_home();
}

void button_nas_module(button_event_t event) {
    if (event == BUTTON_EVENT_SHORT) {
        nas_page_index = (nas_page_index + 1) % 3;
        render_current();
    } else if (event == BUTTON_EVENT_DOUBLE) {
        go_home();
    }
}


#if CONFIG_BOARD_VARIANT_GOGO
void button_camera_module(button_event_t event) {
    if (event == BUTTON_EVENT_DOUBLE) go_home();
}
#endif

void button_bambu_module(button_event_t event) {
    if (event == BUTTON_EVENT_SHORT) {
        bambu_panel ^= 1;
        render_current();
    } else if (event == BUTTON_EVENT_LONG) {
        bambu_cloud_refresh();
    } else if (event == BUTTON_EVENT_DOUBLE) {
        go_home();
    }
}

void render_or_publish(uint32_t current_ms, bool refresh_due) {
    if (refresh_due && !screen_asleep) render_current();
    else if (current_ms - last_publish_ms >= 250) publish_snapshot();
}

void update_clock_module(uint32_t current_ms) {
    if (app_shell.update(current_ms)) {
        render_current();
        return;
    }
    const bool refresh_due = last_rendered_status_revision != ui_status_revision ||
                             last_rendered_weather_revision != snapshot.weather_revision ||
                             current_ms - last_render_ms >= 1000;
    render_or_publish(current_ms, refresh_due);
}

void update_bms_module(uint32_t current_ms) {
    if (current_ms - last_bms_health_log_ms >= 30000) {
        last_bms_health_log_ms = current_ms;
        const auto health = bms_ble_diagnostics();
        ESP_LOGI(TAG, "BMS health: link=%d host_age=%ld rx_age=%ld status_age=%ld ms "
                 "rx=%lu frames=%lu bad_crc=%lu recoveries=%lu bms=%lu drawn=%lu gps=%lu page=%u",
                 snapshot.ble_connected, static_cast<long>(health.control_age_ms),
                 static_cast<long>(health.notification_age_ms), static_cast<long>(health.status_age_ms),
                 static_cast<unsigned long>(health.notifications), static_cast<unsigned long>(health.status_frames),
                 static_cast<unsigned long>(health.checksum_errors), static_cast<unsigned long>(health.recoveries),
                 static_cast<unsigned long>(snapshot.bms_revision), static_cast<unsigned long>(last_rendered_bms_revision),
                 static_cast<unsigned long>(snapshot.gps_revision), static_cast<unsigned>(snapshot.page));
    }
    const bool status_changed = last_rendered_status_revision != ui_status_revision;
    const bool bms_changed = last_rendered_bms_revision != snapshot.bms_revision;
    const bool gps_changed = last_rendered_gps_revision != snapshot.gps_revision;
    const uint32_t gps_frame_ms = std::max<uint32_t>(
        100, 1000U / std::max<uint8_t>(snapshot.settings.gps_update_hz, 1));
    bool refresh_due = false;
    const AppPage page = bms_page_id();
    if (page == AppPage::INSTRUMENT) {
        refresh_due = status_changed || bms_changed ||
                      (gps_changed && current_ms - last_render_ms >= gps_frame_ms);
    } else if (page == AppPage::GPS) {
        refresh_due = status_changed ||
                      (gps_changed && current_ms - last_render_ms >= gps_frame_ms);
    } else {
        refresh_due = status_changed || bms_changed;
    }
    render_or_publish(current_ms, refresh_due);
}

void update_settings_module(uint32_t current_ms) {
    render_or_publish(current_ms,
                      last_rendered_status_revision != ui_status_revision);
}

void update_gallery_module(uint32_t current_ms) {
    if (!screen_asleep) gallery_update(current_ms);
    if (current_ms - last_publish_ms >= 250) publish_snapshot();
}

void update_nas_module(uint32_t current_ms) {
    // The collector emits a frame every second. Keep the page cadence
    // independent of rounded-value changes so it never appears stalled.
    const bool refresh_due = last_rendered_status_revision != ui_status_revision ||
                             last_rendered_nas_revision != snapshot.nas_revision ||
                             current_ms - last_render_ms >= 1000;
    render_or_publish(current_ms, refresh_due);
}

#if CONFIG_BOARD_VARIANT_GOGO
void update_camera_module(uint32_t current_ms) {
    if (current_ms - last_publish_ms >= 250) publish_snapshot();
}
#endif

void update_bambu_module(uint32_t current_ms) {
    render_or_publish(current_ms, last_rendered_status_revision != ui_status_revision ||
                                  last_rendered_bambu_revision != bambu_cloud_revision());
}

// Keep the Settings copy off app_main's permanent frame: button callbacks and
// NVS writes share its 8 KiB task stack. Do not inline this uncommon save path.
[[gnu::noinline]] void persist_last_wifi_profile(uint8_t index) {
    const Settings base = app_settings_copy();
    if (index >= base.wifi_profile_count || index == base.wifi_last_success_index) return;
    snapshot.settings = base;
    snapshot.settings.wifi_last_success_index = index;
    const esp_err_t result = app_storage_apply_patch(base, snapshot.settings);
    if (result != ESP_OK) {
        snapshot.settings = base;
        ESP_LOGW(TAG, "save last Wi-Fi profile: %s", esp_err_to_name(result));
    }
}
}

extern "C" void app_main() {
    setenv("TZ", "CST-8", 1);
    tzset();
    // Keep the serial console useful on a daily basis. Driver-level Wi-Fi,
    // certificate and routine weather messages are noisy but add no value once
    // the system is configured; component warnings/errors remain visible.
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("esp_netif_handlers", ESP_LOG_WARN);
    esp_log_level_set("esp_netif_lwip", ESP_LOG_WARN);
    esp_log_level_set("esp-x509-crt-bundle", ESP_LOG_WARN);
    esp_log_level_set("weather", ESP_LOG_WARN);
    const board_boot_info_t boot = board_power_init();
    ESP_LOGI(TAG, "native ESP-IDF boot; wake causes=0x%" PRIx32, boot.wakeup_causes);

    ESP_ERROR_CHECK(app_storage_init());
    ESP_ERROR_CHECK(app_storage_load(snapshot.settings));
    app_snapshot_update(snapshot);
    ESP_ERROR_CHECK(display_init());
    ESP_ERROR_CHECK(display_set_rotation(panel_rotation(snapshot.settings.display_orientation)));
    ESP_ERROR_CHECK(app_ui_init());
    ESP_ERROR_CHECK(display_set_brightness(snapshot.settings.brightness));
#if CONFIG_BOARD_VARIANT_GOGO
    ESP_ERROR_CHECK(camera_app_init(snapshot.settings));
#endif
    ESP_ERROR_CHECK(button_init());
    ESP_ERROR_CHECK(gps_init(snapshot.settings.gps_update_hz));
    ESP_ERROR_CHECK(bms_ble_init(snapshot.settings.bms_name));
    esp_err_t result = network_init(snapshot.settings);
    if (result != ESP_OK) ESP_LOGW(TAG, "network init: %s", esp_err_to_name(result));
    else apply_network_settings();
    ESP_ERROR_CHECK(bms_history_init(snapshot.settings));
    bms_ble_set_sample_sink([](const BmsData& data, const uint8_t address[6],
                               uint64_t timestamp_us, uint64_t monotonic_us) {
        bms_history_record(data, address, timestamp_us, monotonic_us);
    });
    ESP_ERROR_CHECK(weather_init(snapshot.settings));
    ESP_ERROR_CHECK(nas_monitor_init(snapshot.settings));
    const auto bambu_result = bambu_cloud_init();
    if (bambu_result != ESP_OK) ESP_LOGW(TAG, "Bambu Cloud: %s", esp_err_to_name(bambu_result));

    app_shell.begin(kAppDescriptors.data(), kAppDescriptors.size());
    last_activity_ms = now_ms();
    render_current();
    update_gps_lifecycle();
    next_clock_wifi_refresh_ms = now_ms();

    for (;;) {
        const bool button_pressed = button_is_pressed();
        if (screen_asleep && button_pressed) {
            wake_screen(now_ms());
            screen_wake_consumes_input = true;
        }
        if (!screen_asleep && button_pressed != button_hold_active &&
            app_ui_set_button_hold(button_pressed, button_pressed_ms(),
                                   BOARD_BUTTON_LONG_MS, BOARD_BUTTON_VERY_LONG_MS)) {
            button_hold_active = button_pressed;
        }
        button_event_t button_event;
        if (button_get_event(&button_event, 20)) handle_button(button_event);
        const uint32_t current_ms = now_ms();

        bool network_settings_changed = false;
        if (app_settings_take_pending(pending_settings, network_settings_changed)) {
            snapshot.settings = pending_settings;
            const uint8_t selected = snapshot.settings.bms_selected;
            bms_ble_set_target(snapshot.settings.bms_names[selected], snapshot.settings.bms_addresses[selected],
                               bms_excluded_mac(snapshot.settings));
            nas_monitor_set_settings(snapshot.settings);
#if CONFIG_BOARD_VARIANT_GOGO
            camera_app_set_settings(snapshot.settings);
#endif
            display_set_brightness(snapshot.settings.brightness);

            gps_set_update_rate(snapshot.settings.gps_update_hz);
            weather_set_location(snapshot.settings.location_valid,
                                 snapshot.settings.latitude, snapshot.settings.longitude,
                                 snapshot.settings.district);
            bms_history_set_settings(snapshot.settings);
            if (network_settings_changed) apply_network_settings();
            ++ui_status_revision;
        }

        if (!screen_asleep) apply_display_orientation();
        const uint32_t gps_revision = gps_state_revision();
        const bool gps_changed = gps_revision != snapshot.gps_revision;
        if (gps_changed) {
            snapshot.gps = gps_state_copy();
            snapshot.gps_revision = gps_revision;
        }
        const uint32_t weather_revision = weather_state_revision();
        if (weather_revision != snapshot.weather_revision) {
            snapshot.weather = weather_state_copy();
            snapshot.weather_revision = weather_revision;
            if (snapshot.weather.district[0] &&
                std::strcmp(snapshot.weather.district, snapshot.settings.district) != 0)
                save_weather_district();
        }
        const uint32_t nas_revision = nas_monitor_state_revision();
        if (nas_revision != snapshot.nas_revision) {
            snapshot.nas = nas_monitor_state_copy();
            snapshot.nas_revision = nas_revision;
        }
        const bool next_wifi_connected = network_sta_connected();
        const bool next_ipv6_ready = network_sta_ipv6_ready();
        const bool next_ble_connected = bms_ble_connected();
        const char* next_ipv4 = network_sta_ip();
        const char* next_ipv6 = network_sta_ipv6();
        if (snapshot.wifi_connected != next_wifi_connected ||
            snapshot.wifi_ipv6_ready != next_ipv6_ready ||
            snapshot.ble_connected != next_ble_connected ||
            std::strncmp(snapshot.wifi_ipv4, next_ipv4, sizeof(snapshot.wifi_ipv4)) != 0 ||
            std::strncmp(snapshot.wifi_ipv6, next_ipv6, sizeof(snapshot.wifi_ipv6)) != 0) {
            ++ui_status_revision;
        }
        snapshot.wifi_connected = next_wifi_connected;
        std::snprintf(snapshot.wifi_ipv4, sizeof(snapshot.wifi_ipv4), "%s", next_ipv4);
        snapshot.wifi_ipv6_ready = next_ipv6_ready;
        std::snprintf(snapshot.wifi_ipv6, sizeof(snapshot.wifi_ipv6), "%s", next_ipv6);
        const uint8_t last_success_profile = network_last_success_profile();
        if (snapshot.settings.wifi_profile_count > 0 &&
            last_success_profile < snapshot.settings.wifi_profile_count &&
            snapshot.settings.wifi_last_success_index != last_success_profile) {
            persist_last_wifi_profile(last_success_profile);
        }
        if (snapshot.wifi_connected && !wifi_was_connected &&
            current_module().network_policy == AppNetworkPolicy::CLOCK_REFRESH)
            weather_request_refresh();
        wifi_was_connected = snapshot.wifi_connected;
        snapshot.ble_connected = next_ble_connected;
        const uint32_t bms_revision = bms_ble_data_revision();
        if (bms_revision != snapshot.bms_revision) {
            bms_ble_data_copy(snapshot.bms, &snapshot.bms_revision);
        }

        if (gps_changed && weather_position_moved(snapshot.gps, snapshot.settings))
            save_weather_position(current_ms);

        update_wireless_lifecycle(current_ms);
        current_module().update(current_ms);

        if (!screen_asleep && snapshot.settings.screen_sleep_sec &&
#if CONFIG_BOARD_VARIANT_GOGO
            snapshot.page != AppPage::CAMERA &&
#endif
            current_ms - last_activity_ms >=
                snapshot.settings.screen_sleep_sec * 1000ULL) {
            sleep_screen();
        }

        if (snapshot.settings.sleep_sec &&
            current_ms - last_activity_ms >= snapshot.settings.sleep_sec * 1000ULL) {
            enter_sleep();
        }
    }
}
