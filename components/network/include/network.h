#pragma once

#include "app_types.h"
#include "esp_err.h"

enum class NetworkStaPowerSave : uint8_t {
    NONE,
    MIN_MODEM,
    MAX_MODEM,
};

esp_err_t network_init(const Settings& settings);
// Applies user-owned configuration (saved profiles and the AP master switch).
// The active application controls STA runtime separately through
// network_set_sta_active(), so updating profiles never has to restart the AP.
esp_err_t network_apply(const Settings& settings);
esp_err_t network_set_sta_active(bool active, NetworkStaPowerSave power_save);
void network_stop();
bool network_sta_connected();
bool network_sta_dns_ready();
bool network_time_synchronized();
bool network_ap_running();
const char* network_sta_ip();
bool network_sta_ipv6_ready();
const char* network_sta_ipv6();
int8_t network_sta_rssi();
const char* network_sta_ssid();
uint8_t network_active_profile();
uint8_t network_last_success_profile();
const char* network_ap_ip();
const char* network_ap_ssid();
