#include "network.h"
#include "sdkconfig.h"
#ifndef CONFIG_BOARD_AP_PREFIX
#define CONFIG_BOARD_AP_PREFIX "ESP-GOGO"
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>

#include "esp_event.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"

namespace {
constexpr const char* TAG = "network";
constexpr const char* kApSsidPrefix = CONFIG_BOARD_AP_PREFIX;
constexpr const char* kDefaultApPassword = "12345678";
constexpr const char* kWifiCountryCode = "CN";
constexpr int64_t kStaConnectTimeoutUs = 20LL * 1000 * 1000;
esp_netif_t* sta_netif;
esp_netif_t* ap_netif;
std::atomic_bool initialized;
std::atomic_bool wifi_started;
std::atomic_bool sta_connected;
std::atomic_bool sta_associated;
std::atomic_bool sta_connecting;
std::atomic_bool sta_profile_ready;
std::atomic_int64_t sta_connect_started_us;
std::atomic_bool ap_running;
std::atomic_bool sta_enabled;
std::atomic_bool sta_requested;
std::atomic_bool sta_user_enabled;
std::atomic_bool ap_user_enabled;
std::atomic_bool sta_ipv6_ready;
std::atomic_bool failover_scan_pending;
std::atomic_uint32_t reconnect_delay_ms{1000};
std::atomic_uint8_t saved_profile_count;
std::atomic_uint8_t active_profile;
std::atomic_uint8_t last_success_profile;
esp_timer_handle_t reconnect_timer;
StaticSemaphore_t profile_lock_storage;
SemaphoreHandle_t profile_lock;
StaticSemaphore_t radio_lock_storage;
SemaphoreHandle_t radio_lock;
WifiProfile saved_profiles[APP_WIFI_PROFILE_COUNT];
char sta_ip[16] = "0.0.0.0";
char sta_ipv6[46] = "::";
char ap_ip[16] = "0.0.0.0";
char sta_ssid[33] = "";
char ap_password[65] = "12345678";

// App calls, Wi-Fi events and the retry timer share the same driver. Keep the
// complete mode/config/connect transaction serialized, including early errors.
// Lock order: radio_lock before profile_lock; driver events are asynchronous.
class RadioGuard {
public:
    RadioGuard() { xSemaphoreTake(radio_lock, portMAX_DELAY); }
    ~RadioGuard() { xSemaphoreGive(radio_lock); }
    RadioGuard(const RadioGuard&) = delete;
    RadioGuard& operator=(const RadioGuard&) = delete;
};

wifi_ps_type_t wifi_power_save(NetworkStaPowerSave value) {
    switch (value) {
        case NetworkStaPowerSave::NONE: return WIFI_PS_NONE;
        case NetworkStaPowerSave::MAX_MODEM: return WIFI_PS_MAX_MODEM;
        case NetworkStaPowerSave::MIN_MODEM: return WIFI_PS_MIN_MODEM;
    }
    return WIFI_PS_MIN_MODEM;
}

void clear_sta_status() {
    sta_connected = false;
    sta_associated = false;
    sta_ipv6_ready = false;
    std::strcpy(sta_ip, "0.0.0.0");
    std::strcpy(sta_ipv6, "::");
    sta_ssid[0] = '\0';
}

void log_internal_heap(const char* reason) {
    ESP_LOGI(TAG, "%s; internal heap free=%u largest=%u minimum=%u", reason,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
}

void make_ap_ssid(char (&ssid)[33]) {
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) == ESP_OK) {
        std::snprintf(ssid, sizeof(ssid), "%s-%02X%02X%02X", kApSsidPrefix,
                      mac[3], mac[4], mac[5]);
        return;
    }
    strlcpy(ssid, kApSsidPrefix, sizeof(ssid));
}

void start_sntp() {
    if (esp_sntp_enabled()) return;
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2,
        ESP_SNTP_SERVER_LIST("pool.ntp.org", "cn.pool.ntp.org"));
    esp_netif_sntp_init(&config);
}

void copy_profiles(WifiProfile (&profiles)[APP_WIFI_PROFILE_COUNT],
                   uint8_t& count, uint8_t& last) {
    xSemaphoreTake(profile_lock, portMAX_DELAY);
    std::copy(std::begin(saved_profiles), std::end(saved_profiles),
              std::begin(profiles));
    count = saved_profile_count.load();
    last = last_success_profile.load();
    xSemaphoreGive(profile_lock);
}

esp_err_t configure_profile(uint8_t index) {
    WifiProfile profile;
    xSemaphoreTake(profile_lock, portMAX_DELAY);
    const uint8_t count = saved_profile_count.load();
    if (index >= count) {
        xSemaphoreGive(profile_lock);
        return ESP_ERR_INVALID_ARG;
    }
    profile = saved_profiles[index];
    xSemaphoreGive(profile_lock);

    wifi_config_t config = {};
    strlcpy(reinterpret_cast<char*>(config.sta.ssid), profile.ssid,
            sizeof(config.sta.ssid));
    strlcpy(reinterpret_cast<char*>(config.sta.password), profile.password,
            sizeof(config.sta.password));
    config.sta.threshold.authmode =
        config.sta.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;
    const esp_err_t result = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (result == ESP_OK) {
        sta_profile_ready = true;
        active_profile = index;
        strlcpy(sta_ssid, profile.ssid, sizeof(sta_ssid));
        ESP_LOGI(TAG, "selected Wi-Fi profile %u: %s",
                 static_cast<unsigned>(index + 1), profile.ssid);
    }
    return result;
}

void schedule_reconnect();

// Several asynchronous paths can request STA association (STA_START, the
// reconnect timer, and a profile update). ESP-IDF logs an error when
// esp_wifi_connect() is called again while the first attempt is still active,
// so coalesce those requests here.
esp_err_t connect_sta() {
    if (!wifi_started || !sta_enabled || !sta_profile_ready ||
        sta_connected || sta_associated) return ESP_OK;
    if (sta_connecting.exchange(true)) {
        const int64_t elapsed = esp_timer_get_time() - sta_connect_started_us.load();
        if (elapsed < kStaConnectTimeoutUs) return ESP_OK;
        // Some driver failure paths omit STA_DISCONNECTED.  Clear the stuck
        // association before the reconnect timer attempts a fresh one.
        ESP_LOGW(TAG, "STA association timed out; restarting attempt");
        esp_wifi_disconnect();
    }
    sta_connect_started_us = esp_timer_get_time();
    const esp_err_t result = esp_wifi_connect();
    if (result == ESP_OK || result == ESP_ERR_WIFI_STATE) {
        // ESP_ERR_WIFI_STATE means the driver was already associating; retain
        // the guard until its connected/disconnected event arrives.
        return ESP_OK;
    }
    sta_connecting = false;
    return result;
}

void finish_failover_scan() {
    if (!sta_enabled || !sta_profile_ready || sta_connected ||
        sta_associated || sta_connecting) {
        esp_wifi_clear_ap_list();
        return;
    }
    uint16_t record_count = 0;
    if (esp_wifi_scan_get_ap_num(&record_count) != ESP_OK) {
        schedule_reconnect();
        return;
    }
    record_count = std::min<uint16_t>(record_count, 32);
    auto* records = static_cast<wifi_ap_record_t*>(heap_caps_calloc(
        record_count, sizeof(wifi_ap_record_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!records && record_count) {
        records = static_cast<wifi_ap_record_t*>(
            std::calloc(record_count, sizeof(wifi_ap_record_t)));
    }
    if (record_count && !records) {
        ESP_LOGW(TAG, "cannot allocate failover scan records");
        schedule_reconnect();
        return;
    }
    if (record_count && esp_wifi_scan_get_ap_records(&record_count, records) != ESP_OK) {
        std::free(records);
        schedule_reconnect();
        return;
    }

    WifiProfile profiles[APP_WIFI_PROFILE_COUNT];
    uint8_t profile_count = 0;
    uint8_t preferred = 0;
    copy_profiles(profiles, profile_count, preferred);
    preferred = preferred < profile_count ? preferred : 0;
    int selected = -1;
    int best_rssi = -128;
    for (uint16_t record_index = 0; record_index < record_count; ++record_index) {
        const char* scanned_ssid = reinterpret_cast<const char*>(
            records[record_index].ssid);
        for (uint8_t profile_index = 0; profile_index < profile_count;
             ++profile_index) {
            if (std::strcmp(scanned_ssid, profiles[profile_index].ssid) != 0) continue;
            if (profile_index == preferred) {
                selected = preferred;
                record_index = record_count;
                break;
            }
            if (records[record_index].rssi > best_rssi) {
                selected = profile_index;
                best_rssi = records[record_index].rssi;
            }
        }
    }
    std::free(records);
    if (selected < 0 && profile_count) selected = preferred;
    if (selected < 0 || configure_profile(static_cast<uint8_t>(selected)) != ESP_OK ||
        connect_sta() != ESP_OK) {
        schedule_reconnect();
    }
}

void reconnect_timer_callback(void*) {
    if (!initialized) return;
    RadioGuard guard;
    if (!sta_enabled || !sta_profile_ready || sta_connected || sta_associated) return;
    // A queued retry must not start a scan during an existing association.
    if (sta_connecting) {
        if (connect_sta() != ESP_OK) schedule_reconnect();
        return;
    }
    if (saved_profile_count.load() <= 1) {
        if (connect_sta() != ESP_OK) schedule_reconnect();
        return;
    }
    wifi_scan_config_t config = {};
    config.show_hidden = true;
    failover_scan_pending = true;
    const esp_err_t result = esp_wifi_scan_start(&config, false);
    if (result != ESP_OK) {
        failover_scan_pending = false;
        ESP_LOGW(TAG, "failover scan unavailable: %s", esp_err_to_name(result));
        schedule_reconnect();
    }
}

void schedule_reconnect() {
    if (!sta_enabled || !sta_profile_ready) return;
    const uint32_t delay_ms = reconnect_delay_ms.load();
    esp_timer_stop(reconnect_timer);
    if (esp_timer_start_once(reconnect_timer, static_cast<uint64_t>(delay_ms) * 1000) == ESP_OK) {
        reconnect_delay_ms = delay_ms >= 15000 ? 30000 : delay_ms * 2;
        ESP_LOGW(TAG, "STA disconnected; retrying in %lu ms", static_cast<unsigned long>(delay_ms));
    }
}

void event_handler(void*, esp_event_base_t base, int32_t id, void* data) {
    RadioGuard guard;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        reconnect_delay_ms = 1000;
        if (sta_enabled && connect_sta() != ESP_OK) schedule_reconnect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        if (failover_scan_pending.exchange(false) && sta_enabled) {
            finish_failover_scan();
        }
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        if (!sta_enabled || !sta_profile_ready) return;
        sta_associated = true;
        sta_connecting = false;
        // esp_netif does not create a link-local IPv6 address automatically
        // for every STA setup.  Request one on each association so the UI
        // always has a usable fe80:: address even without router IPv6/RA.
        const esp_err_t ipv6_result = esp_netif_create_ip6_linklocal(sta_netif);
        if (ipv6_result != ESP_OK) {
            ESP_LOGW(TAG, "create STA IPv6 link-local failed: %s",
                     esp_err_to_name(ipv6_result));
        }
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        sta_connecting = false;
        clear_sta_status();
        schedule_reconnect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (!sta_enabled || !sta_profile_ready) return;
        const auto* event = static_cast<ip_event_got_ip_t*>(data);
        esp_ip4addr_ntoa(&event->ip_info.ip, sta_ip, sizeof(sta_ip));
        sta_connected = true;
        sta_connecting = false;
        last_success_profile = active_profile.load();
        reconnect_delay_ms = 1000;
        esp_timer_stop(reconnect_timer);
        start_sntp();
        ESP_LOGI(TAG, "STA address: %s", sta_ip);
    } else if (base == IP_EVENT && id == IP_EVENT_GOT_IP6) {
        if (!sta_enabled || !sta_profile_ready) return;
        const auto* event = static_cast<ip_event_got_ip6_t*>(data);
        inet6_ntoa_r(event->ip6_info.ip, sta_ipv6, sizeof(sta_ipv6));
        sta_ipv6_ready = true;
        ESP_LOGI(TAG, "STA IPv6 address: %s", sta_ipv6);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_START) {
        ap_running = true;
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(ap_netif, &info) == ESP_OK)
            esp_ip4addr_ntoa(&info.ip, ap_ip, sizeof(ap_ip));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STOP) {
        ap_running = false;
        std::strcpy(ap_ip, "0.0.0.0");
    }
}

esp_err_t configure_ap() {
    wifi_config_t config = {};
    char ap_ssid[33] = {};
    make_ap_ssid(ap_ssid);
    strlcpy(reinterpret_cast<char*>(config.ap.ssid), ap_ssid,
            sizeof(config.ap.ssid));
    strlcpy(reinterpret_cast<char*>(config.ap.password), ap_password,
            sizeof(config.ap.password));
    config.ap.ssid_len = std::strlen(ap_ssid);
    config.ap.channel = 1;
    config.ap.max_connection = 4;
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &config), TAG,
                        "configure SoftAP");
    ESP_LOGI(TAG, "SoftAP SSID: %s", ap_ssid);
    return ESP_OK;
}

esp_err_t apply_radio_state(bool profiles_changed,
                            NetworkStaPowerSave power_save) {
    const bool want_ap = ap_user_enabled.load();
    const bool want_sta = sta_requested.load() && sta_user_enabled.load() &&
                          saved_profile_count.load() > 0;
    const bool started = wifi_started.load();
    wifi_mode_t current_mode = WIFI_MODE_NULL;
    if (started) ESP_RETURN_ON_ERROR(esp_wifi_get_mode(&current_mode), TAG,
                                     "get Wi-Fi mode");
    const bool had_sta = started &&
        (current_mode == WIFI_MODE_STA || current_mode == WIFI_MODE_APSTA);
    const bool had_ap = started &&
        (current_mode == WIFI_MODE_AP || current_mode == WIFI_MODE_APSTA);

    if (!want_ap && !want_sta) {
        sta_enabled = false;
        sta_profile_ready = false;
        sta_connecting = false;
        failover_scan_pending = false;
        esp_timer_stop(reconnect_timer);
        clear_sta_status();
        if (!started) return ESP_OK;
        const esp_err_t result = esp_wifi_stop();
        if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_STARTED) return result;
        wifi_started = false;
        log_internal_heap("Wi-Fi radio stopped");
        return ESP_OK;
    }

    const wifi_mode_t desired_mode = want_ap && want_sta ? WIFI_MODE_APSTA
        : want_sta ? WIFI_MODE_STA : WIFI_MODE_AP;
    const bool prepare_sta = want_sta && (!had_sta || profiles_changed || !sta_profile_ready);
    sta_enabled = want_sta;
    if (prepare_sta) {
        // Invalidate the old profile before set_mode can emit STA_START.
        sta_profile_ready = false;
        esp_timer_stop(reconnect_timer);
        if (failover_scan_pending.exchange(false)) esp_wifi_scan_stop();
        if (had_sta) {
            ESP_RETURN_ON_ERROR(esp_wifi_disconnect(), TAG, "disconnect before STA profile update");
        }
        sta_connecting = false;
        clear_sta_status();
    }
    if (!want_sta) {
        sta_profile_ready = false;
        sta_connecting = false;
        failover_scan_pending = false;
        esp_timer_stop(reconnect_timer);
        clear_sta_status();
    }

    if (!started) {
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(desired_mode), TAG, "set Wi-Fi mode");
        if (want_ap) ESP_RETURN_ON_ERROR(configure_ap(), TAG, "prepare SoftAP");
        if (want_sta) {
            ESP_RETURN_ON_ERROR(configure_profile(last_success_profile.load()), TAG,
                                "prepare STA profile");
        }
        reconnect_delay_ms = 1000;
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start Wi-Fi");
        wifi_started = true;
    } else {
        if (current_mode != desired_mode) {
            // esp_wifi_set_mode() can add or remove STA while preserving an
            // already-running AP. Avoid esp_wifi_stop(), which disconnects
            // every client from the configuration page.
            ESP_RETURN_ON_ERROR(esp_wifi_set_mode(desired_mode), TAG,
                                "change Wi-Fi mode");
        }
        if (want_ap && !had_ap) {
            ESP_RETURN_ON_ERROR(configure_ap(), TAG, "enable SoftAP");
        }
        if (prepare_sta) {
            // The event loop cannot connect until this transaction releases
            // radio_lock, and a failed configuration leaves the gate closed.
            ESP_RETURN_ON_ERROR(configure_profile(last_success_profile.load()), TAG,
                                "apply STA profile");
        }
    }

    if (want_sta) {
        ESP_RETURN_ON_ERROR(esp_wifi_set_ps(wifi_power_save(power_save)), TAG,
                            "set STA power save");
        // Works for both early and late STA_START delivery; connect_sta()
        // coalesces the event's request with this explicit post-config request.
        ESP_RETURN_ON_ERROR(connect_sta(), TAG, "connect configured STA");
    }
    if (current_mode != desired_mode || profiles_changed || !started) {
        ESP_LOGI(TAG, "runtime mode=%s, STA power-save=%d",
                 desired_mode == WIFI_MODE_APSTA ? "APSTA" :
                 desired_mode == WIFI_MODE_STA ? "STA" : "AP",
                 want_sta ? static_cast<int>(wifi_power_save(power_save)) : -1);
        log_internal_heap("Wi-Fi runtime updated");
    }
    return ESP_OK;
}
}

esp_err_t network_init(const Settings& settings) {
    if (!initialized) {
        profile_lock = xSemaphoreCreateMutexStatic(&profile_lock_storage);
        radio_lock = xSemaphoreCreateMutexStatic(&radio_lock_storage);
        if (!profile_lock || !radio_lock) return ESP_ERR_NO_MEM;
        ESP_ERROR_CHECK(esp_netif_init());
        esp_err_t result = esp_event_loop_create_default();
        if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return result;
        sta_netif = esp_netif_create_default_wifi_sta();
        ap_netif = esp_netif_create_default_wifi_ap();
        wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&init));
        // Keep the radio on the Chinese 2.4 GHz channel plan (1-13).  Do not
        // let an associated AP narrow the scan range while the setup AP is in
        // use; phones in this region may select channels 12 or 13.
        ESP_ERROR_CHECK(esp_wifi_set_country_code(kWifiCountryCode, false));
        ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, nullptr));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, nullptr));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, event_handler, nullptr));
        ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
        const esp_timer_create_args_t timer_args = {
            .callback = reconnect_timer_callback,
            .arg = nullptr,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "wifi_retry",
            .skip_unhandled_events = false,
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &reconnect_timer));
        initialized = true;
    }
    // Radio start/stop is owned by the active application page.  Keeping the
    // driver initialized makes a later clock refresh fast without leaving the
    // Wi-Fi radio powered while GPS/BLE instrumentation is active.
    return ESP_OK;
}

esp_err_t network_apply(const Settings& settings) {
    if (!initialized) return ESP_ERR_INVALID_STATE;
    RadioGuard guard;
    WifiProfile next_profiles[APP_WIFI_PROFILE_COUNT] = {};
    uint8_t profile_count = 0;
    const uint8_t requested_count = std::min<uint8_t>(
        settings.wifi_profile_count,
        static_cast<uint8_t>(APP_WIFI_PROFILE_COUNT));
    for (uint8_t index = 0; index < requested_count; ++index) {
        if (!settings.wifi_profiles[index].ssid[0]) continue;
        next_profiles[profile_count++] = settings.wifi_profiles[index];
    }
    const uint8_t preferred = settings.wifi_last_success_index < profile_count
        ? settings.wifi_last_success_index : 0;
    xSemaphoreTake(profile_lock, portMAX_DELAY);
    const bool profiles_changed = profile_count != saved_profile_count.load() ||
        preferred != last_success_profile.load() ||
        std::memcmp(saved_profiles, next_profiles, sizeof(saved_profiles)) != 0;
    std::copy(std::begin(next_profiles), std::end(next_profiles),
              std::begin(saved_profiles));
    saved_profile_count = profile_count;
    last_success_profile = preferred;
    xSemaphoreGive(profile_lock);

    sta_user_enabled = settings.wifi_enabled;
    ap_user_enabled = settings.wifi_ap_enabled;
    // WPA2 requires at least 8 characters; shorter input keeps the previous
    // password rather than leaving the SoftAP in a state the driver rejects.
    if (std::strlen(settings.wifi_ap_password) >= 8) {
        strlcpy(ap_password, settings.wifi_ap_password, sizeof(ap_password));
    }
    return apply_radio_state(profiles_changed, NetworkStaPowerSave::MIN_MODEM);
}

esp_err_t network_set_sta_active(bool active, NetworkStaPowerSave power_save) {
    if (!initialized) return ESP_ERR_INVALID_STATE;
    RadioGuard guard;
    sta_requested = active;
    const esp_err_t result = apply_radio_state(false, power_save);
    if (result != ESP_OK && active) {
        // The app will mark this session inactive. Cancel partial STA startup
        // too, so background retries cannot outlive the failed session.
        sta_requested = false;
        const esp_err_t cleanup_result = apply_radio_state(false, power_save);
        if (cleanup_result != ESP_OK)
            ESP_LOGW(TAG, "cancel failed STA session: %s", esp_err_to_name(cleanup_result));
    }
    return result;
}

void network_stop() {
    if (!initialized) return;
    RadioGuard guard;
    sta_enabled = false;
    sta_profile_ready = false;
    sta_connecting = false;
    sta_requested = false;
    failover_scan_pending = false;
    esp_timer_stop(reconnect_timer);
    esp_wifi_stop();
    wifi_started = false;
    clear_sta_status();
    ap_running = false;
}

bool network_sta_connected() { return sta_connected; }
bool network_sta_dns_ready() {
    if (!sta_connected || !sta_netif) return false;
    esp_netif_dns_info_t dns = {};
    return esp_netif_get_dns_info(sta_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
           !ESP_IP_IS_ANY(dns.ip);
}
bool network_time_synchronized() {
    constexpr time_t kEarliestValidEpoch = 1704067200;  // 2024-01-01 UTC
    return std::time(nullptr) >= kEarliestValidEpoch;
}
bool network_ap_running() { return ap_running; }
const char* network_sta_ip() { return sta_ip; }
bool network_sta_ipv6_ready() { return sta_ipv6_ready; }
const char* network_sta_ipv6() { return sta_ipv6; }
int8_t network_sta_rssi() {
    if (!sta_connected) return 0;
    wifi_ap_record_t record = {};
    return esp_wifi_sta_get_ap_info(&record) == ESP_OK ? record.rssi : 0;
}
const char* network_sta_ssid() { return sta_ssid; }
uint8_t network_active_profile() { return active_profile.load(); }
uint8_t network_last_success_profile() { return last_success_profile.load(); }
const char* network_ap_ip() { return ap_ip; }
const char* network_ap_ssid() {
    // The SSID is derived deterministically from the SoftAP MAC, so it can be
    // answered on demand even before the AP has been configured.
    static char ssid[33];
    make_ap_ssid(ssid);
    return ssid;
}
