#include "jk_protocol.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "esp_log.h"

namespace {
constexpr const char* TAG = "jk_protocol";
constexpr size_t kLegacyFrameLength = 300;

uint16_t u16_le(const uint8_t* frame, size_t offset) {
    return static_cast<uint16_t>(frame[offset]) |
           static_cast<uint16_t>(frame[offset + 1]) << 8;
}

uint32_t u32_le(const uint8_t* frame, size_t offset) {
    return static_cast<uint32_t>(frame[offset]) |
           static_cast<uint32_t>(frame[offset + 1]) << 8 |
           static_cast<uint32_t>(frame[offset + 2]) << 16 |
           static_cast<uint32_t>(frame[offset + 3]) << 24;
}

void finish_cells(BmsData& data) {
    if (!data.cell_count) return;
    data.min_cell = data.max_cell = data.cell_voltage[0];
    data.min_cell_index = data.max_cell_index = 0;
    for (uint16_t index = 1; index < data.cell_count; ++index) {
        if (data.cell_voltage[index] < data.min_cell) {
            data.min_cell = data.cell_voltage[index];
            data.min_cell_index = index;
        }
        if (data.cell_voltage[index] > data.max_cell) {
            data.max_cell = data.cell_voltage[index];
            data.max_cell_index = index;
        }
    }
    data.cell_diff_mv = (data.max_cell - data.min_cell) * 1000.0f;
}

bool parse_jk_ble(const uint8_t* frame, size_t length, BmsData& data,
                  JkFrameLayout layout) {
    if (length < kLegacyFrameLength || frame[4] != 0x02) return false;
    uint8_t checksum = 0;
    for (size_t index = 0; index < kLegacyFrameLength - 1; ++index) checksum += frame[index];
    if (checksum != frame[kLegacyFrameLength - 1]) return false;

    const bool new_32s = layout == JkFrameLayout::NEW_32S;
    const uint32_t enabled_cells = u32_le(frame, new_32s ? 70 : 54);
    // Keep the existing 24-slot support. A low/zero voltage is a measurement,
    // not evidence that an enabled physical cell has disappeared.
    for (uint8_t index = 0; index < 24; ++index) {
        const uint16_t millivolts = u16_le(frame, 6 + index * 2);
        if ((enabled_cells & (1UL << index)) || (!enabled_cells && millivolts)) {
            data.cell_voltage[index] = millivolts * 0.001f;
            data.cell_count = index + 1;
        }
    }
    if (!data.cell_count) return false;

    const size_t offset = new_32s ? 32 : 0;
    data.total_voltage = u32_le(frame, 118 + offset) * 0.001f;
    data.current = static_cast<int32_t>(u32_le(frame, 126 + offset)) * 0.001f;
    data.power = data.total_voltage * data.current;
    data.temperature_c[0] = static_cast<int16_t>(u16_le(frame, 130 + offset)) * 0.1f;
    data.temperature_c[1] = static_cast<int16_t>(u16_le(frame, 132 + offset)) * 0.1f;
    data.temperature_c[2] = static_cast<int16_t>(u16_le(frame, (new_32s ? 112 : 134) + offset)) * 0.1f;
    if (new_32s) data.temperature_c[3] = static_cast<int16_t>(u16_le(frame, 224 + offset)) * 0.1f;
    data.fault_code = u32_le(frame, 134 + offset);
    data.soc = frame[141 + offset];
    data.remaining_capacity_mah = u32_le(frame, 142 + offset);
    data.cycle_count = static_cast<uint16_t>(u32_le(frame, 150 + offset));
    data.charge_mos = frame[166 + offset] != 0;
    data.discharge_mos = frame[167 + offset] != 0;
    finish_cells(data);
    data.valid = data.soc <= 100 && data.total_voltage > 0;
    return data.valid;
}

bool parse_nw(const uint8_t* frame, size_t length, BmsData& data) {
    if (length < 32 || frame[0] != 0x4E || frame[1] != 0x57) return false;
    uint32_t sum = 0;
    for (size_t index = 0; index + 2 < length; ++index) sum += frame[index];
    const uint16_t expected = static_cast<uint16_t>(frame[length - 2]) << 8 | frame[length - 1];
    if (static_cast<uint16_t>(sum) != expected) {
        ESP_LOGW(TAG, "NW checksum mismatch");
        return false;
    }

    constexpr size_t cell_count_offset = 0x18;
    constexpr size_t cell_base_offset = 0x2C;
    constexpr size_t voltage_offset = 0x6B;
    constexpr size_t current_offset = 0x6D;
    constexpr size_t soc_offset = 0x71;
    constexpr size_t temperature_offset = 0x78;
    if (soc_offset >= length) return false;
    data.cell_count = std::min<uint16_t>(frame[cell_count_offset], APP_MAX_CELLS);
    if (cell_base_offset + data.cell_count * 2 <= length) {
        for (uint16_t index = 0; index < data.cell_count; ++index) {
            const size_t offset = cell_base_offset + index * 2;
            data.cell_voltage[index] =
                (static_cast<uint16_t>(frame[offset]) << 8 | frame[offset + 1]) * 0.001f;
        }
    } else data.cell_count = 0;
    if (voltage_offset + 1 < length)
        data.total_voltage = static_cast<int16_t>(frame[voltage_offset] << 8 | frame[voltage_offset + 1]) * 0.01f;
    if (current_offset + 1 < length)
        data.current = static_cast<int16_t>(frame[current_offset] << 8 | frame[current_offset + 1]) * 0.01f;
    if (temperature_offset + 1 < length)
        data.temperature_c[0] = static_cast<int16_t>(frame[temperature_offset] << 8 | frame[temperature_offset + 1]) * 0.1f;
    data.soc = frame[soc_offset];
    data.power = data.total_voltage * data.current;
    finish_cells(data);
    data.valid = data.soc <= 100 && data.total_voltage > 0;
    return data.valid;
}

void copy_field(char* output, size_t output_size, const uint8_t* input, size_t input_size) {
    size_t length = 0;
    while (length + 1 < output_size && length < input_size && input[length]) {
        output[length] = input[length] >= 32 && input[length] <= 126 ? input[length] : '?';
        ++length;
    }
    output[length] = '\0';
}
}

size_t jk_build_request(uint8_t* output, size_t capacity, uint8_t command) {
    if (!output || capacity < 20) return 0;
    std::memset(output, 0, 20);
    output[0] = 0xAA;
    output[1] = 0x55;
    output[2] = 0x90;
    output[3] = 0xEB;
    output[4] = command;
    for (size_t index = 0; index < 19; ++index) output[19] += output[index];
    return 20;
}

bool jk_parse_frame(const uint8_t* frame, size_t length, BmsData& output, JkFrameLayout layout) {
    if (!frame) return false;
    BmsData parsed;
    bool valid = false;
    if (length >= 4 && frame[0] == 0x55 && frame[1] == 0xAA && frame[2] == 0xEB && frame[3] == 0x90)
        valid = parse_jk_ble(frame, length, parsed, layout);
    else valid = parse_nw(frame, length, parsed);
    if (valid) output = parsed;
    return valid;
}

bool jk_parse_device_info(const uint8_t* frame, size_t length, JkDeviceInfo& output) {
    if (!frame || length < kLegacyFrameLength || frame[0] != 0x55 || frame[1] != 0xAA ||
        frame[2] != 0xEB || frame[3] != 0x90 || frame[4] != 0x03) return false;
    uint8_t checksum = 0;
    for (size_t index = 0; index < kLegacyFrameLength - 1; ++index) checksum += frame[index];
    if (checksum != frame[kLegacyFrameLength - 1]) return false;
    JkDeviceInfo parsed;
    copy_field(parsed.model, sizeof(parsed.model), frame + 6, 16);
    copy_field(parsed.hardware, sizeof(parsed.hardware), frame + 22, 8);
    copy_field(parsed.software, sizeof(parsed.software), frame + 30, 16);
    const int major = std::atoi(parsed.software);
    parsed.layout = major > 0 && major < 11 ? JkFrameLayout::LEGACY_24S : JkFrameLayout::NEW_32S;
    parsed.valid = true;
    output = parsed;
    return true;
}
