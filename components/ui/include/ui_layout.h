#pragma once

// Generated-compatible layout definition for tools/ui-editor/index.html.
// Keep data/behaviour in display.cpp; only geometry and font scales live here.
namespace UiLayout {

constexpr int SCREEN_W = 240;
constexpr int SCREEN_H = 320;
constexpr int CONTENT_LEFT = 8;
constexpr int CONTENT_RIGHT = 232;

constexpr int HEADER_H = 18;
constexpr int HEADER_DOT_X = 9;
constexpr int HEADER_DOT_Y = 9;
constexpr int HEADER_DOT_R = 2;
constexpr int HEADER_TITLE_X = 16;
constexpr int HEADER_TEXT_Y = 1;
constexpr int HEADER_ASCII_Y = 1;
constexpr int HEADER_RIGHT_X = 232;
constexpr int HEADER_TEXT_SIZE = 1;

constexpr int STATUS_X = 8;
constexpr int STATUS_Y = 31;
constexpr int STATUS_W = 42;
constexpr int STATUS_H = 18;
constexpr int STATUS_TEXT_Y = 32;
constexpr int STATUS_TEXT_SIZE = 1;

constexpr int POWER_VALUE_X = 8;
constexpr int POWER_VALUE_Y = 57;
constexpr int POWER_VALUE_SIZE = 5;
constexpr int POWER_UNIT_X = 8;
constexpr int POWER_UNIT_Y = 105;
constexpr int POWER_UNIT_W = 15;
constexpr int POWER_UNIT_H = 15;

constexpr int CHART_X = 100;
constexpr int CHART_Y = 25;
constexpr int CHART_W = 133;
constexpr int CHART_H = 95;
constexpr int CHART_RADIUS = 6;
constexpr int CHART_LABEL_RIGHT_INSET = 2;
constexpr int CHART_LABEL_TOP_INSET = 3;
constexpr int CHART_LABEL_BOTTOM_INSET = 9;

constexpr int POWER_DIVIDER_Y = 123;

constexpr int VOLTAGE_CENTER_X = 60;
constexpr int CURRENT_CENTER_X = 180;
constexpr int METRIC_LABEL_Y = 130;
constexpr int METRIC_LABEL_SIZE = 1;
constexpr int VOLTAGE_VALUE_RIGHT = 93;
constexpr int CURRENT_VALUE_RIGHT = 202;
constexpr int METRIC_VALUE_Y = 148;
constexpr int METRIC_VALUE_SIZE = 3;
constexpr int METRIC_UNIT_GAP = 4;
constexpr int METRIC_MIDDLE_X = 120;
constexpr int METRIC_MIDDLE_Y = 135;
constexpr int METRIC_MIDDLE_H = 36;
constexpr int METRIC_DIVIDER_Y = 181;

constexpr int SOC_LABEL_X = 8;
constexpr int SOC_LABEL_Y = 188;
constexpr int SOC_LABEL_SIZE = 1;
constexpr int SOC_BAR_X = 45;
constexpr int SOC_BAR_Y = 192;
constexpr int SOC_BAR_W = 134;
constexpr int SOC_BAR_H = 9;
constexpr int SOC_VALUE_RIGHT = 232;
constexpr int SOC_VALUE_Y = 187;
constexpr int SOC_VALUE_SIZE = 2;
constexpr int SOC_DIVIDER_Y = 211;

constexpr int TEMP_CENTER_X[3] = {45, 120, 195};
constexpr int TEMP_VALUE_RIGHT[3] = {60, 135, 210};
constexpr int TEMP_LABEL_Y = 217;
constexpr int TEMP_LABEL_SIZE = 1;
constexpr int TEMP_VALUE_Y = 236;
constexpr int TEMP_VALUE_SIZE = 2;
constexpr int TEMP_DEGREE_DX = 5;
constexpr int TEMP_DEGREE_Y = 238;
constexpr int TEMP_DEGREE_R = 2;
constexpr int TEMP_DIVIDER_Y = 255;

constexpr int BOTTOM_CENTER_X[3] = {45, 120, 195};
constexpr int BOTTOM_LABEL_Y = 263;
constexpr int BOTTOM_VALUE_Y = 278;
constexpr int BOTTOM_TEXT_SIZE = 1;

constexpr int PAGE_DOTS_Y = 306;
constexpr int PAGE_DOT_R = 3;
constexpr int PAGE_DOT_GAP = 9;

constexpr int DIVIDER_ALPHA = 2;

}  // namespace UiLayout

// Page 2: cell voltages plus battery summary. Kept separate from the main
// page so the cell grid can adapt between 16S and 24S packs.
namespace CellPageLayout {

constexpr int GRID_LEFT = 8;
constexpr int GRID_TOP = 24;
constexpr int GRID_RIGHT = 232;
constexpr int GRID_BOTTOM = 219;
constexpr int GRID_COLS = 4;
constexpr int GRID_GAP_X = 3;
constexpr int GRID_GAP_Y = 3;
constexpr int CELL_RADIUS = 5;

constexpr int SUMMARY_TOP = 225;
constexpr int SUMMARY_BOTTOM = 294;
constexpr int SUMMARY_DIVIDER_X1 = 64;
constexpr int SUMMARY_DIVIDER_X2 = 151;

constexpr int BATTERY_X = 11;
constexpr int BATTERY_Y = 241;
constexpr int BATTERY_W = 40;
constexpr int BATTERY_H = 23;
constexpr int BATTERY_TERMINAL_W = 4;
constexpr int BATTERY_TERMINAL_H = 9;
constexpr int BATTERY_STATE_CENTER_X = 32;
constexpr int BATTERY_STATE_Y = 271;

constexpr int CAPACITY_CENTER_X = 108;
constexpr int STATUS_CENTER_X = 192;
constexpr int SUMMARY_LABEL_Y = 232;
constexpr int SUMMARY_VALUE_Y = 253;
constexpr int SUMMARY_DETAIL_Y = 276;

}  // namespace CellPageLayout

namespace ConnectionPageLayout {

constexpr int ICON_X = 120;
constexpr int ICON_Y = 77;
constexpr int STATUS_Y = 118;
constexpr int DETAIL_Y = 145;
constexpr int DEVICE_X = 8;
constexpr int DEVICE_Y = 177;
constexpr int DEVICE_W = 224;
constexpr int DEVICE_H = 55;
constexpr int DEVICE_LABEL_X = 18;
constexpr int DEVICE_LABEL_Y = 187;
constexpr int DEVICE_VALUE_X = 18;
constexpr int DEVICE_VALUE_Y = 207;
constexpr int HINT_Y = 253;
constexpr int KEY_HINT_Y = 294;

}  // namespace ConnectionPageLayout

namespace SettingsPageLayout {

constexpr int CARD_X = 8;
constexpr int CARD_W = 224;
constexpr int CARD_H = 45;
constexpr int CARD_TOP = 29;
constexpr int CARD_GAP = 8;
constexpr int CARD_TEXT_Y = 14;
constexpr int CARD_LABEL_X = 18;
constexpr int CARD_VALUE_RIGHT = 222;

constexpr int DEVICE_X = 8;
constexpr int DEVICE_Y = 194;
constexpr int DEVICE_W = 224;
constexpr int DEVICE_H = 43;
constexpr int DEVICE_LABEL_X = 18;
constexpr int DEVICE_TEXT_X = 59;
constexpr int DEVICE_TEXT_Y = 207;

constexpr int PRIMARY_HINT_Y = 254;
constexpr int SECONDARY_HINT_Y = 276;
constexpr int FOOTER_Y = 303;

}  // namespace SettingsPageLayout

// GPS 仪表页：顶部大号地速 + 两行指标卡片。
namespace GpsPageLayout {

constexpr int SPEED_LABEL_Y = 26;        // “地速”标签
constexpr int SPEED_VALUE_Y = 44;        // 大号速度数字 (size 5)
constexpr int SPEED_VALUE_SIZE = 5;
constexpr int SPEED_UNIT_Y = 96;         // “km/h” 单位
constexpr int DIV1_Y = 122;              // 第一分隔线

constexpr int ROW1_LABEL_Y = 132;        // 最高 / 里程 / 卫星 标签
constexpr int ROW1_VALUE_Y = 152;        // 数值
constexpr int ROW1_VALUE_SIZE = 2;
constexpr int DIV2_Y = 188;              // 第二分隔线

constexpr int ROW2_LABEL_Y = 198;        // 海拔 / 航向 标签
constexpr int ROW2_VALUE_Y = 218;        // 数值
constexpr int ROW2_VALUE_SIZE = 2;
constexpr int DIV3_Y = 254;              // 第三分隔线

constexpr int STATUS_Y = 262;            // 定位状态行
constexpr int HINT_Y = 290;              // 操作提示

constexpr int COL_X[3] = {45, 120, 195}; // 三列指标中心
constexpr int COL2_X[2] = {70, 170};     // 两列指标中心

}  // namespace GpsPageLayout

// Wi-Fi 图片管理页：热点与网页连接信息。
namespace WifiPageLayout {

constexpr int CARD_X = 8;
constexpr int CARD_W = 224;
constexpr int CARD_TOP = 29;
constexpr int CARD_H = 44;
constexpr int CARD_GAP = 8;
constexpr int CARD_LABEL_X = 18;
constexpr int CARD_VALUE_X = 18;
constexpr int CARD_VALUE_Y = 50;

constexpr int INFO_TOP = 200;            // 说明区
constexpr int HINT_Y = 290;              // 操作提示

}  // namespace WifiPageLayout
