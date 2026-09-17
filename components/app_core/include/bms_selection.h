#pragma once

#include <cstdio>
#include <cstring>
#include "app_types.h"

enum class BmsSwitchResult { READY, NEED_CURRENT_DEVICE, SAME_DEVICE };

// Names are discovery filters, not identities. Pin the current board before
// discovering another board with the same name; never reconnect to that peer.
inline BmsSwitchResult prepare_bms_switch(Settings& settings, const uint8_t* peer) {
    const uint8_t current = settings.bms_selected;
    const uint8_t next = (current + 1) % APP_BMS_PROFILE_COUNT;
    char address[18] = {};
    if (peer) std::snprintf(address, sizeof(address), "%02X:%02X:%02X:%02X:%02X:%02X",
        peer[5], peer[4], peer[3], peer[2], peer[1], peer[0]);
    const char* current_address = address[0] ? address : settings.bms_addresses[current];
    if (settings.bms_addresses[next][0] && current_address[0] &&
        !std::strcmp(settings.bms_addresses[next], current_address)) return BmsSwitchResult::SAME_DEVICE;
    if (!settings.bms_addresses[next][0] && !current_address[0])
        return BmsSwitchResult::NEED_CURRENT_DEVICE;
    if (!settings.bms_addresses[current][0] && address[0])
        std::snprintf(settings.bms_addresses[current], sizeof(settings.bms_addresses[current]), "%s", address);
    if (!settings.bms_names[next][0] && !settings.bms_addresses[next][0])
        std::snprintf(settings.bms_names[next], sizeof(settings.bms_names[next]), "%s",
            settings.bms_names[current][0] ? settings.bms_names[current] : "JK_BMS");
    settings.bms_selected = next;
    return BmsSwitchResult::READY;
}

inline const char* bms_excluded_mac(const Settings& settings) {
    return settings.bms_addresses[settings.bms_selected][0] ? "" :
        settings.bms_addresses[(settings.bms_selected + 1) % APP_BMS_PROFILE_COUNT];
}
