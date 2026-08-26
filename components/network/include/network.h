#pragma once

#include "app_types.h"
#include "esp_err.h"

esp_err_t network_init(const Settings& settings);
esp_err_t network_apply(const Settings& settings);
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
