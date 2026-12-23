#pragma once
#include "app_types.h"
#include "esp_err.h"
esp_err_t nas_monitor_init(const Settings& settings);
void nas_monitor_set_settings(const Settings& settings);
void nas_monitor_set_active(bool active);
NasState nas_monitor_state_copy();
uint32_t nas_monitor_state_revision();
bool nas_monitor_transport_idle();
