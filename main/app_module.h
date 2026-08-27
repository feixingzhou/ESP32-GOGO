#pragma once

#include <cstdint>

#include "app_shell.h"
#include "app_types.h"
#include "button.h"
#include "esp_err.h"

enum class AppStopReason : uint8_t {
    NAVIGATION,
    SLEEP,
};

enum class AppNetworkPolicy : uint8_t {
    OFFLINE,
    CLOCK_REFRESH,
    CONTINUOUS,
};

struct AppModule {
    AppDescriptor descriptor;
    AppPage (*page)();
    esp_err_t (*start)();
    void (*stop)(AppStopReason reason);
    void (*update)(uint32_t now_ms);
    void (*button)(button_event_t event);
    bool (*render)(const AppSnapshot& snapshot);
    AppNetworkPolicy network_policy;
    bool keeps_gps_active;
};
