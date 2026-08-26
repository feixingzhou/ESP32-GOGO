#include <array>
#include <cstdint>
#include <cstring>

#include "jk_protocol.h"
#include "unity.h"

namespace {
constexpr std::size_t kFrameLength = 300;

void put_u16_le(std::array<uint8_t, kFrameLength>& frame, std::size_t offset,
                uint16_t value) {
    frame[offset] = value & 0xff;
    frame[offset + 1] = value >> 8;
}

void put_u32_le(std::array<uint8_t, kFrameLength>& frame, std::size_t offset,
                uint32_t value) {
    frame[offset] = value & 0xff;
    frame[offset + 1] = value >> 8;
    frame[offset + 2] = value >> 16;
    frame[offset + 3] = value >> 24;
}

void finish_checksum(std::array<uint8_t, kFrameLength>& frame) {
    uint8_t sum = 0;
    for (std::size_t index = 0; index + 1 < frame.size(); ++index) {
        sum += frame[index];
    }
    frame.back() = sum;
}

std::array<uint8_t, kFrameLength> status_fixture() {
    std::array<uint8_t, kFrameLength> frame{};
    frame[0] = 0x55;
    frame[1] = 0xaa;
    frame[2] = 0xeb;
    frame[3] = 0x90;
    frame[4] = 0x02;
    put_u16_le(frame, 6, 3301);
    put_u16_le(frame, 8, 3305);
    put_u16_le(frame, 10, 3298);
    put_u16_le(frame, 12, 3302);
    put_u16_le(frame, 144, 275);
    put_u32_le(frame, 150, 51200);
    put_u32_le(frame, 158, static_cast<uint32_t>(-12345));
    put_u16_le(frame, 162, 251);
    put_u16_le(frame, 164, 263);
    put_u32_le(frame, 166, 0x00000004);
    frame[173] = 78;
    put_u32_le(frame, 174, 86400);
    put_u32_le(frame, 182, 321);
    frame[198] = 1;
    frame[199] = 1;
    put_u16_le(frame, 256, 289);
    finish_checksum(frame);
    return frame;
}
}

TEST_CASE("JK 32S status reference frame parses", "[bms_protocol]") {
    const auto frame = status_fixture();
    BmsData data;
    TEST_ASSERT_TRUE(jk_parse_frame(frame.data(), frame.size(), data,
                                    JkFrameLayout::NEW_32S));
    TEST_ASSERT_TRUE(data.valid);
    TEST_ASSERT_EQUAL_UINT16(4, data.cell_count);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 51.2f, data.total_voltage);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -12.345f, data.current);
    TEST_ASSERT_EQUAL_UINT8(78, data.soc);
    TEST_ASSERT_EQUAL_UINT32(86400, data.remaining_capacity_mah);
    TEST_ASSERT_EQUAL_UINT16(321, data.cycle_count);
    TEST_ASSERT_TRUE(data.charge_mos);
    TEST_ASSERT_TRUE(data.discharge_mos);
    TEST_ASSERT_EQUAL_HEX32(0x00000004, data.fault_code);
    TEST_ASSERT_EQUAL_UINT8(2, data.min_cell_index);
    TEST_ASSERT_EQUAL_UINT8(1, data.max_cell_index);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 7.0f, data.cell_diff_mv);
}

TEST_CASE("JK checksum failure does not replace last good data", "[bms_protocol]") {
    auto frame = status_fixture();
    BmsData data;
    data.valid = true;
    data.soc = 44;
    frame.back() ^= 0x01;
    TEST_ASSERT_FALSE(jk_parse_frame(frame.data(), frame.size(), data,
                                     JkFrameLayout::NEW_32S));
    TEST_ASSERT_TRUE(data.valid);
    TEST_ASSERT_EQUAL_UINT8(44, data.soc);
}

TEST_CASE("JK device information selects 32S layout", "[bms_protocol]") {
    std::array<uint8_t, kFrameLength> frame{};
    frame[0] = 0x55;
    frame[1] = 0xaa;
    frame[2] = 0xeb;
    frame[3] = 0x90;
    frame[4] = 0x03;
    std::memcpy(frame.data() + 6, "JK-PB2A16S20P", 13);
    std::memcpy(frame.data() + 22, "V1.0", 4);
    std::memcpy(frame.data() + 30, "11.2", 4);
    finish_checksum(frame);

    JkDeviceInfo info;
    TEST_ASSERT_TRUE(jk_parse_device_info(frame.data(), frame.size(), info));
    TEST_ASSERT_TRUE(info.valid);
    TEST_ASSERT_EQUAL_STRING("JK-PB2A16S20P", info.model);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(JkFrameLayout::NEW_32S),
                          static_cast<int>(info.layout));
}
