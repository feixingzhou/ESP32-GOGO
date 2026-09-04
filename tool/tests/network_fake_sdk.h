#pragma once

// Host-only driver double. Production network.cpp is compiled unchanged except
// for SDK #includes, which the runner substitutes with this header.
#include "app_types.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

using esp_err_t = int;
using esp_event_base_t = const char*;
using event_callback_t = void (*)(void*, esp_event_base_t, int32_t, void*);
constexpr int ESP_OK=0, ESP_FAIL=-1, ESP_ERR_INVALID_ARG=1, ESP_ERR_INVALID_STATE=2,
    ESP_ERR_NO_MEM=3, ESP_ERR_WIFI_STATE=4, ESP_ERR_WIFI_NOT_STARTED=5;
constexpr auto WIFI_EVENT="wifi", IP_EVENT="ip";
enum { WIFI_EVENT_STA_START, WIFI_EVENT_SCAN_DONE, WIFI_EVENT_STA_CONNECTED,
    WIFI_EVENT_STA_DISCONNECTED, WIFI_EVENT_AP_START, WIFI_EVENT_AP_STOP,
    IP_EVENT_STA_GOT_IP, IP_EVENT_GOT_IP6, ESP_EVENT_ANY_ID };
enum wifi_mode_t { WIFI_MODE_NULL, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA };
enum wifi_ps_type_t { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM };
enum { WIFI_IF_STA, WIFI_IF_AP, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_OPEN,
    ESP_MAC_WIFI_SOFTAP, WIFI_STORAGE_RAM, ESP_TIMER_TASK, ESP_NETIF_DNS_MAIN,
    MALLOC_CAP_INTERNAL=1, MALLOC_CAP_SPIRAM=2, MALLOC_CAP_8BIT=4 };
constexpr unsigned portMAX_DELAY=~0U;
struct StaticSemaphore_t { std::mutex mutex; };
using SemaphoreHandle_t = StaticSemaphore_t*;
struct wifi_config_t {
    struct { uint8_t ssid[32], password[64]; struct {int authmode;} threshold;
        struct {bool capable;} pmf_cfg; } sta;
    struct {uint8_t ssid[32], password[64]; int ssid_len,channel,max_connection,authmode;} ap;
};
struct wifi_scan_config_t { bool show_hidden; };
struct wifi_ap_record_t { uint8_t ssid[33]; int8_t rssi; };
struct esp_netif_t {};
struct esp_netif_ip_info_t { int ip; };
struct ip_event_got_ip_t { esp_netif_ip_info_t ip_info; };
struct ip_event_got_ip6_t { struct { int ip; } ip6_info; };
struct esp_netif_dns_info_t { int ip; };
struct wifi_init_config_t {};
struct esp_sntp_config_t {};
using esp_timer_handle_t = void*;
struct esp_timer_create_args_t {
    void (*callback)(void*); void* arg; int dispatch_method; const char* name; bool skip_unhandled_events;
};
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_ERROR_CHECK(expr) assert((expr)==ESP_OK)
#define ESP_RETURN_ON_ERROR(expr, ...) do { const auto rc=(expr); if(rc!=ESP_OK) return rc; } while(0)
#define WIFI_INIT_CONFIG_DEFAULT() wifi_init_config_t{}
#define ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(...) esp_sntp_config_t{}
#define ESP_IP_IS_ANY(ip) ((ip)==0)

namespace fake {
inline event_callback_t event_callback=nullptr;
inline void (*timer_callback)(void*)=nullptr;
inline wifi_mode_t mode=WIFI_MODE_NULL;
inline bool started=false, profile=false, fail_config=false, early_start=true;
inline bool retry_armed=false;
inline std::atomic_bool connecting=false;
inline std::atomic_int connects=0, premature=0, blocked=0, done=0;
inline int configs=0, scans=0, disconnects=0;
inline std::vector<std::thread> callbacks;

template<class F> void early_callback(F callback) {
    const int old_blocked=blocked, old_done=done;
    callbacks.emplace_back([callback] { callback(); ++done; });
    // Deterministically stop at either the radio lock or completion. Without
    // the fix the callback connects before set_config, reproducing the log.
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(blocked==old_blocked && done==old_done) {
        assert(std::chrono::steady_clock::now()<deadline);
        std::this_thread::yield();
    }
}
inline void start_event() {
    if(!early_start) return;
    early_callback([] { event_callback(nullptr,WIFI_EVENT,WIFI_EVENT_STA_START,nullptr); });
    early_callback([] { timer_callback(nullptr); });
}
inline void drain() { for(auto& t:callbacks)t.join(); callbacks.clear(); }
}

inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* p) { return p; }
inline bool xSemaphoreTake(SemaphoreHandle_t p,unsigned) {
    if(!p->mutex.try_lock()) { ++fake::blocked; p->mutex.lock(); }
    return true;
}
inline void xSemaphoreGive(SemaphoreHandle_t p) { p->mutex.unlock(); }
inline size_t strlcpy(char* dst,const char* src,size_t cap) {
    const auto len=std::strlen(src); if(cap) { auto n=std::min(len,cap-1); std::memcpy(dst,src,n);dst[n]=0; } return len;
}
inline const char* esp_err_to_name(int) { return "fake error"; }
inline int esp_wifi_set_mode(wifi_mode_t next) {
    const bool add=(next==WIFI_MODE_STA||next==WIFI_MODE_APSTA) &&
        fake::mode!=WIFI_MODE_STA && fake::mode!=WIFI_MODE_APSTA;
    fake::mode=next;
    if(next==WIFI_MODE_AP||next==WIFI_MODE_NULL) fake::connecting=false;
    if(add && fake::started) fake::start_event();
    return ESP_OK;
}
inline int esp_wifi_get_mode(wifi_mode_t* m) { *m=fake::mode;return ESP_OK; }
inline int esp_wifi_set_config(int iface,wifi_config_t*) {
    if(iface==WIFI_IF_AP) return ESP_OK;
    ++fake::configs;
    if(fake::connecting) { ++fake::premature; return ESP_ERR_WIFI_STATE; }
    if(fake::fail_config) return ESP_FAIL;
    fake::profile=true; return ESP_OK;
}
inline int esp_wifi_start() {
    fake::started=true;
    if(fake::mode==WIFI_MODE_STA||fake::mode==WIFI_MODE_APSTA) fake::start_event();
    return ESP_OK;
}
inline int esp_wifi_stop() { fake::started=false;fake::connecting=false;return ESP_OK; }
inline int esp_wifi_connect() {
    ++fake::connects; if(!fake::profile) ++fake::premature;
    fake::connecting=true; return ESP_OK;
}
inline int esp_wifi_disconnect() { ++fake::disconnects;fake::connecting=false;return ESP_OK; }
inline int esp_wifi_set_ps(wifi_ps_type_t) { return ESP_OK; }
inline int esp_wifi_scan_start(wifi_scan_config_t*,bool) { ++fake::scans;return fake::connecting?ESP_ERR_WIFI_STATE:ESP_OK; }
inline int esp_wifi_scan_stop() { return ESP_OK; }
inline int esp_wifi_clear_ap_list() { return ESP_OK; }
inline int esp_wifi_scan_get_ap_num(uint16_t* n) { *n=0;return ESP_OK; }
inline int esp_wifi_scan_get_ap_records(uint16_t*,wifi_ap_record_t*) { return ESP_OK; }
inline int esp_wifi_sta_get_ap_info(wifi_ap_record_t*) { return ESP_FAIL; }
inline int esp_wifi_init(wifi_init_config_t*) { return ESP_OK; }
inline int esp_wifi_set_country_code(const char*,bool) { return ESP_OK; }
inline int esp_wifi_set_storage(int) { return ESP_OK; }
inline int esp_timer_create(const esp_timer_create_args_t* c,esp_timer_handle_t* out) {
    fake::timer_callback=c->callback;*out=reinterpret_cast<void*>(1);return ESP_OK;
}
inline int esp_timer_stop(esp_timer_handle_t) { fake::retry_armed=false;return ESP_OK; }
inline int esp_timer_start_once(esp_timer_handle_t,uint64_t) { fake::retry_armed=true;return ESP_OK; }
inline int64_t esp_timer_get_time() { return 1000000; }
inline int esp_event_handler_register(esp_event_base_t,int,event_callback_t fn,void*) {
    fake::event_callback=fn;return ESP_OK;
}
inline int esp_event_loop_create_default() { return ESP_OK; }
inline int esp_netif_init() { return ESP_OK; }
inline esp_netif_t* esp_netif_create_default_wifi_sta() { static esp_netif_t n;return &n; }
inline esp_netif_t* esp_netif_create_default_wifi_ap() { static esp_netif_t n;return &n; }
inline int esp_netif_create_ip6_linklocal(esp_netif_t*) { return ESP_OK; }
inline int esp_netif_get_ip_info(esp_netif_t*,esp_netif_ip_info_t* out) { out->ip=1;return ESP_OK; }
inline void esp_ip4addr_ntoa(const int*,char* out,size_t n) { strlcpy(out,"192.0.2.1",n); }
inline void inet6_ntoa_r(int,char* out,size_t n) { strlcpy(out,"fe80::1",n); }
inline int esp_netif_get_dns_info(esp_netif_t*,int,esp_netif_dns_info_t* out) { out->ip=1;return ESP_OK; }
inline bool esp_sntp_enabled() { return true; }
inline int esp_netif_sntp_init(esp_sntp_config_t*) { return ESP_OK; }
inline int esp_read_mac(uint8_t* mac,int) { std::memset(mac,0,6);return ESP_OK; }
inline unsigned heap_caps_get_free_size(int) { return 1; }
inline unsigned heap_caps_get_largest_free_block(int) { return 1; }
inline unsigned heap_caps_get_minimum_free_size(int) { return 1; }
inline void* heap_caps_calloc(size_t n,size_t s,int) { return std::calloc(n,s); }
