#pragma once

#include <cstddef>
#include <cstdint>

#include "app_types.h"

enum class JkFrameLayout : uint8_t { LEGACY_24S, NEW_32S };

struct JkDeviceInfo {
    bool valid = false;
    char model[17] = {};
    char hardware[9] = {};
    char software[17] = {};
    JkFrameLayout layout = JkFrameLayout::NEW_32S;
};

size_t jk_build_request(uint8_t* output, size_t capacity, uint8_t command = 0x96);
bool jk_parse_frame(const uint8_t* frame, size_t length, BmsData& output,
                    JkFrameLayout layout = JkFrameLayout::NEW_32S);
bool jk_parse_device_info(const uint8_t* frame, size_t length, JkDeviceInfo& output);
