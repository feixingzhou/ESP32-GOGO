#pragma once

// Forward declarations for page functions split out of app_ui.cpp.
// These live in ui_clock.cpp / ui_bms.cpp (included by app_ui.cpp).

WeatherIcon iconForCode(uint8_t code);
void addCloud(lv_obj_t* root, lv_color_t color, int y = 6);
void rebuildWeatherIcon(lv_obj_t* root, uint8_t weatherCode);
void makeFallbackMedia(uint8_t code);
void updateHomeWeatherMetrics(const ClockView& view, lv_obj_t* const* valueLabels,
                              lv_obj_t* const* titleLabels);
void rebuildLauncherIcon(lv_obj_t* root, uint8_t appId, lv_color_t color);
uint8_t launcherWrap(uint8_t value, int offset, uint8_t count);
void createHome();
void createRainPage();
void showRainPage(const ClockView& view);
void lvglUiShowClock(const ClockView& view, uint32_t weatherRevision);
lv_obj_t* legacyDivider(lv_obj_t* parent, int x, int y, int width, int height);
void updateBmsSocBar(bool valid, uint8_t soc);
void pushBmsPower(float power);
void drawBmsChart(bool valid);
void createBms();
bool hasRemainingCapacity(const UiBmsData& data);
void formatRemainingCapacity(const UiBmsData& data, char* output, size_t size);
bool formatChargeEta(const UiBmsData& data, char* output, size_t size);
void drawCellBattery(const UiBmsData* data);
void createCells();
void lvglUiShowBmsDetail(const UiBmsData* data, uint32_t bmsRevision);
void lvglUiShowCells(const UiBmsData* data);
