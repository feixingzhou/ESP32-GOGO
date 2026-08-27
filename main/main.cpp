#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>

#include "app_shell.h"
#include "app_storage.h"
#include "app_types.h"
#include "app_ui.h"
#include "bms_ble.h"
#include "board_config.h"
#include "board_power.h"
#include "button.h"
#include "camera_app.h"
#include "display.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gallery.h"
#include "gps.h"
#include "network.h"
#include "nas_monitor.h"
#include "weather.h"
#include "web_server.h"

namespace {
constexpr const char* TAG = "app";

enum SettingItem : uint8_t {
    SETTING_AUTO_SLEEP,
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
constexpr uint8_t kBrightnessOptions[] = {25, 50, 75, 100};
constexpr uint8_t kGpsRateOptions[] = {1, 2, 5, 10};
constexpr uint16_t kSlideshowOptions[] = {5, 10, 20, 30, 60};
constexpr uint32_t kClockWifiRefreshMs = 30 * 60 * 1000UL;
constexpr uint32_t kClockWifiMinSessionMs = 15000;
constexpr uint32_t kClockWifiMaxSessionMs = 60000;

AppSnapshot snapshot;
AppShell app_shell;
uint8_t bms_page;
uint8_t setting_selected;
bool setting_editing;
uint32_t last_activity_ms;
uint32_t last_render_ms;
uint32_t last_publish_ms;
uint32_t last_rendered_bms_revision;
uint32_t last_rendered_gps_revision;
uint32_t last_rendered_weather_revision;
uint32_t last_rendered_nas_revision;
uint32_t ui_status_revision;
uint32_t last_rendered_status_revision;
uint32_t last_bms_request_ms;
bool boot_location_acquired;
bool bms_info_request_sent;
bool bms_status_request_sent;
bool wifi_was_connected;
bool button_hold_active;
bool wifi_session_active;
bool wifi_session_saw_connection;
uint32_t wifi_session_started_ms;
uint32_t wifi_session_fetch_revision;
uint32_t next_clock_wifi_refresh_ms;

uint32_t now_ms() { return esp_timer_get_time() / 1000ULL; }

template <typename T, std::size_t N>
T next_option(T current, const T (&options)[N]) {
    for (std::size_t index = 0; index < N; ++index) {
        if (options[index] == current) return options[(index + 1) % N];
    }
    return options[0];
}

bool bms_app_active() { return app_shell.current() == AppId::BMS; }

void sync_navigation_snapshot() {
    snapshot.launcher_visible = app_shell.launcher_visible();
    snapshot.launcher_app_name = app_shell.selected().name;
    snapshot.launcher_selected = app_shell.selected_enabled_index();
    snapshot.launcher_count = app_shell.enabled_count();
    snapshot.settings_selected = setting_selected;
    snapshot.settings_editing = setting_editing;

    switch (app_shell.current()) {
        case AppId::CLOCK:
            snapshot.page = AppPage::CLOCK;
            break;
        case AppId::BMS: {
            constexpr AppPage pages[] = {
                AppPage::INSTRUMENT, AppPage::BMS, AppPage::CELLS, AppPage::GPS,
            };
            snapshot.page = pages[bms_page % std::size(pages)];
            break;
        }
        case AppId::SETTINGS:
            snapshot.page = AppPage::SETTINGS;
            break;
        case AppId::GALLERY:
            snapshot.page = AppPage::GALLERY;
            break;
        case AppId::NAS:
            snapshot.page = AppPage::NAS;
            break;
        case AppId::CAMERA:
            snapshot.page = AppPage::CAMERA;
            break;
    }
}

void publish_snapshot() {
    sync_navigation_snapshot();
    app_snapshot_update(snapshot);
    last_publish_ms = now_ms();
}

void render_current() {
    publish_snapshot();
    const bool rendered = app_shell.current() == AppId::GALLERY ||
                          app_shell.current() == AppId::CAMERA || app_ui_render(snapshot);
    if (!rendered) return;
    last_render_ms = now_ms();
    last_rendered_bms_revision = snapshot.bms_revision;
    last_rendered_gps_revision = snapshot.gps_revision;
    last_rendered_weather_revision = snapshot.weather_revision;
    last_rendered_nas_revision = snapshot.nas_revision;
    last_rendered_status_revision = ui_status_revision;
}

void update_gps_lifecycle() {
    const esp_err_t result = bms_app_active() ? gps_start() : (gps_stop(), ESP_OK);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "update GPS lifecycle: %s", esp_err_to_name(result));
    }
}

NetworkStaPowerSave active_sta_power_save() {
    return app_shell.current() == AppId::NAS ? NetworkStaPowerSave::NONE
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
    if (app_shell.current() != AppId::CLOCK || wifi_session_active ||
        !snapshot.settings.wifi_enabled) return;
    wifi_session_fetch_revision = weather_fetch_revision();
    wifi_session_started_ms = current_ms;
    wifi_session_saw_connection = false;
    wifi_session_active = true;
    weather_request_refresh();
    const esp_err_t result = network_set_sta_active(
        true, NetworkStaPowerSave::MIN_MODEM);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "start clock Wi-Fi session: %s", esp_err_to_name(result));
        wifi_session_active = false;
        next_clock_wifi_refresh_ms = current_ms + kClockWifiRefreshMs;
        return;
    }
    sync_web_server();
    ESP_LOGI(TAG, "clock Wi-Fi refresh window started");
    ++ui_status_revision;
}

void update_wireless_lifecycle(uint32_t current_ms) {
    if (app_shell.current() == AppId::NAS) {
        if (!wifi_session_active && snapshot.settings.wifi_enabled) {
            wifi_session_active = true;
            const esp_err_t result = network_set_sta_active(
                true, NetworkStaPowerSave::NONE);
            if (result != ESP_OK) {
                wifi_session_active = false;
                ESP_LOGW(TAG, "start NAS STA session: %s", esp_err_to_name(result));
            }
            sync_web_server();
        }
        nas_monitor_set_active(true);
        return;
    }
    nas_monitor_set_active(false);
    if (app_shell.current() != AppId::CLOCK) {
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
    const uint32_t elapsed = current_ms - wifi_session_started_ms;
    if ((weather_attempt_finished && time_synchronized &&
         elapsed >= kClockWifiMinSessionMs) ||
        elapsed >= kClockWifiMaxSessionMs) {
        stop_wifi_session();
        next_clock_wifi_refresh_ms = current_ms + kClockWifiRefreshMs;
        ESP_LOGI(TAG, "clock Wi-Fi refresh window finished");
    }
}

void persist_runtime_state() {
    snapshot.settings.location_valid = snapshot.gps.has_fix;
    if (snapshot.gps.has_fix) {
        snapshot.settings.latitude = snapshot.gps.latitude;
        snapshot.settings.longitude = snapshot.gps.longitude;
    }
    if (snapshot.weather.valid) {
        snapshot.settings.weather_cache_valid = true;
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
        snapshot.settings.weather_wind_speed_kmh = snapshot.weather.wind_speed_kmh;
        snapshot.settings.weather_wind_gust_kmh = snapshot.weather.wind_gust_kmh;
        snapshot.settings.weather_surface_pressure_hpa = snapshot.weather.surface_pressure_hpa;
        snapshot.settings.weather_visibility_km = snapshot.weather.visibility_km;
        snapshot.settings.weather_wind_direction_deg = snapshot.weather.wind_direction_deg;
        snapshot.settings.weather_cloud_cover = snapshot.weather.cloud_cover;
    }
    app_storage_save(snapshot.settings);
}

void stop_bms_app() {
    bms_ble_stop();
    bms_info_request_sent = false;
    bms_status_request_sent = false;
    update_gps_lifecycle();
}

void go_home() {
    const AppId previous = app_shell.current();
    if (previous == AppId::GALLERY) gallery_exit();
    if (previous == AppId::CAMERA) camera_app_stop();
    app_shell.go_home();
    if (previous == AppId::NAS) {
        // Keep the existing STA association and only change its policy from
        // NAS (no power save) to the clock refresh window (minimum modem PS).
        wifi_session_active = false;
        wifi_session_saw_connection = false;
        wifi_was_connected = false;
    }
    if (previous == AppId::BMS) stop_bms_app();
    else update_gps_lifecycle();
    request_clock_wifi_refresh(now_ms());
    setting_editing = false;
    render_current();
}

void start_bms_app() {
    stop_wifi_session();
    app_shell.enter(AppId::BMS);
    bms_page = 0;
    bms_info_request_sent = false;
    bms_status_request_sent = false;
    bms_ble_start();
    gps_start();
    render_current();
}

void enter_settings() {
    stop_wifi_session();
    app_shell.enter(AppId::SETTINGS);
    setting_selected = 0;
    setting_editing = false;
    render_current();
}

void enter_gallery() {
    stop_wifi_session();
    app_shell.enter(AppId::GALLERY);
    publish_snapshot();
    gallery_enter(snapshot.settings.slideshow_sec);
}

void enter_nas() {
    app_shell.enter(AppId::NAS);
    if (snapshot.settings.wifi_enabled) {
        wifi_session_active = true;
        const esp_err_t result = network_set_sta_active(
            true, NetworkStaPowerSave::NONE);
        if (result != ESP_OK) {
            wifi_session_active = false;
            ESP_LOGW(TAG, "start NAS STA session: %s", esp_err_to_name(result));
        }
    }
    sync_web_server();
    nas_monitor_set_active(true);
    render_current();
}

void enter_camera() {
    stop_wifi_session();
    const esp_err_t result = camera_app_start(snapshot.settings);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "start camera: %s", esp_err_to_name(result));
        app_ui_show_message("相机不可用", "请检查相机模块与网页设置");
        return;
    }
    app_shell.enter(AppId::CAMERA);
    publish_snapshot();
}

void enter_selected_app() {
    if (!app_shell.launcher_visible()) {
        app_shell.show_or_select_next(now_ms());
        render_current();
        return;
    }
    switch (app_shell.selected().id) {
        case AppId::BMS: start_bms_app(); break;
        case AppId::SETTINGS: enter_settings(); break;
        case AppId::GALLERY: enter_gallery(); break;
        case AppId::NAS: enter_nas(); break;
        case AppId::CAMERA: enter_camera(); break;
        case AppId::CLOCK: break;
    }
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
}

void modify_selected_setting() {
    switch (setting_selected) {
        case SETTING_AUTO_SLEEP:
            snapshot.settings.sleep_sec = next_option(snapshot.settings.sleep_sec,
                                                       kAutoSleepOptions);
            break;
        case SETTING_BRIGHTNESS:
            snapshot.settings.brightness = next_option(snapshot.settings.brightness,
                                                        kBrightnessOptions);
            display_set_brightness(snapshot.settings.brightness);
            break;
        case SETTING_DISPLAY_ROTATION:
            snapshot.settings.display_rotation_180 =
                !snapshot.settings.display_rotation_180;
            display_set_rotation_180(snapshot.settings.display_rotation_180);
            break;
        case SETTING_GPS_RATE:
            snapshot.settings.gps_update_hz = next_option(snapshot.settings.gps_update_hz,
                                                          kGpsRateOptions);
            gps_set_update_rate(snapshot.settings.gps_update_hz);
            break;
        case SETTING_WIFI_ENABLE:
            snapshot.settings.wifi_enabled = !snapshot.settings.wifi_enabled;
            apply_network_settings();
            break;
        case SETTING_WIFI_AP:
            snapshot.settings.wifi_ap_enabled = !snapshot.settings.wifi_ap_enabled;
            apply_network_settings();
            break;
        case SETTING_SLIDESHOW:
            snapshot.settings.slideshow_sec = next_option(snapshot.settings.slideshow_sec,
                                                           kSlideshowOptions);
            break;
        case SETTING_SAVE_EXIT:
        case SETTING_COUNT:
            break;
    }
}

void save_and_exit_settings() {
    const esp_err_t result = app_storage_save(snapshot.settings);
    if (result != ESP_OK) ESP_LOGW(TAG, "save settings: %s", esp_err_to_name(result));
    setting_editing = false;
    go_home();
}

void enter_sleep() {
    if (app_shell.current() == AppId::SETTINGS) app_storage_save(snapshot.settings);
    if (app_shell.current() == AppId::GALLERY) gallery_exit();
    if (app_shell.current() == AppId::CAMERA) camera_app_stop();
    app_ui_show_message("正在休眠", "松开按键后进入低功耗模式");
    if (board_power_wait_for_button_release(2000) != ESP_OK) {
        ESP_LOGW(TAG, "sleep cancelled because wake input is still active");
        render_current();
        last_activity_ms = now_ms();
        return;
    }
    persist_runtime_state();
    web_server_stop();
    weather_stop();
    bms_ble_stop();
    gps_stop();
    network_stop();
    display_prepare_deep_sleep();
    ESP_ERROR_CHECK(board_power_prepare_deep_sleep());
    board_power_enter_deep_sleep();
}

void handle_button(button_event_t event) {
    last_activity_ms = now_ms();
    if (event == BUTTON_EVENT_VERY_LONG) {
        enter_sleep();
        return;
    }

    switch (app_shell.current()) {
        case AppId::CLOCK:
            // Any interaction that brings the clock/launcher to the foreground
            // also requests a fresh time/weather window instead of waiting for
            // the 30-minute cadence.
            request_clock_wifi_refresh(now_ms());
            if (event == BUTTON_EVENT_SHORT) {
                app_shell.show_or_select_next(now_ms());
                render_current();
            } else if (event == BUTTON_EVENT_LONG) {
                enter_selected_app();
            } else if (event == BUTTON_EVENT_DOUBLE) {
                app_shell.hide_launcher();
                render_current();
            }
            break;
        case AppId::BMS:
            if (event == BUTTON_EVENT_SHORT) {
                bms_page = (bms_page + 1) % 4;
                render_current();
            } else if (event == BUTTON_EVENT_DOUBLE) {
                go_home();
            }
            break;
        case AppId::SETTINGS:
            if (event == BUTTON_EVENT_SHORT) {
                if (setting_editing) modify_selected_setting();
                else setting_selected = (setting_selected + 1) % SETTING_COUNT;
                render_current();
            } else if (event == BUTTON_EVENT_LONG) {
                if (setting_editing) setting_editing = false;
                else if (setting_selected == SETTING_SAVE_EXIT) {
                    save_and_exit_settings();
                    break;
                } else setting_editing = true;
                render_current();
            } else if (event == BUTTON_EVENT_DOUBLE) {
                save_and_exit_settings();
            }
            break;
        case AppId::GALLERY:
            if (event == BUTTON_EVENT_SHORT) gallery_next();
            else if (event == BUTTON_EVENT_LONG) gallery_rescan();
            else if (event == BUTTON_EVENT_DOUBLE) go_home();
            break;
        case AppId::NAS:
            if (event == BUTTON_EVENT_DOUBLE) go_home();
            break;
        case AppId::CAMERA:
            if (event == BUTTON_EVENT_DOUBLE) go_home();
            break;
    }
}

void update_bms_requests(uint32_t current_ms) {
    if (!bms_app_active()) return;
    if (!snapshot.ble_connected) {
        bms_info_request_sent = false;
        bms_status_request_sent = false;
        return;
    }
    const bool has_info = bms_ble_has_device_info();
    if ((!has_info && !bms_info_request_sent) || (has_info && !bms_status_request_sent)) {
        if (bms_ble_request(has_info ? 0x96 : 0x97) == ESP_OK) {
            if (has_info) bms_status_request_sent = true;
            else bms_info_request_sent = true;
        }
        last_bms_request_ms = current_ms;
    } else if (has_info && snapshot.bms.valid && current_ms - last_bms_request_ms >= 2000) {
        if (bms_ble_request(0x96) == ESP_OK) last_bms_request_ms = current_ms;
    } else if (has_info && bms_status_request_sent && !snapshot.bms.valid &&
               current_ms - last_bms_request_ms >= 10000) {
        bms_status_request_sent = false;
    }
}
}

extern "C" void app_main() {
    setenv("TZ", "CST-8", 1);
    tzset();
    const board_boot_info_t boot = board_power_init();
    ESP_LOGI(TAG, "native ESP-IDF boot; wake causes=0x%" PRIx32, boot.wakeup_causes);

    ESP_ERROR_CHECK(app_storage_init());
    ESP_ERROR_CHECK(app_storage_load(snapshot.settings));
    ESP_ERROR_CHECK(display_init());
    ESP_ERROR_CHECK(display_set_rotation_180(snapshot.settings.display_rotation_180));
    ESP_ERROR_CHECK(app_ui_init());
    ESP_ERROR_CHECK(display_set_brightness(snapshot.settings.brightness));
    ESP_ERROR_CHECK(camera_app_init(snapshot.settings));
    ESP_ERROR_CHECK(button_init());
    ESP_ERROR_CHECK(gps_init(snapshot.settings.gps_update_hz));
    ESP_ERROR_CHECK(bms_ble_init(snapshot.settings.bms_name));

    esp_err_t result = network_init(snapshot.settings);
    if (result != ESP_OK) ESP_LOGW(TAG, "network init: %s", esp_err_to_name(result));
    else apply_network_settings();
    ESP_ERROR_CHECK(weather_init(snapshot.settings));
    ESP_ERROR_CHECK(nas_monitor_init(snapshot.settings));

    app_shell.begin();
    last_activity_ms = now_ms();
    boot_location_acquired = snapshot.settings.location_valid;
    render_current();
    update_gps_lifecycle();
    next_clock_wifi_refresh_ms = now_ms();

    for (;;) {
        const bool button_pressed = button_is_pressed();
        if (button_pressed != button_hold_active &&
            app_ui_set_button_hold(button_pressed, button_pressed_ms(),
                                   BOARD_BUTTON_LONG_MS, BOARD_BUTTON_VERY_LONG_MS)) {
            button_hold_active = button_pressed;
        }
        button_event_t button_event;
        if (button_get_event(&button_event, 20)) handle_button(button_event);
        const uint32_t current_ms = now_ms();

        Settings pending;
        bool network_settings_changed = false;
        if (app_settings_take_pending(pending, network_settings_changed)) {
            snapshot.settings = pending;
            nas_monitor_set_settings(snapshot.settings);
            camera_app_set_settings(snapshot.settings);
            display_set_brightness(snapshot.settings.brightness);
            display_set_rotation_180(snapshot.settings.display_rotation_180);
            gps_set_update_rate(snapshot.settings.gps_update_hz);
            weather_set_location(snapshot.settings.latitude, snapshot.settings.longitude,
                                 snapshot.settings.district);
            if (network_settings_changed) apply_network_settings();
            ++ui_status_revision;
        }

        snapshot.gps_revision = gps_state_revision();
        snapshot.gps = gps_state_copy();
        snapshot.weather_revision = weather_state_revision();
        snapshot.nas_revision = nas_monitor_state_revision();
        snapshot.nas = nas_monitor_state_copy();
        snapshot.weather = weather_state_copy();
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
            snapshot.settings.wifi_last_success_index = last_success_profile;
            const esp_err_t save_result = app_storage_save(snapshot.settings);
            if (save_result != ESP_OK) {
                ESP_LOGW(TAG, "save last Wi-Fi profile: %s",
                         esp_err_to_name(save_result));
            }
        }
        if (snapshot.wifi_connected && !wifi_was_connected) weather_request_refresh();
        wifi_was_connected = snapshot.wifi_connected;
        snapshot.ble_connected = next_ble_connected;
        snapshot.bms_revision = bms_ble_data_revision();
        bms_ble_data_copy(snapshot.bms);

        if (!boot_location_acquired && snapshot.gps.has_fix) {
            boot_location_acquired = true;
            snapshot.settings.location_valid = true;
            snapshot.settings.latitude = snapshot.gps.latitude;
            snapshot.settings.longitude = snapshot.gps.longitude;
            weather_set_location(snapshot.gps.latitude, snapshot.gps.longitude,
                                 snapshot.settings.district);
            update_gps_lifecycle();
        }

        update_bms_requests(current_ms);
        update_wireless_lifecycle(current_ms);
        bool rendered = false;
        if (app_shell.current() == AppId::CLOCK && app_shell.update(current_ms)) {
            render_current();
            rendered = true;
        }
        if (app_shell.current() == AppId::GALLERY) {
            gallery_update(current_ms);
            if (current_ms - last_publish_ms >= 250) publish_snapshot();
        } else {
            bool refresh_due = false;
            const bool status_changed = last_rendered_status_revision != ui_status_revision;
            const bool bms_changed = last_rendered_bms_revision != snapshot.bms_revision;
            const bool gps_changed = last_rendered_gps_revision != snapshot.gps_revision;
            const bool weather_changed =
                last_rendered_weather_revision != snapshot.weather_revision;
            const bool nas_changed = last_rendered_nas_revision != snapshot.nas_revision;
            const uint32_t gps_frame_ms = std::max<uint32_t>(
                100, 1000U / std::max<uint8_t>(snapshot.settings.gps_update_hz, 1));
            switch (snapshot.page) {
                case AppPage::CLOCK:
                    refresh_due = status_changed || weather_changed ||
                                  current_ms - last_render_ms >= 1000;
                    break;
                case AppPage::INSTRUMENT:
                    refresh_due = status_changed || bms_changed ||
                                  (gps_changed && current_ms - last_render_ms >= gps_frame_ms);
                    break;
                case AppPage::BMS:
                case AppPage::CELLS:
                    refresh_due = status_changed || bms_changed;
                    break;
                case AppPage::GPS:
                    refresh_due = status_changed ||
                                  (gps_changed && current_ms - last_render_ms >= gps_frame_ms);
                    break;
                case AppPage::NAS:
                    // The collector emits a frame every second.  Keep the
                    // page cadence independent of whether rounded values
                    // changed, so the monitor never appears stalled.
                    refresh_due = status_changed || nas_changed ||
                                  current_ms - last_render_ms >= 1000;
                    break;
                case AppPage::SETTINGS:
                    refresh_due = status_changed;
                    break;
                case AppPage::GALLERY:
                    break;
                case AppPage::CAMERA:
                    // The camera task owns the panel while LVGL is paused.
                    break;
            }
            if (!rendered && refresh_due) render_current();
            else if (current_ms - last_publish_ms >= 250) publish_snapshot();
        }

        if (snapshot.settings.sleep_sec &&
            current_ms - last_activity_ms >= snapshot.settings.sleep_sec * 1000ULL) {
            enter_sleep();
        }
    }
}
