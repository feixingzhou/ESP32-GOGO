#include "app_ui.h"
#include "ui_layout.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>
#include <type_traits>

#include "display.h"

LV_FONT_DECLARE(lv_font_jkbms_12)
LV_FONT_DECLARE(lv_font_jkbms_16)
LV_FONT_DECLARE(lv_font_manrope_12)
LV_FONT_DECLARE(lv_font_manrope_20)
LV_FONT_DECLARE(lv_font_manrope_48)
LV_FONT_DECLARE(lv_font_manrope_72)
LV_FONT_DECLARE(lv_font_dashboard_time_48)
LV_FONT_DECLARE(lv_font_dashboard_speed_72)
LV_FONT_DECLARE(lv_font_dashboard_power_40)
LV_FONT_DECLARE(lv_font_dashboard_metric_20)
LV_FONT_DECLARE(lv_font_dashboard_label_12)
LV_FONT_DECLARE(lv_font_dashboard_small_10)
LV_FONT_DECLARE(lv_font_dashboard_micro_7)
LV_IMAGE_DECLARE(lv_image_dashboard_humidity);

struct LegacyClockView {
  bool valid = false;
  char timeText[8] = "--:--";
  char secondsText[4] = "--";
  char dateText[16] = "----.--.--";
  const char* weekdayText = "";
  const char* syncText = "";
  uint8_t second = 0;
  bool launcherVisible = false;
  const char* selectedAppName = "";
  const char* selectedAppSubtitle = "";
  uint8_t selectedAppIndex = 0;
  uint8_t enabledAppCount = 0;
  const char* launcherAppNames[APP_MAX_LAUNCHER_APPS] = {};
  uint8_t launcherAppIds[APP_MAX_LAUNCHER_APPS] = {};
  bool weatherOnline = false;
  bool weatherLive = false;
  float weatherTemperatureC = 0.0f;
  uint8_t weatherHumidity = 0;
  uint8_t weatherCode = 0;
  float weatherApparentC = 0.0f;
  float weatherWindSpeedKmh = 0.0f;
  float weatherWindGustKmh = 0.0f;
  float weatherPressureHpa = 0.0f;
  float weatherVisibilityKm = 0.0f;
  uint16_t weatherWindDirectionDeg = 0;
  uint8_t weatherCloudCover = 0;
  uint8_t weatherHourlyCount = 0;
  float weatherHourlyC[APP_WEATHER_HOURS]{};
  uint8_t weatherHourlyHumidity[APP_WEATHER_HOURS]{};
  const char* weatherDistrict = "";
  const char* weatherText = "";
  bool wifiConnected = false;
  bool gpsActive = false;
};

struct LegacyBmsData {
  bool valid = false;
  float totalVoltage = 0.0f;
  float current = 0.0f;
  float power = 0.0f;
  uint8_t soc = 0;
  uint16_t cellCount = 0;
  float cellVoltage[24]{};
  float minCell = 0.0f;
  float maxCell = 0.0f;
  uint8_t minCellIdx = 0;
  uint8_t maxCellIdx = 0;
  float cellDiff = 0.0f;
  float temp[4]{};
  bool chargeMOS = false;
  bool dischargeMOS = false;
  uint32_t remainingCapacity = 0;
  uint16_t cycleCount = 0;
  uint32_t faultCode = 0;
};

struct LegacyGpsState {
  bool valid = false;
  bool speedValid = false;
  bool detailsValid = false;
  float speedKmh = 0.0f;
  float maxSpeedKmh = 0.0f;
  float tripKm = 0.0f;
  float headingDeg = 0.0f;
  float altitudeM = 0.0f;
  uint8_t satellites = 0;
  uint16_t hdopX10 = 0;
  bool hasFix = false;
  double latitude = 0.0;
  double longitude = 0.0;
};

struct LegacySettingsMenuItem {
  const char* label;
  const char* value;
  bool action;
};

#define ClockView LegacyClockView
#define BmsData LegacyBmsData
#define GpsState LegacyGpsState
#define SettingsMenuItem LegacySettingsMenuItem

namespace {

const char* TAG = "app_ui";

template <typename T, typename Low, typename High>
std::common_type_t<T, Low, High> constrain(T value, Low low, High high) {
  using Common = std::common_type_t<T, Low, High>;
  return std::clamp(static_cast<Common>(value), static_cast<Common>(low),
                    static_cast<Common>(high));
}

uint32_t millis() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

bool runtimeWifiConnected = false;
GpsState runtimeGps;

bool wifiStaConnected() { return runtimeWifiConnected; }
const GpsState& gpsGetState() { return runtimeGps; }

constexpr int16_t SCREEN_W = 240;
constexpr int16_t SCREEN_H = 320;
constexpr int16_t MEDIA_W = 230;
constexpr int16_t MEDIA_H = 164;
constexpr int16_t TEMP_CHART_W = 228;
constexpr int16_t TEMP_CHART_H = 114;
// Leave a 2px margin on the right of Canvas charts.  A full-width opaque
// canvas otherwise paints over the rounded panel's right-hand border.
constexpr int16_t POWER_CHART_W = 220;
constexpr int16_t POWER_CHART_H = 106;
constexpr uint8_t POWER_HISTORY_POINTS = 60;
constexpr int16_t BMS_CHART_W = 133;
constexpr int16_t BMS_CHART_H = 95;
constexpr uint8_t BMS_HISTORY_POINTS = 134;
constexpr int16_t BMS_SOC_W = 134;
constexpr int16_t BMS_SOC_H = 9;
constexpr int16_t CELL_BATTERY_W = 34;
constexpr int16_t CELL_BATTERY_H = 17;

// Keep palette constants as packed RGB values.  With -O2, passing a
// three-byte constexpr lv_color_t can make GCC place the temporary in the
// instruction-mapped flash range (0x420...), which is not data-readable on
// ESP32-S3.  The conversion deliberately goes through LVGL's out-of-line
// helper so every caller receives the color value in registers/stack.
struct UiColor {
  uint32_t rgb;
  constexpr explicit UiColor(uint32_t value) : rgb(value) {}
  operator lv_color_t() const { return lv_color_hex(rgb); }
};

constexpr UiColor C_BG{0x050505};
constexpr UiColor C_CARD{0x0B0B0C};
constexpr UiColor C_CARD_ALT{0x13171C};
constexpr UiColor C_WHITE{0xF6F6F7};
constexpr UiColor C_DIM{0x919199};
constexpr UiColor C_FAINT{0x2E2E32};
constexpr UiColor C_GREEN{0x00E84A};
constexpr UiColor C_YELLOW{0xFFD600};
constexpr UiColor C_ORANGE{0xFF590F};
constexpr UiColor C_RED{0xFF241A};
constexpr UiColor C_BLUE{0x1C8FFF};
constexpr UiColor C_DOT_INACTIVE{0x6E6E6E};

enum class Page : uint8_t { NONE, HOME, INSTRUMENT, BMS, CELLS, GPS, SETTINGS, NAS };
enum class WeatherIcon : uint8_t {
  SUN, PARTLY, CLOUD, FOG, DRIZZLE, RAIN, SNOW, SHOWERS, SNOW_SHOWERS, THUNDER
};

bool ready = false;
Page activePage = Page::NONE;

// These live on lv_layer_top(), rather than on an individual screen, so page
// changes never make the physical-button feedback disappear mid-press.
lv_obj_t* keyHoldOverlay = nullptr;
lv_obj_t* keyHoldBar = nullptr;
lv_obj_t* keyHoldHead = nullptr;
lv_obj_t* keyHoldLongMark = nullptr;
bool keyHoldVisible = false;
int32_t keyHoldValue = -1;
int32_t keyHoldLongValue = 0;

struct HomeUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* statusWifi = nullptr;
  lv_obj_t* statusGps = nullptr;
  lv_obj_t* statusBle = nullptr;
  lv_obj_t* statusText = nullptr;
  lv_obj_t* statusDot = nullptr;
  lv_obj_t* mediaPanel = nullptr;
  lv_obj_t* media = nullptr;
  lv_obj_t* time = nullptr;
  lv_obj_t* location = nullptr;
  lv_obj_t* weatherIcon = nullptr;
  lv_obj_t* temperature = nullptr;
  lv_obj_t* temperatureUnit = nullptr;
  lv_obj_t* humidityIcon = nullptr;
  lv_obj_t* humidity = nullptr;
  lv_obj_t* humidityUnit = nullptr;
  lv_obj_t* chartPanel = nullptr;
  lv_obj_t* chart = nullptr;
  lv_obj_t* weatherMetricValue[6]{};
  lv_obj_t* weatherMetricTitle[6]{};
  // Retained for the dormant legacy chart renderer; the home page now uses
  // the six weather metrics below instead.
  lv_obj_t* chartValue[5]{};
  lv_obj_t* chartTime[5]{};
  lv_obj_t* launcher = nullptr;
  lv_obj_t* launcherRow[3]{};
  lv_obj_t* launcherIcon[3]{};
  lv_obj_t* launcherName[3]{};
  lv_obj_t* launcherHint[3]{};
  uint16_t* mediaPixels = nullptr;
  uint16_t* chartPixels = nullptr;
  uint8_t mediaCode = 0xFF;
  uint8_t iconCode = 0xFF;
  bool launcherVisible = false;
  uint8_t launcherSelected = 0xFF;
  bool weatherVisible = false;
} home;

struct InstrumentUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* statusWifi = nullptr;
  lv_obj_t* statusBle = nullptr;
  lv_obj_t* statusGps = nullptr;
  lv_obj_t* speed = nullptr;
  lv_obj_t* speedUnit = nullptr;
  lv_obj_t* voltage = nullptr;
  lv_obj_t* voltageUnit = nullptr;
  lv_obj_t* power = nullptr;
  lv_obj_t* powerUnit = nullptr;
  lv_obj_t* chartPanel = nullptr;
  lv_obj_t* chart = nullptr;
  lv_obj_t* current = nullptr;
  lv_obj_t* currentUnit = nullptr;
  lv_obj_t* soc = nullptr;
  lv_obj_t* socUnit = nullptr;
  lv_obj_t* cellDiff = nullptr;
  lv_obj_t* cellDiffUnit = nullptr;
  lv_obj_t* batteryValue = nullptr;
  lv_obj_t* batteryBar = nullptr;
  uint16_t* chartPixels = nullptr;
  float history[POWER_HISTORY_POINTS]{};
  uint8_t historyCount = 0;
  uint32_t lastSampleRevision = 0;
} instrument;

struct BmsUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* headerStatus = nullptr;
  lv_obj_t* statusWifi = nullptr;
  lv_obj_t* statusGps = nullptr;
  lv_obj_t* statusBle = nullptr;
  lv_obj_t* statePanel = nullptr;
  lv_obj_t* state = nullptr;
  lv_obj_t* totalVoltage = nullptr;
  lv_obj_t* totalVoltageUnit = nullptr;
  lv_obj_t* current = nullptr;
  lv_obj_t* currentUnit = nullptr;
  lv_obj_t* power = nullptr;
  lv_obj_t* soc = nullptr;
  lv_obj_t* socUnit = nullptr;
  lv_obj_t* socBar = nullptr;
  lv_obj_t* chartPanel = nullptr;
  lv_obj_t* chart = nullptr;
  lv_obj_t* temp[3]{};
  lv_obj_t* bottomTitle[3]{};
  lv_obj_t* bottomValue[3]{};
  uint16_t* chartPixels = nullptr;
  uint16_t* socPixels = nullptr;
  float history[BMS_HISTORY_POINTS]{};
  uint8_t historyCount = 0;
  uint32_t lastSampleRevision = 0;
} bmsUi;

struct CellsUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* count = nullptr;
  lv_obj_t* card[24]{};
  lv_obj_t* number[24]{};
  lv_obj_t* cell[24]{};
  lv_obj_t* battery = nullptr;
  lv_obj_t* batteryOutline = nullptr;
  lv_obj_t* batteryTerminal = nullptr;
  lv_obj_t* batteryCanvas = nullptr;
  lv_obj_t* state = nullptr;
  lv_obj_t* soc = nullptr;
  lv_obj_t* capacity = nullptr;
  lv_obj_t* eta = nullptr;
  lv_obj_t* chargeCurrent = nullptr;
  uint16_t* batteryPixels = nullptr;
  uint8_t layoutCellCount = 0;
} cellsUi;

struct GpsUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* speed = nullptr;
  lv_obj_t* satellites = nullptr;
  lv_obj_t* hdop = nullptr;
  lv_obj_t* altitude = nullptr;
  lv_obj_t* heading = nullptr;
  lv_obj_t* coordinates = nullptr;
  lv_obj_t* trip = nullptr;
  lv_obj_t* maxSpeed = nullptr;
  lv_obj_t* state = nullptr;
} gpsUi;

struct SettingsUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* rows[6]{};
  lv_obj_t* labels[6]{};
  lv_obj_t* values[6]{};
  lv_obj_t* wifi = nullptr;
  lv_obj_t* ap = nullptr;
} settingsUi;

constexpr uint16_t rgb565(uint8_t red, uint8_t green, uint8_t blue) {
  return (uint16_t(red & 0xF8) << 8) |
         (uint16_t(green & 0xFC) << 3) | (blue >> 3);
}

uint16_t blend565(uint16_t background, uint16_t foreground, uint8_t alpha) {
  const uint16_t inverse = 255 - alpha;
  const uint8_t br = ((background >> 11) & 0x1F) << 3;
  const uint8_t bg = ((background >> 5) & 0x3F) << 2;
  const uint8_t bb = (background & 0x1F) << 3;
  const uint8_t fr = ((foreground >> 11) & 0x1F) << 3;
  const uint8_t fg = ((foreground >> 5) & 0x3F) << 2;
  const uint8_t fb = (foreground & 0x1F) << 3;
  return rgb565((fr * alpha + br * inverse) / 255,
                (fg * alpha + bg * inverse) / 255,
                (fb * alpha + bb * inverse) / 255);
}

uint16_t lerp565(uint16_t a, uint16_t b, float amount) {
  amount = constrain(amount, 0.0f, 1.0f);
  const uint8_t ar = ((a >> 11) & 0x1F) << 3;
  const uint8_t ag = ((a >> 5) & 0x3F) << 2;
  const uint8_t ab = (a & 0x1F) << 3;
  const uint8_t br = ((b >> 11) & 0x1F) << 3;
  const uint8_t bg = ((b >> 5) & 0x3F) << 2;
  const uint8_t bb = (b & 0x1F) << 3;
  return rgb565(ar + (br - ar) * amount,
                ag + (bg - ag) * amount,
                ab + (bb - ab) * amount);
}

// Implemented with the shared canvas primitives below.  Keep declarations
// here because the dashboard renderers appear before those primitives.
void drawSoftLine(uint16_t* pixels, int width, int height, float x0, float y0,
                  float x1, float y1, uint16_t color);
void drawSmoothCurve(uint16_t* pixels, int width, int height, const int* xs,
                     const int* ys, uint8_t count, uint16_t color);
void drawCurveShadow(uint16_t* pixels, int width, int height, const int* xs,
                     const int* ys, uint8_t count, int baseline,
                     uint16_t color, uint8_t peakAlpha = 62);

uint16_t hsv565(float hue, float saturation = 1.0f, float value = 1.0f) {
  hue = fmodf(hue, 360.0f);
  if (hue < 0.0f) hue += 360.0f;
  saturation = constrain(saturation, 0.0f, 1.0f);
  value = constrain(value, 0.0f, 1.0f);
  const float chroma = value * saturation;
  const float section = hue / 60.0f;
  const float x = chroma * (1.0f - fabsf(fmodf(section, 2.0f) - 1.0f));
  float red = 0.0f, green = 0.0f, blue = 0.0f;
  if (section < 1.0f) { red = chroma; green = x; }
  else if (section < 2.0f) { red = x; green = chroma; }
  else if (section < 3.0f) { green = chroma; blue = x; }
  else if (section < 4.0f) { green = x; blue = chroma; }
  else if (section < 5.0f) { red = x; blue = chroma; }
  else { red = chroma; blue = x; }
  const float match = value - chroma;
  return rgb565(lroundf((red + match) * 255.0f),
                lroundf((green + match) * 255.0f),
                lroundf((blue + match) * 255.0f));
}

uint16_t temperatureColor(float celsius) {
  // Hue interpolation, rather than RGB interpolation, is important here:
  // direct green->red RGB blending crosses muddy olive and is exactly why the
  // first hardware build looked desaturated next to the gallery mock-up.
  if (celsius <= -10.0f) return hsv565(226.0f, 1.0f, 0.34f);
  if (celsius < 6.0f) {
    const float t = (celsius + 10.0f) / 16.0f;
    return hsv565(226.0f - 6.0f * t, 1.0f, 0.34f + 0.66f * t);
  }
  if (celsius < 20.0f) {
    const float t = (celsius - 6.0f) / 14.0f;
    return hsv565(220.0f - 98.0f * t);
  }
  if (celsius < 34.0f) {
    const float t = (celsius - 20.0f) / 14.0f;
    return hsv565(122.0f * (1.0f - t));
  }
  if (celsius < 40.0f) {
    return hsv565(0.0f, 1.0f, 1.0f - 0.72f * ((celsius - 34.0f) / 6.0f));
  }
  return hsv565(0.0f, 1.0f, 0.28f);
}

uint16_t powerColor(float watts) {
  const float magnitude = fabsf(watts);
  if (magnitude <= 1500.0f) {
    return hsv565(122.0f * (1.0f - magnitude / 1500.0f));
  }
  return hsv565(0.0f, 1.0f,
                1.0f - 0.72f * constrain((magnitude - 1500.0f) / 700.0f,
                                          0.0f, 1.0f));
}

uint16_t socGradient565(float level) {
  level = constrain(level, 0.0f, 1.0f);
  const uint8_t red = level <= 0.5f
      ? 255 : static_cast<uint8_t>((1.0f - level) * 510.0f);
  const uint8_t green = level <= 0.5f
      ? static_cast<uint8_t>(level * 510.0f) : 255;
  return rgb565(red, green, 0);
}

lv_color_t socGradientLv(float level) {
  level = constrain(level, 0.0f, 1.0f);
  const uint8_t red = level <= 0.5f
      ? 255 : static_cast<uint8_t>((1.0f - level) * 510.0f);
  const uint8_t green = level <= 0.5f
      ? static_cast<uint8_t>(level * 510.0f) : 255;
  return lv_color_make(red, green, 0);
}

void bmsGradientRgb(float level, uint8_t& red, uint8_t& green, uint8_t& blue) {
  level = constrain(level, 0.0f, 1.0f);
  static constexpr float stops[4] = {0.0f, 0.40f, 0.625f, 1.0f};
  static constexpr uint8_t reds[4] = {255, 255, 0, 0};
  static constexpr uint8_t greens[4] = {59, 235, 230, 230};
  static constexpr uint8_t blues[4] = {48, 59, 0, 0};
  for (uint8_t i = 0; i < 3; ++i) {
    if (level <= stops[i + 1]) {
      const float amount = (level - stops[i]) / (stops[i + 1] - stops[i]);
      red = reds[i] + (reds[i + 1] - reds[i]) * amount;
      green = greens[i] + (greens[i + 1] - greens[i]) * amount;
      blue = blues[i] + (blues[i + 1] - blues[i]) * amount;
      return;
    }
  }
  red = reds[3];
  green = greens[3];
  blue = blues[3];
}

uint16_t bmsGradientColor(float level, bool dimmed = false) {
  uint8_t red = 0, green = 0, blue = 0;
  bmsGradientRgb(level, red, green, blue);
  if (!dimmed) return rgb565(red, green, blue);
  static constexpr float stops[4] = {0.0f, 0.40f, 0.625f, 1.0f};
  static constexpr float alpha[4] = {0.36f, 0.25f, 0.21f, 0.15f};
  float opacity = alpha[3];
  for (uint8_t i = 0; i < 3; ++i) {
    if (level <= stops[i + 1]) {
      const float amount = (level - stops[i]) / (stops[i + 1] - stops[i]);
      opacity = alpha[i] + (alpha[i + 1] - alpha[i]) * amount;
      break;
    }
  }
  return rgb565(red * opacity, green * opacity, blue * opacity);
}

uint16_t powerChartColor(float power, bool dimmed = false) {
  const float value = constrain(power, -2200.0f, 1500.0f);
  uint8_t red = 246, green = 246, blue = 247;  // zero = white
  if (value <= -1600.0f) {
    const float t = (-value - 1600.0f) / 600.0f;
    red = 255; green = static_cast<uint8_t>(214 * (1.0f - t)); blue = 0;
  } else if (value <= -800.0f) {
    const float t = (-value - 800.0f) / 800.0f;
    red = static_cast<uint8_t>(255 * t);
    green = static_cast<uint8_t>(232 + (214 - 232) * t); blue = 0;
  } else if (value < 0.0f) {
    const float t = -value / 800.0f;
    red = static_cast<uint8_t>(246 * (1.0f - t));
    green = static_cast<uint8_t>(246 + (232 - 246) * t);
    blue = static_cast<uint8_t>(247 * (1.0f - t));
  } else {
    const float t = value / 1500.0f;
    red = static_cast<uint8_t>(246 + (28 - 246) * t);
    green = static_cast<uint8_t>(246 + (143 - 246) * t);
    blue = static_cast<uint8_t>(247 + (255 - 247) * t);
  }
  const float opacity = dimmed ? 0.28f : 1.0f;
  return rgb565(red * opacity, green * opacity, blue * opacity);
}

void* allocPsram(size_t bytes) {
  void* memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return memory ? memory : malloc(bytes);
}

uint16_t* allocCanvasPixels(size_t width, size_t height, const char* name) {
  const size_t bytes = width * height * sizeof(uint16_t);
  auto* pixels = static_cast<uint16_t*>(allocPsram(bytes));
  if (!pixels) {
    ESP_LOGE(TAG, "cannot allocate %s canvas (%u bytes)", name,
             static_cast<unsigned>(bytes));
  }
  return pixels;
}

lv_obj_t* createScreen() {
  lv_obj_t* screen = lv_obj_create(nullptr);
  lv_obj_remove_style_all(screen);
  lv_obj_set_size(screen, SCREEN_W, SCREEN_H);
  lv_obj_set_style_bg_color(screen, C_BG, 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
  lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
  return screen;
}

lv_obj_t* createPanel(lv_obj_t* parent, int x, int y, int w, int h, int radius = 12) {
  lv_obj_t* panel = lv_obj_create(parent);
  lv_obj_remove_style_all(panel);
  lv_obj_set_pos(panel, x, y);
  lv_obj_set_size(panel, w, h);
  lv_obj_set_style_bg_color(panel, C_CARD, 0);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(panel, radius, 0);
  lv_obj_set_style_border_width(panel, 1, 0);
  lv_obj_set_style_border_color(panel, C_FAINT, 0);
  lv_obj_set_style_border_opa(panel, LV_OPA_COVER, 0);
  lv_obj_set_style_clip_corner(panel, true, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
  return panel;
}

lv_obj_t* createLabel(lv_obj_t* parent, const lv_font_t* font, lv_color_t color,
                      int x, int y, int w = LV_SIZE_CONTENT,
                      lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
  lv_obj_t* label = lv_label_create(parent);
  lv_obj_set_pos(label, x, y);
  if (w != LV_SIZE_CONTENT) {
    // Every field is a fixed, single-line LVGL box.  This prevents changing
    // values, CJK place names, or units from wrapping and moving nearby UI.
    lv_obj_set_size(label, w, font->line_height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
  }
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, color, 0);
  lv_obj_set_style_text_align(label, align, 0);
  lv_obj_set_style_text_letter_space(label, 0, 0);
  lv_label_set_text(label, "");
  return label;
}

// LVGL's own printf deliberately has floating-point support disabled in this
// firmware. Use newlib's formatter for live decimal values, then pass LVGL a
// finished string so formats such as "%.1f" never degrade to a literal "f".
void setLabelPrintf(lv_obj_t* label, const char* format, ...) {
  char text[96];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  lv_label_set_text(label, text);
}

void formatNetworkRate(char* text, size_t textSize, uint32_t bytesPerSecond) {
  constexpr uint32_t kKilobyte = 1024;
  constexpr uint32_t kMegabyte = 1024 * 1024;
  if (bytesPerSecond >= kMegabyte) {
    std::snprintf(text, textSize, "%.1f MB/s",
                  static_cast<float>(bytesPerSecond) / kMegabyte);
  } else if (bytesPerSecond >= kKilobyte) {
    std::snprintf(text, textSize, "%.1f KB/s",
                  static_cast<float>(bytesPerSecond) / kKilobyte);
  } else {
    std::snprintf(text, textSize, "%lu B/s",
                  static_cast<unsigned long>(bytesPerSecond));
  }
}

uint32_t nextUtf8Codepoint(const char*& text) {
  const uint8_t first = static_cast<uint8_t>(*text++);
  if (first < 0x80) return first;
  uint32_t codepoint = 0;
  uint8_t continuation = 0;
  if ((first & 0xE0) == 0xC0) { codepoint = first & 0x1F; continuation = 1; }
  else if ((first & 0xF0) == 0xE0) { codepoint = first & 0x0F; continuation = 2; }
  else if ((first & 0xF8) == 0xF0) { codepoint = first & 0x07; continuation = 3; }
  else return '?';
  while (continuation-- && *text) {
    const uint8_t byte = static_cast<uint8_t>(*text++);
    if ((byte & 0xC0) != 0x80) return '?';
    codepoint = (codepoint << 6) | (byte & 0x3F);
  }
  return codepoint;
}

bool uiFontSupports(const char* text) {
  if (!text) return false;
  while (*text) {
    const uint32_t codepoint = nextUtf8Codepoint(text);
    if (codepoint == '\n' || codepoint == '\r' || codepoint == '\t') continue;
    lv_font_glyph_dsc_t descriptor{};
    if (!lv_font_get_glyph_dsc(&lv_font_jkbms_16, &descriptor, codepoint, 0)) {
      return false;
    }
  }
  return true;
}

void addPageDots(lv_obj_t* parent, uint8_t selected, uint8_t count = 4) {
  // Keep the indicator centered regardless of an application's page count.
  const int span = count > 0 ? (count - 1) * 15 + 8 : 0;
  const int start = (SCREEN_W - span) / 2;
  for (uint8_t i = 0; i < count; ++i) {
    lv_obj_t* dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    lv_obj_set_pos(dot, start + i * 15, i == selected ? 307 : 308);
    lv_obj_set_size(dot, i == selected ? 8 : 6, i == selected ? 8 : 6);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, i == selected ? C_WHITE : C_DOT_INACTIVE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
  }
}

void loadPage(lv_obj_t* screen, Page page) {
  // NAS has three physical screens under one AppPage. Do not suppress their
  // transition merely because the logical page category is unchanged.
  if (activePage == page && lv_screen_active() == screen) return;
  // The cell page has a dense 24-card grid. Rendering two full screens during
  // a slide animation can hold the LVGL task long enough to starve IDLE1.
  if (page == Page::CELLS) {
    lv_screen_load(screen);
    activePage = page;
    return;
  }
  const lv_screen_load_anim_t animation =
      page == Page::HOME ? LV_SCR_LOAD_ANIM_FADE_IN : LV_SCR_LOAD_ANIM_MOVE_LEFT;
  lv_screen_load_anim(screen, animation, page == Page::HOME ? 160 : 190, 0, false);
  activePage = page;
}

void animateY(lv_obj_t* object, int32_t y) {
  lv_anim_t animation;
  lv_anim_init(&animation);
  lv_anim_set_var(&animation, object);
  lv_anim_set_values(&animation, lv_obj_get_y(object), y);
  lv_anim_set_duration(&animation, 180);
  lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&animation, [](void* target, int32_t value) {
    lv_obj_set_y(static_cast<lv_obj_t*>(target), value);
  });
  lv_anim_start(&animation);
}

float keyHoldEaseOut(float time) {
  // A restrained ease-out: visibly quicker at the beginning but not so fast
  // that the 0.8 s long-press marker is crossed before it feels believable.
  // cubic-bezier(.30, .70, .55, 1)
  time = constrain(time, 0.0f, 1.0f);
  float low = 0.0f;
  float high = 1.0f;
  for (int iteration = 0; iteration < 16; ++iteration) {
    const float u = (low + high) * 0.5f;
    const float inverse = 1.0f - u;
    const float x = 3.0f * inverse * inverse * u * 0.30f +
                    3.0f * inverse * u * u * 0.55f + u * u * u;
    if (x < time) low = u;
    else high = u;
  }
  const float u = (low + high) * 0.5f;
  const float inverse = 1.0f - u;
  return 3.0f * inverse * inverse * u * 0.70f +
         3.0f * inverse * u * u + u * u * u;
}

int32_t keyHoldAnimationPath(const lv_anim_t* animation) {
  const float time = animation->duration > 0
      ? animation->act_time / static_cast<float>(animation->duration) : 1.0f;
  return static_cast<int32_t>(keyHoldEaseOut(time) * 1000.0f + 0.5f);
}

void setKeyHoldValue(void*, int32_t value) {
  if (!keyHoldBar) return;
  value = std::clamp<int32_t>(value, 0, 1000);
  lv_bar_set_value(keyHoldBar, value, LV_ANIM_OFF);
  lv_obj_set_x(keyHoldHead, (value * 219) / 1000);
  if (value > 0) lv_obj_clear_flag(keyHoldHead, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(keyHoldHead, LV_OBJ_FLAG_HIDDEN);
  const bool long_press = value >= keyHoldLongValue;
  lv_obj_set_style_bg_color(keyHoldLongMark, long_press ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_bg_color(keyHoldBar, value >= 1000 ? C_RED :
                            (long_press ? C_ORANGE : C_GREEN), LV_PART_INDICATOR);
  keyHoldValue = value;
}

void createKeyHoldIndicator() {
  if (keyHoldOverlay) return;
  // Matches the old UI geometry: x=10, y=313, 220x4 px track, with a 1 px
  // head and a 0.8 s long-press marker.  It is deliberately a bar, not an arc.
  keyHoldOverlay = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(keyHoldOverlay);
  lv_obj_set_pos(keyHoldOverlay, 10, 311);
  lv_obj_set_size(keyHoldOverlay, 220, 8);
  lv_obj_clear_flag(keyHoldOverlay, LV_OBJ_FLAG_CLICKABLE);

  keyHoldBar = lv_bar_create(keyHoldOverlay);
  lv_obj_set_pos(keyHoldBar, 0, 2);
  lv_obj_set_size(keyHoldBar, 220, 4);
  lv_bar_set_range(keyHoldBar, 0, 1000);
  lv_bar_set_value(keyHoldBar, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(keyHoldBar, C_CARD_ALT, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(keyHoldBar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(keyHoldBar, 2, LV_PART_MAIN);
  lv_obj_set_style_bg_color(keyHoldBar, C_GREEN, LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(keyHoldBar, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_obj_set_style_radius(keyHoldBar, 2, LV_PART_INDICATOR);

  keyHoldHead = lv_obj_create(keyHoldOverlay);
  lv_obj_remove_style_all(keyHoldHead);
  lv_obj_set_pos(keyHoldHead, 0, 0);
  lv_obj_set_size(keyHoldHead, 1, 8);
  lv_obj_set_style_bg_color(keyHoldHead, C_WHITE, 0);
  lv_obj_set_style_bg_opa(keyHoldHead, LV_OPA_COVER, 0);
  keyHoldLongMark = lv_obj_create(keyHoldOverlay);
  lv_obj_remove_style_all(keyHoldLongMark);
  lv_obj_set_pos(keyHoldLongMark, 70, 1);
  lv_obj_set_size(keyHoldLongMark, 1, 6);
  lv_obj_set_style_bg_color(keyHoldLongMark, C_FAINT, 0);
  lv_obj_set_style_bg_opa(keyHoldLongMark, LV_OPA_COVER, 0);
  lv_obj_add_flag(keyHoldHead, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(keyHoldOverlay, LV_OBJ_FLAG_HIDDEN);
}

void fillCanvas(uint16_t* pixels, int width, int height, uint16_t color) {
  if (!pixels) return;
  std::fill(pixels, pixels + width * height, color);
}

void setPixel(uint16_t* pixels, int width, int height, int x, int y, uint16_t color) {
  if (!pixels || x < 0 || y < 0 || x >= width || y >= height) return;
  pixels[y * width + x] = color;
}

void drawLine(uint16_t* pixels, int width, int height,
              int x0, int y0, int x1, int y1, uint16_t color, uint8_t thickness = 1) {
  const int dx = abs(x1 - x0);
  const int sx = x0 < x1 ? 1 : -1;
  const int dy = -abs(y1 - y0);
  const int sy = y0 < y1 ? 1 : -1;
  int error = dx + dy;
  while (true) {
    for (int yy = -(thickness / 2); yy <= thickness / 2; ++yy) {
      for (int xx = -(thickness / 2); xx <= thickness / 2; ++xx) {
        setPixel(pixels, width, height, x0 + xx, y0 + yy, color);
      }
    }
    if (x0 == x1 && y0 == y1) break;
    const int twice = error * 2;
    if (twice >= dy) { error += dy; x0 += sx; }
    if (twice <= dx) { error += dx; y0 += sy; }
  }
}

WeatherIcon iconForCode(uint8_t code) {
  if (code == 0) return WeatherIcon::SUN;
  if (code <= 2) return WeatherIcon::PARTLY;
  if (code == 3) return WeatherIcon::CLOUD;
  if (code <= 48) return WeatherIcon::FOG;
  if (code <= 57) return WeatherIcon::DRIZZLE;
  if (code <= 67) return WeatherIcon::RAIN;
  if (code <= 77) return WeatherIcon::SNOW;
  if (code <= 82) return WeatherIcon::SHOWERS;
  if (code <= 86) return WeatherIcon::SNOW_SHOWERS;
  return WeatherIcon::THUNDER;
}

const char* mediaForCode(uint8_t code) {
  if (code == 0) return "sunny";
  if (code <= 3) return "cloudy";
  if (code <= 48) return "fog";
  if (code <= 67 || (code >= 80 && code <= 82)) return "rain";
  if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) return "snow";
  return "thunder";
}

lv_obj_t* iconPart(lv_obj_t* parent, int x, int y, int w, int h,
                   lv_color_t color, int radius = LV_RADIUS_CIRCLE) {
  lv_obj_t* part = lv_obj_create(parent);
  lv_obj_remove_style_all(part);
  lv_obj_set_pos(part, x, y);
  lv_obj_set_size(part, w, h);
  lv_obj_set_style_bg_color(part, color, 0);
  lv_obj_set_style_bg_opa(part, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(part, radius, 0);
  return part;
}

void addCloud(lv_obj_t* root, lv_color_t color, int y = 6) {
  iconPart(root, 2, y + 5, 16, 8, color, 4);
  iconPart(root, 4, y + 2, 8, 8, color);
  iconPart(root, 9, y, 8, 9, color);
}

void rebuildWeatherIcon(lv_obj_t* root, uint8_t weatherCode) {
  if (!root) return;
  lv_obj_clean(root);
  const WeatherIcon icon = iconForCode(weatherCode);
  if (icon == WeatherIcon::SUN || icon == WeatherIcon::PARTLY) {
    iconPart(root, 2, 3, 10, 10, C_YELLOW);
    iconPart(root, 6, 0, 2, 2, C_YELLOW, 1);
    iconPart(root, 0, 7, 2, 2, C_YELLOW, 1);
  }
  if (icon == WeatherIcon::PARTLY) addCloud(root, C_WHITE, 7);
  if (icon == WeatherIcon::CLOUD) addCloud(root, C_WHITE, 4);
  if (icon == WeatherIcon::FOG) {
    iconPart(root, 1, 5, 17, 2, C_DIM, 1);
    iconPart(root, 4, 10, 15, 2, C_WHITE, 1);
    iconPart(root, 1, 15, 14, 2, C_DIM, 1);
  }
  if (icon == WeatherIcon::DRIZZLE || icon == WeatherIcon::RAIN ||
      icon == WeatherIcon::SHOWERS || icon == WeatherIcon::SNOW ||
      icon == WeatherIcon::SNOW_SHOWERS || icon == WeatherIcon::THUNDER) {
    addCloud(root, C_WHITE, 0);
  }
  if (icon == WeatherIcon::DRIZZLE) {
    iconPart(root, 5, 15, 2, 3, C_BLUE, 1);
    iconPart(root, 12, 16, 2, 3, C_BLUE, 1);
  } else if (icon == WeatherIcon::RAIN || icon == WeatherIcon::SHOWERS) {
    iconPart(root, 3, 14, 2, icon == WeatherIcon::SHOWERS ? 7 : 5, C_BLUE, 1);
    iconPart(root, 9, 15, 2, icon == WeatherIcon::SHOWERS ? 7 : 5, C_BLUE, 1);
    iconPart(root, 15, 14, 2, icon == WeatherIcon::SHOWERS ? 7 : 5, C_BLUE, 1);
  } else if (icon == WeatherIcon::SNOW || icon == WeatherIcon::SNOW_SHOWERS) {
    lv_obj_t* snow = createLabel(root, &lv_font_montserrat_14, C_WHITE, 2, 10, 18, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(snow, icon == WeatherIcon::SNOW ? "*  *" : "***");
  } else if (icon == WeatherIcon::THUNDER) {
    lv_obj_t* bolt = createLabel(root, &lv_font_montserrat_14, C_YELLOW, 4, 10, 14, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(bolt, "!");
  }
}

void makeFallbackMedia(uint8_t code) {
  if (!home.mediaPixels) return;
  const uint16_t top = code == 0 ? rgb565(30, 25, 5) : rgb565(5, 8, 7);
  const uint16_t bottom = code >= 95 ? rgb565(28, 3, 3) : rgb565(0, 0, 0);
  for (int y = 0; y < MEDIA_H; ++y) {
    const uint16_t color = lerp565(top, bottom, y / float(MEDIA_H - 1));
    std::fill(home.mediaPixels + y * MEDIA_W,
              home.mediaPixels + (y + 1) * MEDIA_W, color);
  }
}

void loadWeatherMedia(uint8_t code) {
  if (home.mediaCode == code || !home.mediaPixels) return;
  makeFallbackMedia(code);
  bool loaded = false;
  const char* base = mediaForCode(code);
  const uint8_t variants = strcmp(base, "sunny") == 0 ? 4 :
                           strcmp(base, "cloudy") == 0 ? 3 :
                           strcmp(base, "rain") == 0 ||
                           strcmp(base, "thunder") == 0 ||
                           strcmp(base, "fog") == 0 ? 3 :
                           strcmp(base, "snow") == 0 ? 2 : 1;
  const uint8_t variant = variants > 1 ? esp_random() % variants : 0;
  char path[96];
  if (variant == 0) {
    snprintf(path, sizeof(path), "/littlefs/weather/%s.r565", base);
  } else {
    snprintf(path, sizeof(path), "/littlefs/weather/%s_%u.r565", base,
             variant);
  }
  FILE* file = fopen(path, "rb");
  if (file) {
    uint8_t header[12]{};
    fseek(file, 0, SEEK_END);
    const long fileSize = ftell(file);
    rewind(file);
    if (fileSize == 12 + MEDIA_W * MEDIA_H * 2 &&
        fread(header, 1, sizeof(header), file) == sizeof(header) &&
        memcmp(header, "R565", 4) == 0 &&
        (header[4] | (header[5] << 8)) == MEDIA_W &&
        (header[6] | (header[7] << 8)) == MEDIA_H) {
      loaded = fread(home.mediaPixels, 1, MEDIA_W * MEDIA_H * 2, file) ==
               MEDIA_W * MEDIA_H * 2;
    }
    fclose(file);
  }
  if (!loaded) {
    ESP_LOGD(TAG, "weather media %s unavailable; using generated fallback",
             base);
  }
  home.mediaCode = code;
  lv_obj_invalidate(home.media);
}

void drawTemperatureChart(const ClockView& view) {
  if (!home.chartPixels) return;
  fillCanvas(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H, rgb565(11, 11, 12));
  constexpr int plotLeft = 12;
  constexpr int plotRight = 204;
  constexpr int plotTop = 18;
  constexpr int plotBottom = 72;
  constexpr int baseline = 72;
  drawLine(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H,
           plotLeft, baseline, 216, baseline, rgb565(46, 46, 50));
  for (uint8_t i = 0; i < 5; ++i) {
    const int x = plotLeft + i * 48;
    drawLine(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H,
             x, plotTop, x, baseline, rgb565(46, 46, 50));
  }
  const uint8_t count = std::min<uint8_t>(view.weatherHourlyCount, 13);
  if (count < 2) {
    for (uint8_t i = 0; i < 5; ++i) {
      lv_label_set_text(home.chartValue[i], "-");
      lv_label_set_text(home.chartTime[i], "--:--");
    }
    lv_obj_invalidate(home.chart);
    return;
  }
  float minimum = view.weatherHourlyHumidity[0];
  float maximum = view.weatherHourlyHumidity[0];
  for (uint8_t i = 1; i < count; ++i) {
    minimum = std::min(minimum, static_cast<float>(view.weatherHourlyHumidity[i]));
    maximum = std::max(maximum, static_cast<float>(view.weatherHourlyHumidity[i]));
  }
  if (maximum - minimum < 4.0f) {
    maximum += 2.0f;
    minimum -= 2.0f;
  } else {
    maximum += 1.0f;
    minimum -= 1.0f;
  }
  auto mapY = [&](float value) {
    return plotTop + int((maximum - value) / (maximum - minimum) *
                         (plotBottom - plotTop));
  };
  uint8_t sampleIndex[5]{};
  int sampleX[5]{};
  int sampleY[5]{};
  for (uint8_t i = 0; i < 5; ++i) {
    sampleIndex[i] = static_cast<uint8_t>(lroundf(i * (count - 1.0f) / 4.0f));
    sampleX[i] = plotLeft + i * 48;
    sampleY[i] = mapY(view.weatherHourlyHumidity[sampleIndex[i]]);
  }
  for (uint8_t segment = 0; segment < 4; ++segment) {
    const int x0 = sampleX[segment];
    const int x1 = sampleX[segment + 1];
    const float v0 = view.weatherHourlyHumidity[sampleIndex[segment]];
    const float v1 = view.weatherHourlyHumidity[sampleIndex[segment + 1]];
    const int y0 = mapY(v0);
    const int y1 = mapY(v1);
    for (int x = x0; x <= x1; ++x) {
      const float t = x1 == x0 ? 0.0f : (x - x0) / float(x1 - x0);
      const int y = lroundf(y0 + (y1 - y0) * t);
      // Keep the colour constant across time.  Only opacity changes between
      // the curve and baseline, producing a true top-to-bottom projection.
      const uint16_t color = rgb565(0, 232, 74);
      for (int fillY = y + 2; fillY <= baseline; ++fillY) {
        const float strength = (baseline - fillY + 1) /
                               float(std::max(1, baseline - y + 1));
        const uint8_t alpha = 36 + static_cast<uint8_t>(184 * strength);
        uint16_t& pixel = home.chartPixels[fillY * TEMP_CHART_W + x];
        pixel = blend565(pixel, color, alpha);
      }
      setPixel(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H, x, y - 1, color);
      setPixel(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H, x, y, color);
      setPixel(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H, x, y + 1, color);
    }
  }
  // The filled projection above keeps the dashboard's glow; this soft spline
  // gives its edge a continuous, less mechanical motion between hourly points.
  drawSmoothCurve(home.chartPixels, TEMP_CHART_W, TEMP_CHART_H, sampleX, sampleY,
                  5, rgb565(0, 232, 74));
  int currentHour = -1;
  if (view.timeText[0] >= '0' && view.timeText[0] <= '9' &&
      view.timeText[1] >= '0' && view.timeText[1] <= '9') {
    currentHour = (view.timeText[0] - '0') * 10 + (view.timeText[1] - '0');
  }
  for (uint8_t i = 0; i < 5; ++i) {
    const float value = view.weatherHourlyHumidity[sampleIndex[i]];
    lv_label_set_text_fmt(home.chartValue[i], "%d%%",
                          static_cast<int>(lroundf(value)));
    lv_obj_set_pos(home.chartValue[i],
                    std::max(6, std::min(TEMP_CHART_W - 30, sampleX[i] - 7)),
                    std::max(7, sampleY[i] - 12));
    if (currentHour >= 0) {
      lv_label_set_text_fmt(home.chartTime[i], "%02d:00",
                            (currentHour + sampleIndex[i]) % 24);
    } else {
      lv_label_set_text_fmt(home.chartTime[i], "+%uH", sampleIndex[i]);
    }
  }
  lv_obj_invalidate(home.chart);
}

void updateHomeWeatherMetrics(const ClockView& view) {
  static const char* titles[6] = {
      "体感温度", "风速 / 风向", "阵风", "气压", "云量", "能见度"};
  char values[6][18];
  if (view.weatherOnline) {
    snprintf(values[0], sizeof(values[0]), "%.0f°", view.weatherApparentC);
    snprintf(values[1], sizeof(values[1]), "%.0f", view.weatherWindSpeedKmh);
    snprintf(values[2], sizeof(values[2]), "%.0f", view.weatherWindGustKmh);
    snprintf(values[3], sizeof(values[3]), "%.0f", view.weatherPressureHpa);
    snprintf(values[4], sizeof(values[4]), "%u%%", view.weatherCloudCover);
    snprintf(values[5], sizeof(values[5]), "%.1f", view.weatherVisibilityKm);
  } else {
    for (char (&value)[18] : values) snprintf(value, sizeof(value), "-");
  }
  static const lv_color_t colors[6] = {C_ORANGE, C_BLUE, C_YELLOW,
                                       C_WHITE, C_DIM, C_GREEN};
  for (uint8_t i = 0; i < 6; ++i) {
    lv_label_set_text(home.weatherMetricValue[i], values[i]);
    lv_label_set_text(home.weatherMetricTitle[i], titles[i]);
    lv_obj_set_style_text_color(home.weatherMetricValue[i],
                                view.weatherOnline ? colors[i] : C_DIM, 0);
  }
  // Wind direction is a useful qualifier without taking another grid cell.
  if (view.weatherOnline) {
    lv_label_set_text_fmt(home.weatherMetricTitle[1], "风速 %u°", view.weatherWindDirectionDeg);
  }
}

void rebuildLauncherIcon(lv_obj_t* root, uint8_t appId, lv_color_t color) {
  if (!root) return;
  lv_obj_clean(root);
  // AppId values are intentionally kept as wire-format bytes in AppSnapshot,
  // so this display component remains independent from the app-shell header.
  switch (appId) {
    case 1:  // Instrument / BMS
      iconPart(root, 4, 11, 28, 14, color, 3);
      iconPart(root, 8, 14, 20, 8, C_CARD, 2);
      iconPart(root, 14, 7, 8, 4, color, 1);
      break;
    case 2:  // Settings
      iconPart(root, 11, 4, 14, 28, color, 5);
      iconPart(root, 4, 11, 28, 14, color, 5);
      iconPart(root, 13, 13, 10, 10, C_CARD, LV_RADIUS_CIRCLE);
      break;
    case 3:  // Gallery
      iconPart(root, 3, 6, 30, 24, color, 4);
      iconPart(root, 6, 9, 24, 18, C_CARD, 2);
      iconPart(root, 9, 12, 5, 5, C_YELLOW, LV_RADIUS_CIRCLE);
      iconPart(root, 9, 22, 15, 2, color, 1);
      iconPart(root, 18, 19, 8, 5, color, 1);
      break;
    case 4:  // NAS
      iconPart(root, 5, 6, 28, 25, color, 4);
      iconPart(root, 8, 10, 22, 1, C_CARD, 0);
      iconPart(root, 8, 18, 22, 1, C_CARD, 0);
      iconPart(root, 9, 13, 3, 3, C_GREEN, LV_RADIUS_CIRCLE);
      iconPart(root, 9, 21, 3, 3, C_GREEN, LV_RADIUS_CIRCLE);
      break;
    case 5:  // Camera
      iconPart(root, 4, 11, 29, 18, color, 5);
      iconPart(root, 10, 7, 10, 5, color, 1);
      iconPart(root, 13, 14, 11, 11, C_CARD, LV_RADIUS_CIRCLE);
      iconPart(root, 16, 17, 5, 5, color, LV_RADIUS_CIRCLE);
      break;
    default:
      iconPart(root, 6, 6, 24, 24, color, 6);
      break;
  }
}

uint8_t launcherWrap(uint8_t value, int offset, uint8_t count) {
  if (!count) return 0;
  return static_cast<uint8_t>((static_cast<int>(value) + offset + count) % count);
}

void createHome() {
  if (home.screen) return;
  home.screen = createScreen();
  // Use the same Wi-Fi symbol and footprint as every other page.
  home.statusWifi = createLabel(home.screen, &lv_font_montserrat_10,
                                C_FAINT, 174, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(home.statusWifi, LV_SYMBOL_WIFI);
  home.statusGps = createLabel(home.screen, &lv_font_montserrat_10,
                               C_FAINT, 194, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(home.statusGps, LV_SYMBOL_GPS);
  home.statusBle = createLabel(home.screen, &lv_font_montserrat_10,
                               C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(home.statusBle, LV_SYMBOL_BLUETOOTH);
  lv_obj_t* homeTitle = createLabel(home.screen, &lv_font_jkbms_12,
                                    C_WHITE, 7, 5, 130);
  lv_label_set_text(homeTitle, "时钟");

  // CLOCK hero card: exact 230x150 placement and two-stop LVGL gradient from
  // the Editor export.  The time label's y=118 is the resolved left_mid+48px
  // alignment used by the XML screen.
  home.mediaPanel = createPanel(home.screen, 5, 20, 230, 150, 12);
  lv_obj_set_style_border_width(home.mediaPanel, 0, 0);
  lv_obj_set_style_bg_color(home.mediaPanel, lv_color_hex(0x2E3D52), 0);
  lv_obj_set_style_bg_grad_color(home.mediaPanel, lv_color_hex(0x050508), 0);
  lv_obj_set_style_bg_grad_dir(home.mediaPanel, LV_GRAD_DIR_VER, 0);
  home.mediaPixels = allocCanvasPixels(MEDIA_W, MEDIA_H, "weather media");
  if (home.mediaPixels) {
    home.media = lv_canvas_create(home.mediaPanel);
    lv_canvas_set_buffer(home.media, home.mediaPixels, MEDIA_W, MEDIA_H,
                         LV_COLOR_FORMAT_RGB565);
    // The Editor card is 230x150 while the source media is 224x164. Keep the
    // original centered crop and let the card's 12px radius clip the canvas.
    lv_obj_set_pos(home.media, 0, -7);
  }
  makeFallbackMedia(3);
  home.time = createLabel(home.screen, &lv_font_dashboard_time_48, C_WHITE,
                          12, 118, 218, LV_TEXT_ALIGN_LEFT);

  // Weather summary row at y=172.  Values and both icons remain dynamic while
  // their boxes stay fixed, so longer districts cannot move the right group.
  home.location = createLabel(home.screen, &lv_font_jkbms_16, C_WHITE, 5, 172, 94);
  lv_obj_set_style_text_letter_space(home.location, -1, 0);
  lv_label_set_long_mode(home.location, LV_LABEL_LONG_DOT);
  home.weatherIcon = lv_obj_create(home.screen);
  lv_obj_remove_style_all(home.weatherIcon);
  lv_obj_set_pos(home.weatherIcon, 104, 171);
  lv_obj_set_size(home.weatherIcon, 24, 24);
  home.temperature = createLabel(home.screen, &lv_font_dashboard_metric_20,
                                 C_WHITE, 129, 172, 34, LV_TEXT_ALIGN_LEFT);
  home.humidityIcon = lv_image_create(home.screen);
  lv_image_set_src(home.humidityIcon, &lv_image_dashboard_humidity);
  lv_obj_set_pos(home.humidityIcon, 166, 171);
  lv_obj_set_size(home.humidityIcon, 24, 24);
  home.humidity = createLabel(home.screen, &lv_font_dashboard_metric_20,
                              C_WHITE, 189, 172, 46, LV_TEXT_ALIGN_RIGHT);

  home.chartPanel = createPanel(home.screen, 5, 198, 230, 116, 12);
  static constexpr int x[3] = {8, 84, 160};
  for (uint8_t i = 0; i < 6; ++i) {
    const int row = i / 3;
    const int col = i % 3;
    home.weatherMetricValue[i] = createLabel(home.chartPanel,
        &lv_font_dashboard_metric_20, C_WHITE, x[col], 10 + row * 52, 66,
        LV_TEXT_ALIGN_CENTER);
    home.weatherMetricTitle[i] = createLabel(home.chartPanel,
        &lv_font_jkbms_12, C_DIM, x[col], 33 + row * 52, 66,
        LV_TEXT_ALIGN_CENTER);
  }
  for (int dividerX : {77, 153}) {
    iconPart(home.chartPanel, dividerX, 10, 1, 92, C_FAINT, 0);
  }
  iconPart(home.chartPanel, 8, 58, 214, 1, C_FAINT, 0);

  // A compact vertical carousel: the selected app has the visual focus while
  // the adjacent entries remain visible enough to make the next key press
  // predictable.  It is an overlay, so the regular clock page stays intact.
  home.launcher = createPanel(home.screen, 12, 330, 216, 164, 18);
  lv_obj_set_style_bg_color(home.launcher, C_CARD_ALT, 0);
  for (uint8_t index = 0; index < 3; ++index) {
    const int y = 7 + index * 50;
    home.launcherRow[index] = lv_obj_create(home.launcher);
    lv_obj_remove_style_all(home.launcherRow[index]);
    lv_obj_set_pos(home.launcherRow[index], 7, y);
    lv_obj_set_size(home.launcherRow[index], 202, 43);
    lv_obj_set_style_radius(home.launcherRow[index], 10, 0);
    home.launcherIcon[index] = lv_obj_create(home.launcherRow[index]);
    lv_obj_remove_style_all(home.launcherIcon[index]);
    lv_obj_set_pos(home.launcherIcon[index], 8, 3);
    lv_obj_set_size(home.launcherIcon[index], 36, 36);
    home.launcherName[index] = createLabel(home.launcherRow[index],
                                           &lv_font_jkbms_16, C_WHITE,
                                           55, 5, 132, LV_TEXT_ALIGN_LEFT);
    home.launcherHint[index] = createLabel(home.launcherRow[index],
                                           &lv_font_dashboard_micro_7, C_DIM,
                                           55, 24, 132, LV_TEXT_ALIGN_LEFT);
  }
}

void createHeader(lv_obj_t* screen, const char* title, uint8_t selected) {
  lv_obj_t* label = createLabel(screen, &lv_font_jkbms_12, C_WHITE, 7, 5, 140);
  lv_label_set_text(label, title);
  lv_obj_t* wifi = createLabel(screen, &lv_font_montserrat_10,
                               wifiStaConnected() ? C_WHITE : C_FAINT,
                               174, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(wifi, LV_SYMBOL_WIFI);
  lv_obj_t* gps = createLabel(screen, &lv_font_montserrat_10,
                              gpsGetState().valid ? C_WHITE : C_FAINT,
                              194, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(gps, LV_SYMBOL_GPS);
  lv_obj_t* ble = createLabel(screen, &lv_font_montserrat_10,
                              C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(ble, LV_SYMBOL_BLUETOOTH);
  addPageDots(screen, selected);
}

void drawPowerChart(bool valid);

void createInstrument() {
  if (instrument.screen) return;
  instrument.screen = createScreen();
  // Consistent connection status bar: Wi-Fi, GPS, Bluetooth.
  instrument.statusWifi = createLabel(instrument.screen, &lv_font_montserrat_10,
                                      C_FAINT, 174, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(instrument.statusWifi, LV_SYMBOL_WIFI);
  instrument.statusGps = createLabel(instrument.screen, &lv_font_montserrat_10,
                                     C_FAINT, 194, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(instrument.statusGps, LV_SYMBOL_GPS);
  instrument.statusBle = createLabel(instrument.screen, &lv_font_montserrat_10,
                                     C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(instrument.statusBle, LV_SYMBOL_BLUETOOTH);
  lv_obj_t* instrumentTitle = createLabel(instrument.screen, &lv_font_jkbms_12,
                                          C_WHITE, 7, 5, 130);
  lv_label_set_text(instrumentTitle, "仪表");

  instrument.speed = createLabel(instrument.screen, &lv_font_dashboard_speed_72,
                                  C_WHITE, 8, 14, 156, LV_TEXT_ALIGN_RIGHT);
  lv_obj_set_height(instrument.speed, 74);
  lv_obj_set_style_text_letter_space(instrument.speed, -4, 0);
  instrument.speedUnit = createLabel(instrument.screen, &lv_font_dashboard_small_10,
                                     C_DIM, 168, 73, 36);
  lv_obj_set_height(instrument.speedUnit, 12);
  lv_label_set_text(instrument.speedUnit, "km/h");

  iconPart(instrument.screen, 16, 87, 208, 1, C_FAINT, 0);
  instrument.power = createLabel(instrument.screen, &lv_font_dashboard_power_40,
                                 C_WHITE, 44, 88, 139, LV_TEXT_ALIGN_RIGHT);
  lv_obj_set_height(instrument.power, 42);
  lv_obj_set_style_text_letter_space(instrument.power, -2, 0);
  instrument.powerUnit = createLabel(instrument.screen, &lv_font_dashboard_small_10,
                                     C_DIM, 187, 117, 16);
  lv_obj_set_height(instrument.powerUnit, 12);
  lv_label_set_text(instrument.powerUnit, "W");
  iconPart(instrument.screen, 16, 130, 208, 1, C_FAINT, 0);

  // Four 55px metric components at x=9 with 1px separators, matching the XML
  // component geometry.  Units use the 7px micro face from the design.
  instrument.voltage = createLabel(instrument.screen, &lv_font_dashboard_metric_20,
                                   C_WHITE, 10, 140, 38, LV_TEXT_ALIGN_RIGHT);
  instrument.current = createLabel(instrument.screen, &lv_font_dashboard_metric_20,
                                    C_WHITE, 64, 140, 42, LV_TEXT_ALIGN_RIGHT);
  instrument.soc = createLabel(instrument.screen, &lv_font_dashboard_metric_20,
                               C_WHITE, 121, 140, 35, LV_TEXT_ALIGN_RIGHT);
  instrument.cellDiff = createLabel(instrument.screen, &lv_font_dashboard_metric_20,
                                    C_WHITE, 177, 140, 32, LV_TEXT_ALIGN_RIGHT);
  instrument.voltageUnit = createLabel(instrument.screen, &lv_font_dashboard_micro_7,
                                       C_DIM, 50, 147, 10);
  instrument.currentUnit = createLabel(instrument.screen, &lv_font_dashboard_micro_7,
                                       C_DIM, 108, 147, 9);
  instrument.socUnit = createLabel(instrument.screen, &lv_font_dashboard_micro_7,
                                   C_DIM, 158, 147, 9);
  instrument.cellDiffUnit = createLabel(instrument.screen, &lv_font_dashboard_micro_7,
                                        C_DIM, 211, 147, 20);
  lv_label_set_text(instrument.voltageUnit, "V");
  lv_label_set_text(instrument.currentUnit, "A");
  lv_label_set_text(instrument.socUnit, "%");
  lv_label_set_text(instrument.cellDiffUnit, "mV");
  const char* metricTitles[4] = {"PACK VOLT", "CURRENT", "SOC", "DELTA"};
  for (uint8_t i = 0; i < 4; ++i) {
    lv_obj_t* title = createLabel(instrument.screen, &lv_font_dashboard_micro_7,
                                  C_DIM, 9 + i * 56, 161, 55, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_height(title, 9);
    lv_label_set_text(title, metricTitles[i]);
  }
  for (int x : {64, 120, 176}) {
    iconPart(instrument.screen, x, 137, 1, 35, C_FAINT, 0);
  }

  instrument.chartPixels = allocCanvasPixels(POWER_CHART_W, POWER_CHART_H,
                                              "instrument power");
  instrument.chartPanel = createPanel(instrument.screen, 8, 174, 224, 108, 12);
  if (instrument.chartPixels) {
    instrument.chart = lv_canvas_create(instrument.chartPanel);
    lv_canvas_set_buffer(instrument.chart, instrument.chartPixels,
                         POWER_CHART_W, POWER_CHART_H,
                         LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(instrument.chart, 2, 1);
  }
  lv_obj_t* chartTitle = createLabel(instrument.chartPanel, &lv_font_dashboard_micro_7,
                                     C_WHITE, 8, 8, 76);
  lv_obj_set_height(chartTitle, 9);
  lv_label_set_text(chartTitle, "POWER (W)");
  const char* axisValues[3] = {"-2200", "0", "+1500"};
  const int axisY[3] = {27, 61, 82};
  for (uint8_t i = 0; i < 3; ++i) {
    lv_obj_t* label = createLabel(instrument.chartPanel, &lv_font_dashboard_micro_7,
                                  C_DIM, 4, axisY[i], 28, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_height(label, 9);
    lv_label_set_text(label, axisValues[i]);
  }

  lv_obj_t* socTitle = createLabel(instrument.screen, &lv_font_dashboard_label_12,
                                   C_DIM, 13, 292, 28);
  lv_label_set_text(socTitle, "SOC");
  instrument.batteryBar = lv_bar_create(instrument.screen);
  lv_obj_set_pos(instrument.batteryBar, 46, 294);
  lv_obj_set_size(instrument.batteryBar, 150, 6);
  lv_bar_set_range(instrument.batteryBar, 0, 100);
  lv_obj_set_style_bg_color(instrument.batteryBar, lv_color_hex(0x8E8E93),
                            LV_PART_MAIN);
  lv_obj_set_style_bg_opa(instrument.batteryBar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(instrument.batteryBar, C_GREEN, LV_PART_INDICATOR);
  lv_obj_set_style_radius(instrument.batteryBar, 3, LV_PART_MAIN);
  lv_obj_set_style_radius(instrument.batteryBar, 3, LV_PART_INDICATOR);
  instrument.batteryValue = createLabel(instrument.screen, &lv_font_dashboard_label_12,
                                        C_GREEN, 201, 289, 34, LV_TEXT_ALIGN_RIGHT);
  addPageDots(instrument.screen, 0);
  drawPowerChart(false);
}

void drawPowerChart(bool valid) {
  if (!instrument.chartPixels) return;
  fillCanvas(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H, rgb565(11, 11, 12));
  constexpr float outputLimit = -2200.0f;
  constexpr float chargeLimit = 1500.0f;
  constexpr int plotLeft = 5;
  constexpr int plotRight = 217;
  constexpr int plotTop = 26;
  constexpr int plotBottom = 91;
  constexpr int zeroY = plotTop + int(lroundf(
      (-outputLimit) / (chargeLimit - outputLimit) * (plotBottom - plotTop)));
  auto mapY = [=](float value) {
    return plotTop + int(lroundf((constrain(value, outputLimit, chargeLimit) - outputLimit) /
                                 (chargeLimit - outputLimit) * (plotBottom - plotTop)));
  };
  for (int x : {plotLeft, 75, 145, 215}) {
    drawLine(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H,
             x, plotTop, x, plotBottom, rgb565(29, 29, 31));
  }
  drawLine(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H,
           plotLeft, zeroY, plotRight, zeroY, rgb565(46, 46, 50));
  if (!valid || instrument.historyCount < 2) {
    lv_obj_invalidate(instrument.chart);
    return;
  }
  const uint8_t count = instrument.historyCount;
  const uint8_t offset = POWER_HISTORY_POINTS - count;
  for (uint8_t segment = 0; segment + 1 < count; ++segment) {
    const int x0 = plotLeft + lroundf((offset + segment) *
                                     (plotRight - plotLeft) /
                                     float(POWER_HISTORY_POINTS - 1));
    const int x1 = plotLeft + lroundf((offset + segment + 1) *
                                     (plotRight - plotLeft) /
                                     float(POWER_HISTORY_POINTS - 1));
    const float v0 = constrain(instrument.history[segment], outputLimit, chargeLimit);
    const float v1 = constrain(instrument.history[segment + 1], outputLimit, chargeLimit);
    const int y0 = mapY(v0);
    const int y1 = mapY(v1);
    for (int x = x0; x <= x1; ++x) {
      const float t = x1 == x0 ? 0.0f : (x - x0) / float(x1 - x0);
      const int y = lroundf(y0 + (y1 - y0) * t);
      const float signedPower = v0 + (v1 - v0) * t;
      const uint16_t color = powerChartColor(signedPower);
      const int fillStep = y <= zeroY ? 1 : -1;
      const int distance = abs(zeroY - y);
      for (int fillY = y + fillStep * 2;
           fillStep > 0 ? fillY <= zeroY : fillY >= zeroY;
           fillY += fillStep) {
        const float strength = (distance - abs(zeroY - fillY) + 1) /
                               float(std::max(1, distance + 1));
        const uint8_t alpha = 34 + static_cast<uint8_t>(184 * strength);
        uint16_t& pixel = instrument.chartPixels[fillY * POWER_CHART_W + x];
        pixel = blend565(pixel, color, alpha);
      }
      setPixel(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H, x, y - 1, color);
      setPixel(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H, x, y, color);
      setPixel(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H, x, y + 1, color);
    }
    drawSoftLine(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H,
                 static_cast<float>(x0), static_cast<float>(y0),
                 static_cast<float>(x1), static_cast<float>(y1),
                 powerChartColor((v0 + v1) * 0.5f));
  }
  const int endX = plotLeft + lroundf((offset + count - 1) *
                                     (plotRight - plotLeft) /
                                     float(POWER_HISTORY_POINTS - 1));
  const float endPower = instrument.history[count - 1];
  const int endY = mapY(endPower);
  for (int yy = -3; yy <= 3; ++yy) {
    for (int xx = -3; xx <= 3; ++xx) {
      if (xx * xx + yy * yy <= 9) {
        setPixel(instrument.chartPixels, POWER_CHART_W, POWER_CHART_H,
                 endX + xx, endY + yy, powerChartColor(endPower));
      }
    }
  }
  lv_obj_invalidate(instrument.chart);
}

lv_obj_t* legacyDivider(lv_obj_t* parent, int x, int y, int width, int height) {
  return iconPart(parent, x, y, width, height, lv_color_hex(0x081A0C), 0);
}

void addLegacyPageDots(lv_obj_t* parent, uint8_t selected) {
  constexpr int startX = 107;
  for (uint8_t i = 0; i < 4; ++i) {
    const uint8_t distance = i > selected ? i - selected : selected - i;
    const uint8_t value = 255 - distance * 42;
    iconPart(parent, startX + i * UiLayout::PAGE_DOT_GAP - 3,
             UiLayout::PAGE_DOTS_Y - 3, 7, 7,
             lv_color_make(value, value, value));
  }
}

lv_obj_t* createLegacyHeader(lv_obj_t* screen, const char* title,
                             const lv_font_t* titleFont, lv_color_t titleColor,
                             const char* rightText) {
  iconPart(screen, 7, 7, 5, 5, C_GREEN);
  lv_obj_t* titleLabel = createLabel(screen, titleFont, titleColor, 16, 1, 132);
  lv_label_set_text(titleLabel, title);
  lv_obj_t* right = createLabel(screen, &lv_font_montserrat_10, C_GREEN,
                                154, 4, 78, LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(right, rightText);
  lv_obj_t* wifi = createLabel(screen, &lv_font_montserrat_10,
                               wifiStaConnected() ? C_WHITE : C_FAINT,
                               174, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(wifi, LV_SYMBOL_WIFI);
  lv_obj_t* gps = createLabel(screen, &lv_font_montserrat_10,
                              gpsGetState().valid ? C_WHITE : C_FAINT,
                              194, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(gps, LV_SYMBOL_GPS);
  lv_obj_t* ble = createLabel(screen, &lv_font_montserrat_10,
                              C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(ble, LV_SYMBOL_BLUETOOTH);
  legacyDivider(screen, 8, UiLayout::HEADER_H, 225, 1);
  return right;
}

void updateBmsSocBar(bool valid, uint8_t soc) {
  if (!bmsUi.socPixels) return;
  const uint16_t background = rgb565(28, 50, 28);
  fillCanvas(bmsUi.socPixels, BMS_SOC_W, BMS_SOC_H, background);
  const int fillWidth = valid
      ? constrain(static_cast<int>(lroundf(soc * BMS_SOC_W / 100.0f)), 0, BMS_SOC_W)
      : 0;
  for (int x = 0; x < fillWidth; ++x) {
    const uint16_t color = socGradient565(x / float(BMS_SOC_W - 1));
    int halfHeight = 4;
    if (x < 4) halfHeight = x;
    if (fillWidth - 1 - x < 4) halfHeight = std::min(halfHeight, fillWidth - 1 - x);
    for (int y = 4 - halfHeight; y <= 4 + halfHeight; ++y) {
      setPixel(bmsUi.socPixels, BMS_SOC_W, BMS_SOC_H, x, y, color);
    }
  }
  lv_obj_invalidate(bmsUi.socBar);
}

void pushBmsPower(float power) {
  if (bmsUi.historyCount < BMS_HISTORY_POINTS) {
    bmsUi.history[bmsUi.historyCount++] = power;
  } else {
    memmove(bmsUi.history, bmsUi.history + 1,
            (BMS_HISTORY_POINTS - 1) * sizeof(float));
    bmsUi.history[BMS_HISTORY_POINTS - 1] = power;
  }
}

void drawBmsChart(bool valid) {
  if (!bmsUi.chartPixels) return;
  fillCanvas(bmsUi.chartPixels, BMS_CHART_W, BMS_CHART_H, rgb565(0, 0, 0));
  constexpr int plotLeft = 1;
  constexpr int plotRight = BMS_CHART_W - 2;
  constexpr int plotTop = 1;
  constexpr int plotBottom = BMS_CHART_H - 2;
  auto mapY = [](float power) {
    const float clipped = constrain(power, -1500.0f, 2200.0f);
    return plotTop + static_cast<int>(lroundf(
        (2200.0f - clipped) / 3700.0f * (plotBottom - plotTop)));
  };
  const int zeroY = mapY(0.0f);
  for (int x = plotLeft; x <= plotRight; x += 4) {
    drawLine(bmsUi.chartPixels, BMS_CHART_W, BMS_CHART_H,
             x, zeroY, std::min(x + 1, plotRight), zeroY, rgb565(0, 40, 0));
  }
  if (valid && bmsUi.historyCount) {
    int16_t curve[BMS_CHART_W];
    std::fill(curve, curve + BMS_CHART_W, static_cast<int16_t>(-1));
    const uint8_t firstValid = BMS_HISTORY_POINTS - bmsUi.historyCount;
    for (int x = plotLeft; x <= plotRight; ++x) {
      const uint8_t globalIndex = static_cast<uint8_t>(
          (x - plotLeft) * (BMS_HISTORY_POINTS - 1) / (plotRight - plotLeft));
      if (globalIndex >= firstValid) {
        curve[x] = mapY(bmsUi.history[globalIndex - firstValid]);
      }
    }
    for (int x = plotLeft + 1; x <= plotRight; ++x) {
      if (curve[x - 1] < 0 || curve[x] < 0) continue;
      const float power = 2200.0f -
          (curve[x] - plotTop) / float(plotBottom - plotTop) * 3700.0f;
      const uint16_t color = powerChartColor(power);
      const int fromY = curve[x];
      const int step = fromY <= zeroY ? 1 : -1;
      for (int y = fromY; step > 0 ? y <= zeroY : y >= zeroY; y += step) {
        const float opacity = 0.16f + 0.34f *
            (1.0f - abs(y - zeroY) / float(std::max(1, abs(fromY - zeroY))));
        const uint16_t shaded = powerChartColor(power, true);
        uint16_t& pixel = bmsUi.chartPixels[y * BMS_CHART_W + x];
        pixel = blend565(pixel, shaded, static_cast<uint8_t>(opacity * 255));
      }
      drawSoftLine(bmsUi.chartPixels, BMS_CHART_W, BMS_CHART_H,
                   static_cast<float>(x - 1), static_cast<float>(curve[x - 1]),
                   static_cast<float>(x), static_cast<float>(curve[x]), color);
    }
  }
  lv_obj_invalidate(bmsUi.chart);
}

void createBms() {
  if (bmsUi.screen) return;
  bmsUi.screen = createScreen();
  bmsUi.headerStatus = createLegacyHeader(bmsUi.screen, "JK-BMS",
                                           &lv_font_montserrat_12, C_WHITE,
                                           "");
  bmsUi.statusWifi = createLabel(bmsUi.screen, &lv_font_montserrat_10,
                                 C_FAINT, 174, 5, 16, LV_TEXT_ALIGN_CENTER);
  bmsUi.statusGps = createLabel(bmsUi.screen, &lv_font_montserrat_10,
                                C_FAINT, 194, 5, 16, LV_TEXT_ALIGN_CENTER);
  bmsUi.statusBle = createLabel(bmsUi.screen, &lv_font_montserrat_10,
                                C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(bmsUi.statusWifi, LV_SYMBOL_WIFI);
  lv_label_set_text(bmsUi.statusGps, LV_SYMBOL_GPS);
  lv_label_set_text(bmsUi.statusBle, LV_SYMBOL_BLUETOOTH);

  bmsUi.statePanel = createPanel(bmsUi.screen, UiLayout::STATUS_X,
                                  UiLayout::STATUS_Y, UiLayout::STATUS_W,
                                  UiLayout::STATUS_H, UiLayout::STATUS_H / 2);
  lv_obj_set_style_bg_color(bmsUi.statePanel, C_BG, 0);
  lv_obj_set_style_border_color(bmsUi.statePanel, C_GREEN, 0);
  bmsUi.state = createLabel(bmsUi.statePanel, &lv_font_jkbms_12, C_GREEN,
                            0, 1, UiLayout::STATUS_W, LV_TEXT_ALIGN_CENTER);

  bmsUi.power = createLabel(bmsUi.screen, &lv_font_montserrat_36, C_WHITE,
                            UiLayout::POWER_VALUE_X, 59, 92, LV_TEXT_ALIGN_LEFT);
  lv_obj_t* powerUnit = createLabel(bmsUi.screen, &lv_font_montserrat_10, C_DIM,
                                    UiLayout::POWER_UNIT_X,
                                    UiLayout::POWER_UNIT_Y, 18);
  lv_label_set_text(powerUnit, "W");

  bmsUi.chartPixels = allocCanvasPixels(BMS_CHART_W, BMS_CHART_H,
                                        "BMS power");
  bmsUi.chartPanel = createPanel(bmsUi.screen, UiLayout::CHART_X,
                                  UiLayout::CHART_Y, UiLayout::CHART_W,
                                  UiLayout::CHART_H, UiLayout::CHART_RADIUS);
  lv_obj_set_style_bg_color(bmsUi.chartPanel, C_BG, 0);
  lv_obj_set_style_border_width(bmsUi.chartPanel, 0, 0);
  if (bmsUi.chartPixels) {
    bmsUi.chart = lv_canvas_create(bmsUi.chartPanel);
    lv_canvas_set_buffer(bmsUi.chart, bmsUi.chartPixels, BMS_CHART_W,
                         BMS_CHART_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(bmsUi.chart, 0, 0);
  }
  lv_obj_t* chartTop = createLabel(bmsUi.chartPanel, &lv_font_montserrat_8,
                                   C_DIM, 82, 3, 48, LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(chartTop, "+2200W");
  lv_obj_t* chartBottom = createLabel(bmsUi.chartPanel, &lv_font_montserrat_8,
                                      C_DIM, 82, 83, 48, LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(chartBottom, "-1500W");

  legacyDivider(bmsUi.screen, 8, UiLayout::POWER_DIVIDER_Y, 225, 1);
  lv_obj_t* voltageTitle = createLabel(bmsUi.screen, &lv_font_jkbms_12, C_DIM,
                                       20, UiLayout::METRIC_LABEL_Y, 80,
                                       LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(voltageTitle, "总电压");
  lv_obj_t* currentTitle = createLabel(bmsUi.screen, &lv_font_jkbms_12, C_DIM,
                                       140, UiLayout::METRIC_LABEL_Y, 80,
                                       LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(currentTitle, "总电流");
  bmsUi.totalVoltage = createLabel(bmsUi.screen, &lv_font_montserrat_24, C_WHITE,
                                   8, UiLayout::METRIC_VALUE_Y, 84,
                                   LV_TEXT_ALIGN_RIGHT);
  bmsUi.totalVoltageUnit = createLabel(bmsUi.screen, &lv_font_montserrat_10,
                                       C_DIM, 97, 159, 12);
  lv_label_set_text(bmsUi.totalVoltageUnit, "V");
  bmsUi.current = createLabel(bmsUi.screen, &lv_font_montserrat_24, C_GREEN,
                              126, UiLayout::METRIC_VALUE_Y, 76,
                              LV_TEXT_ALIGN_RIGHT);
  bmsUi.currentUnit = createLabel(bmsUi.screen, &lv_font_montserrat_10,
                                  C_DIM, 207, 159, 12);
  lv_label_set_text(bmsUi.currentUnit, "A");
  legacyDivider(bmsUi.screen, UiLayout::METRIC_MIDDLE_X,
                UiLayout::METRIC_MIDDLE_Y, 1, UiLayout::METRIC_MIDDLE_H);
  legacyDivider(bmsUi.screen, 8, UiLayout::METRIC_DIVIDER_Y, 225, 1);

  lv_obj_t* socTitle = createLabel(bmsUi.screen, &lv_font_jkbms_12, C_DIM,
                                   UiLayout::SOC_LABEL_X, UiLayout::SOC_LABEL_Y,
                                   34);
  lv_label_set_text(socTitle, "容量");
  bmsUi.socPixels = allocCanvasPixels(BMS_SOC_W, BMS_SOC_H, "BMS SOC");
  if (bmsUi.socPixels) {
    bmsUi.socBar = lv_canvas_create(bmsUi.screen);
    lv_canvas_set_buffer(bmsUi.socBar, bmsUi.socPixels, BMS_SOC_W, BMS_SOC_H,
                         LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(bmsUi.socBar, UiLayout::SOC_BAR_X, UiLayout::SOC_BAR_Y);
    lv_obj_set_style_radius(bmsUi.socBar, 4, 0);
    lv_obj_set_style_clip_corner(bmsUi.socBar, true, 0);
  }
  bmsUi.soc = createLabel(bmsUi.screen, &lv_font_montserrat_20, C_GREEN,
                          184, UiLayout::SOC_VALUE_Y, 35, LV_TEXT_ALIGN_RIGHT);
  bmsUi.socUnit = createLabel(bmsUi.screen, &lv_font_montserrat_10, C_DIM,
                              222, 194, 10);
  lv_label_set_text(bmsUi.socUnit, "%");
  legacyDivider(bmsUi.screen, 8, UiLayout::SOC_DIVIDER_Y, 225, 1);

  static const char* tempTitles[3] = {"电池1", "电池2", "MOS"};
  static const lv_color_t tempColors[3] = {C_RED, C_ORANGE, C_YELLOW};
  for (uint8_t i = 0; i < 3; ++i) {
    lv_obj_t* title = createLabel(bmsUi.screen, &lv_font_jkbms_12, C_DIM,
                                  UiLayout::TEMP_CENTER_X[i] - 35,
                                  UiLayout::TEMP_LABEL_Y, 70,
                                  LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(title, tempTitles[i]);
    bmsUi.temp[i] = createLabel(bmsUi.screen, &lv_font_dashboard_metric_20,
                                tempColors[i], UiLayout::TEMP_CENTER_X[i] - 35,
                                UiLayout::TEMP_VALUE_Y, 70,
                                LV_TEXT_ALIGN_CENTER);
  }
  legacyDivider(bmsUi.screen, 8, UiLayout::TEMP_DIVIDER_Y, 225, 1);

  for (uint8_t i = 0; i < 3; ++i) {
    bmsUi.bottomTitle[i] = createLabel(
        bmsUi.screen, &lv_font_dashboard_label_12, C_DIM,
        UiLayout::BOTTOM_CENTER_X[i] - 35, UiLayout::BOTTOM_LABEL_Y, 70,
        LV_TEXT_ALIGN_CENTER);
    bmsUi.bottomValue[i] = createLabel(
        bmsUi.screen, &lv_font_dashboard_label_12,
        i == 0 ? C_YELLOW : (i == 1 ? C_GREEN : C_RED),
        UiLayout::BOTTOM_CENTER_X[i] - 38, UiLayout::BOTTOM_VALUE_Y, 76,
        LV_TEXT_ALIGN_CENTER);
  }
  addLegacyPageDots(bmsUi.screen, 1);
  drawBmsChart(false);
  updateBmsSocBar(false, 0);
}

bool hasRemainingCapacity(const BmsData& data) {
  return data.remainingCapacity > 0 && data.remainingCapacity <= 2000000UL &&
         data.soc <= 100;
}

void formatRemainingCapacity(const BmsData& data, char* output, size_t size) {
  if (!hasRemainingCapacity(data)) {
    snprintf(output, size, "--.-");
    return;
  }
  const float ampHours = data.remainingCapacity / 1000.0f;
  snprintf(output, size, ampHours >= 100.0f ? "%.0f" : "%.1f", ampHours);
}

bool formatChargeEta(const BmsData& data, char* output, size_t size) {
  if (data.current <= 0.05f || data.soc == 0 || data.soc >= 100 ||
      !hasRemainingCapacity(data)) {
    snprintf(output, size, "--:--");
    return false;
  }
  const float remainingAh = data.remainingCapacity / 1000.0f;
  const float fullAh = remainingAh * 100.0f / data.soc;
  const float hours = (fullAh - remainingAh) / data.current;
  if (!(hours > 0.0f) || hours > 1000.0f) {
    snprintf(output, size, "--:--");
    return false;
  }
  uint32_t minutes = static_cast<uint32_t>(hours * 60.0f + 0.5f);
  minutes = std::max<uint32_t>(1, minutes);
  if (minutes > 5999) snprintf(output, size, ">99h");
  else snprintf(output, size, "%02lu:%02lu",
                static_cast<unsigned long>(minutes / 60),
                static_cast<unsigned long>(minutes % 60));
  return true;
}

void drawCellBattery(const BmsData* data) {
  if (!cellsUi.batteryPixels) return;
  fillCanvas(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
             rgb565(0, 16, 0));
  const uint8_t soc = data ? data->soc : 0;
  const int fillWidth = data
      ? constrain(static_cast<int>(lroundf(soc * CELL_BATTERY_W / 100.0f)),
                  0, CELL_BATTERY_W)
      : 0;
  for (int x = 0; x < fillWidth; ++x) {
    const uint16_t color = socGradient565(x / float(CELL_BATTERY_W - 1));
    for (int y = 0; y < CELL_BATTERY_H; ++y) {
      setPixel(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               x, y, color);
    }
  }
  if (data) {
    const uint16_t mark = fillWidth >= CELL_BATTERY_W / 2
        ? rgb565(0, 0, 0) : rgb565(255, 255, 255);
    constexpr int centerX = CELL_BATTERY_W / 2;
    constexpr int centerY = CELL_BATTERY_H / 2;
    if (data->current > 0.05f) {
      drawLine(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               centerX + 2, 2, centerX - 3, centerY, mark, 2);
      drawLine(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               centerX - 3, centerY, centerX + 2, centerY, mark, 2);
      drawLine(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               centerX + 2, centerY, centerX - 2, 14, mark, 2);
    } else if (data->current < -0.05f) {
      drawLine(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               centerX, 3, centerX, 12, mark, 2);
      drawLine(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               centerX - 4, 9, centerX, 13, mark, 2);
      drawLine(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
               centerX + 4, 9, centerX, 13, mark, 2);
    } else {
      for (int y = 4; y <= 12; ++y) {
        for (int x : {centerX - 4, centerX - 3, centerX + 3, centerX + 4}) {
          setPixel(cellsUi.batteryPixels, CELL_BATTERY_W, CELL_BATTERY_H,
                   x, y, mark);
        }
      }
    }
  }
  const lv_color_t stateColor = data ? C_GREEN : C_FAINT;
  lv_obj_set_style_border_color(cellsUi.batteryOutline, stateColor, 0);
  lv_obj_set_style_bg_color(cellsUi.batteryTerminal, stateColor, 0);
  lv_obj_invalidate(cellsUi.batteryCanvas);
}

void createCells() {
  if (cellsUi.screen) return;
  cellsUi.screen = createScreen();
  cellsUi.count = createLegacyHeader(cellsUi.screen, "电芯电压",
                                      &lv_font_jkbms_12, C_GREEN, "-S");
  lv_obj_add_flag(cellsUi.count, LV_OBJ_FLAG_HIDDEN);
  for (uint8_t i = 0; i < 24; ++i) {
    cellsUi.card[i] = createPanel(cellsUi.screen, 8, 24, 54, 46,
                                  CellPageLayout::CELL_RADIUS);
    lv_obj_set_style_bg_color(cellsUi.card[i], C_BG, 0);
    lv_obj_set_style_border_color(cellsUi.card[i], C_FAINT, 0);
    cellsUi.number[i] = createLabel(cellsUi.card[i], &lv_font_montserrat_8,
                                    C_DIM, 4, 6, 28);
    setLabelPrintf(cellsUi.number[i], "#%02u", i + 1);
    cellsUi.cell[i] = createLabel(cellsUi.card[i], &lv_font_montserrat_12,
                                  C_WHITE, 2, 20, 50, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(cellsUi.card[i], LV_OBJ_FLAG_HIDDEN);
  }

  legacyDivider(cellsUi.screen, 8, CellPageLayout::SUMMARY_TOP, 225, 1);
  legacyDivider(cellsUi.screen, CellPageLayout::SUMMARY_DIVIDER_X1,
                CellPageLayout::SUMMARY_TOP + 7, 1,
                CellPageLayout::SUMMARY_BOTTOM - CellPageLayout::SUMMARY_TOP - 14);
  legacyDivider(cellsUi.screen, CellPageLayout::SUMMARY_DIVIDER_X2,
                CellPageLayout::SUMMARY_TOP + 7, 1,
                CellPageLayout::SUMMARY_BOTTOM - CellPageLayout::SUMMARY_TOP - 14);

  cellsUi.battery = lv_obj_create(cellsUi.screen);
  lv_obj_remove_style_all(cellsUi.battery);
  lv_obj_set_pos(cellsUi.battery, CellPageLayout::BATTERY_X,
                  CellPageLayout::BATTERY_Y);
  lv_obj_set_size(cellsUi.battery, 45, CellPageLayout::BATTERY_H);
  cellsUi.batteryOutline = createPanel(cellsUi.battery, 0, 0,
                                       CellPageLayout::BATTERY_W,
                                       CellPageLayout::BATTERY_H, 4);
  lv_obj_set_style_bg_color(cellsUi.batteryOutline, C_BG, 0);
  lv_obj_set_style_border_color(cellsUi.batteryOutline, C_FAINT, 0);
  cellsUi.batteryPixels = allocCanvasPixels(CELL_BATTERY_W, CELL_BATTERY_H,
                                             "cell battery");
  if (cellsUi.batteryPixels) {
    cellsUi.batteryCanvas = lv_canvas_create(cellsUi.batteryOutline);
    lv_canvas_set_buffer(cellsUi.batteryCanvas, cellsUi.batteryPixels,
                         CELL_BATTERY_W, CELL_BATTERY_H,
                         LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(cellsUi.batteryCanvas, 3, 3);
  }
  cellsUi.batteryTerminal = iconPart(
      cellsUi.battery, CellPageLayout::BATTERY_W,
      (CellPageLayout::BATTERY_H - CellPageLayout::BATTERY_TERMINAL_H) / 2,
      CellPageLayout::BATTERY_TERMINAL_W,
      CellPageLayout::BATTERY_TERMINAL_H, C_FAINT, 2);
  cellsUi.state = createLabel(cellsUi.screen, &lv_font_jkbms_12, C_GREEN,
                              4, CellPageLayout::BATTERY_STATE_Y, 56,
                              LV_TEXT_ALIGN_CENTER);

  lv_obj_t* capacityTitle = createLabel(
      cellsUi.screen, &lv_font_jkbms_12, C_DIM,
      CellPageLayout::CAPACITY_CENTER_X - 42,
      CellPageLayout::SUMMARY_LABEL_Y, 84, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(capacityTitle, "剩余容量");
  cellsUi.soc = createLabel(cellsUi.screen, &lv_font_dashboard_metric_20,
                            C_GREEN, CellPageLayout::CAPACITY_CENTER_X - 42,
                            CellPageLayout::SUMMARY_VALUE_Y, 84,
                            LV_TEXT_ALIGN_CENTER);
  cellsUi.capacity = createLabel(
      cellsUi.screen, &lv_font_dashboard_label_12, C_WHITE,
      CellPageLayout::CAPACITY_CENTER_X - 42,
      CellPageLayout::SUMMARY_DETAIL_Y, 84, LV_TEXT_ALIGN_CENTER);

  lv_obj_t* etaTitle = createLabel(
      cellsUi.screen, &lv_font_jkbms_12, C_DIM,
      CellPageLayout::STATUS_CENTER_X - 38,
      CellPageLayout::SUMMARY_LABEL_Y, 76, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(etaTitle, "充满时间");
  cellsUi.eta = createLabel(cellsUi.screen, &lv_font_montserrat_20, C_GREEN,
                            CellPageLayout::STATUS_CENTER_X - 39,
                            CellPageLayout::SUMMARY_VALUE_Y, 78,
                            LV_TEXT_ALIGN_CENTER);
  cellsUi.chargeCurrent = createLabel(
      cellsUi.screen, &lv_font_dashboard_label_12, C_WHITE,
      CellPageLayout::STATUS_CENTER_X - 38,
      CellPageLayout::SUMMARY_DETAIL_Y, 76, LV_TEXT_ALIGN_CENTER);
  addLegacyPageDots(cellsUi.screen, 2);
  drawCellBattery(nullptr);
}

void createGps() {
  if (gpsUi.screen) return;
  gpsUi.screen = createScreen();
  createHeader(gpsUi.screen, "GPS 详细数据", 3);
  gpsUi.state = createLabel(gpsUi.screen, &lv_font_montserrat_8, C_DIM, 166, 7, 66, LV_TEXT_ALIGN_RIGHT);
  lv_obj_add_flag(gpsUi.state, LV_OBJ_FLAG_HIDDEN);
  gpsUi.speed = createLabel(gpsUi.screen, &lv_font_manrope_72, C_WHITE, 8, 27, 150, LV_TEXT_ALIGN_CENTER);
  lv_obj_t* unit = createLabel(gpsUi.screen, &lv_font_montserrat_10, C_DIM, 152, 72, 48);
  lv_label_set_text(unit, "km/h");
  lv_obj_t* topRight = createPanel(gpsUi.screen, 168, 38, 64, 58, 12);
  gpsUi.satellites = createLabel(topRight, &lv_font_montserrat_20, C_WHITE, 8, 8, 48, LV_TEXT_ALIGN_CENTER);
  lv_obj_t* satUnit = createLabel(topRight, &lv_font_jkbms_12, C_DIM, 8, 35, 48, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(satUnit, "卫星");

  lv_obj_t* accuracy = createPanel(gpsUi.screen, 8, 108, 224, 54, 12);
  gpsUi.hdop = createLabel(accuracy, &lv_font_montserrat_16, C_WHITE, 12, 8, 92);
  gpsUi.altitude = createLabel(accuracy, &lv_font_montserrat_16, C_WHITE, 116, 8, 96);
  gpsUi.heading = createLabel(accuracy, &lv_font_montserrat_10, C_DIM, 12, 35, 200);
  gpsUi.coordinates = createLabel(gpsUi.screen, &lv_font_montserrat_12, C_WHITE, 8, 176, 224);
  lv_obj_set_height(gpsUi.coordinates, 36);
  lv_label_set_long_mode(gpsUi.coordinates, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_line_space(gpsUi.coordinates, 5, 0);
  lv_obj_t* tripPanel = createPanel(gpsUi.screen, 8, 231, 107, 58, 12);
  lv_obj_t* maxPanel = createPanel(gpsUi.screen, 125, 231, 107, 58, 12);
  lv_obj_t* tripTitle = createLabel(tripPanel, &lv_font_montserrat_8, C_DIM, 9, 7, 89);
  lv_label_set_text(tripTitle, "TRIP");
  lv_obj_t* maxTitle = createLabel(maxPanel, &lv_font_montserrat_8, C_DIM, 9, 7, 89);
  lv_label_set_text(maxTitle, "MAX SPEED");
  gpsUi.trip = createLabel(tripPanel, &lv_font_montserrat_16, C_WHITE, 9, 28, 89);
  gpsUi.maxSpeed = createLabel(maxPanel, &lv_font_montserrat_16, C_WHITE, 9, 28, 89);
}

void createSettings() {
  if (settingsUi.screen) return;
  settingsUi.screen = createScreen();
  createHeader(settingsUi.screen, "设置", 0);
  for (uint8_t i = 0; i < 6; ++i) {
    settingsUi.rows[i] = createPanel(settingsUi.screen, 8, 36 + i * 35, 224, 31, 9);
    settingsUi.labels[i] = createLabel(settingsUi.rows[i], &lv_font_jkbms_12, C_DIM, 10, 9, 116);
    settingsUi.values[i] = createLabel(settingsUi.rows[i], &lv_font_jkbms_12, C_WHITE, 126, 9, 88, LV_TEXT_ALIGN_RIGHT);
  }
  lv_obj_t* footer = createPanel(settingsUi.screen, 8, 247, 224, 64, 10);
  settingsUi.wifi = createLabel(footer, &lv_font_jkbms_12, C_DIM, 9, 3, 206);
  lv_obj_set_height(settingsUi.wifi, 38);
  lv_label_set_long_mode(settingsUi.wifi, LV_LABEL_LONG_WRAP);
  settingsUi.ap = createLabel(footer, &lv_font_jkbms_12, C_DIM, 9, 46, 206);
  lv_label_set_long_mode(settingsUi.ap, LV_LABEL_LONG_DOT);
}

}  // namespace

void lvglUiInit() {
  if (ready) return;
  ready = display_lvgl_handle() != nullptr;
}

void lvglUiShowClock(const ClockView& view) {
  if (!ready) return;
  createHome();
  loadPage(home.screen, Page::HOME);
  lv_obj_set_style_text_color(home.statusWifi,
                              view.wifiConnected ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(home.statusGps,
                              view.gpsActive ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(home.statusBle, C_FAINT, 0);
  lv_label_set_text(home.time, view.timeText);
  const char* district = view.weatherDistrict && *view.weatherDistrict
      ? view.weatherDistrict : "集美区";
  // Reverse geocoding can return uncommon place-name glyphs. Never render a
  // missing-glyph square: retain the cached/default district until supported.
  lv_label_set_text(home.location,
                    uiFontSupports(district) ? district : "集美区");
  if (view.weatherOnline) {
    lv_label_set_text_fmt(home.temperature, "%ld°", lroundf(view.weatherTemperatureC));
    lv_label_set_text_fmt(home.humidity, "%u%%", view.weatherHumidity);
  } else {
    lv_label_set_text(home.temperature, "-°");
    lv_label_set_text(home.humidity, "-%");
  }
  const uint8_t iconCode = view.weatherOnline ? view.weatherCode : 3;
  loadWeatherMedia(iconCode);
  if (home.iconCode != iconCode) {
    home.iconCode = iconCode;
    rebuildWeatherIcon(home.weatherIcon, iconCode);
  }
  lv_obj_set_style_opa_layered(home.weatherIcon,
                               view.weatherOnline ? LV_OPA_COVER : LV_OPA_30, 0);
  lv_obj_set_style_opa_layered(home.humidityIcon,
                               view.weatherOnline ? LV_OPA_COVER : LV_OPA_30, 0);
  updateHomeWeatherMetrics(view);
  if (home.launcherVisible != view.launcherVisible) {
    home.launcherVisible = view.launcherVisible;
    animateY(home.launcher, view.launcherVisible ? 148 : 330);
  }
  const uint8_t count = std::min<uint8_t>(view.enabledAppCount,
                                          APP_MAX_LAUNCHER_APPS);
  for (uint8_t slot = 0; slot < 3; ++slot) {
    const bool selected = slot == 1;
    const uint8_t index = launcherWrap(view.selectedAppIndex,
                                       static_cast<int>(slot) - 1, count);
    const char* name = count ? view.launcherAppNames[index] : "";
    const uint8_t appId = count ? view.launcherAppIds[index] : 0;
    const lv_color_t color = selected ? C_GREEN : C_DIM;
    lv_label_set_text(home.launcherName[slot], name ? name : "");
    // The micro font intentionally has a compact ASCII-only glyph set.  Keep
    // launcher guidance ASCII so missing CJK glyphs never render as squares.
    lv_label_set_text(home.launcherHint[slot], selected ? "PRESS NEXT / HOLD OPEN" :
                                                  slot == 0 ? "PREVIOUS" : "NEXT");
    lv_obj_set_style_text_color(home.launcherName[slot], selected ? C_WHITE : C_DIM, 0);
    lv_obj_set_style_text_color(home.launcherHint[slot], selected ? C_GREEN : C_FAINT, 0);
    lv_obj_set_style_bg_color(home.launcherRow[slot], selected ? C_CARD : C_CARD_ALT, 0);
    lv_obj_set_style_bg_opa(home.launcherRow[slot], selected ? LV_OPA_COVER : LV_OPA_30, 0);
    lv_obj_set_style_opa(home.launcherRow[slot], selected ? LV_OPA_COVER : LV_OPA_60, 0);
    rebuildLauncherIcon(home.launcherIcon[slot], appId, color);
  }
  if (view.launcherVisible && home.launcherSelected != view.selectedAppIndex) {
    home.launcherSelected = view.selectedAppIndex;
    lv_obj_fade_in(home.launcherRow[1], 140, 0);
  }
}

void lvglUiShowInstrument(const BmsData* data, const GpsState& gps,
                          uint32_t bmsRevision) {
  if (!ready) return;
  createInstrument();
  loadPage(instrument.screen, Page::INSTRUMENT);
  lv_obj_set_style_text_color(instrument.statusWifi,
                              wifiStaConnected() ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(instrument.statusGps,
                              gps.valid ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(instrument.statusBle, data ? C_WHITE : C_FAINT, 0);
  if (gps.speedValid) {
    setLabelPrintf(instrument.speed, "%.0f", gps.speedKmh);
  } else {
    lv_label_set_text(instrument.speed, "00");
  }
  if (data) {
    setLabelPrintf(instrument.voltage, "%.0f", data->totalVoltage);
    setLabelPrintf(instrument.power, "%.0f", fabsf(data->power));
    setLabelPrintf(instrument.current, "%.1f", fabsf(data->current));
    lv_label_set_text_fmt(instrument.soc, "%u", data->soc);
    setLabelPrintf(instrument.cellDiff, "%.0f", data->cellDiff);
    lv_obj_set_style_text_color(instrument.voltage, C_BLUE, 0);
    lv_obj_set_style_text_color(instrument.current,
                                data->current < 0 ? C_RED : C_BLUE, 0);
    lv_obj_set_style_text_color(instrument.soc,
                                socGradientLv(data->soc / 100.0f), 0);
    lv_obj_set_style_text_color(instrument.cellDiff,
                                data->cellDiff > 80.0f ? C_RED :
                                (data->cellDiff > 30.0f ? C_YELLOW : C_GREEN), 0);
    lv_label_set_text_fmt(instrument.batteryValue, "%u%%", data->soc);
    lv_bar_set_value(instrument.batteryBar, data->soc, LV_ANIM_ON);
    if (instrument.lastSampleRevision != bmsRevision) {
      instrument.lastSampleRevision = bmsRevision;
      if (instrument.historyCount < POWER_HISTORY_POINTS) {
        instrument.history[instrument.historyCount++] = data->power;
      } else {
        memmove(instrument.history, instrument.history + 1,
                (POWER_HISTORY_POINTS - 1) * sizeof(float));
        instrument.history[POWER_HISTORY_POINTS - 1] = data->power;
      }
      drawPowerChart(true);
    }
  } else {
    lv_label_set_text(instrument.voltage, "-");
    lv_label_set_text(instrument.power, "0000");
    lv_label_set_text(instrument.current, "-");
    lv_label_set_text(instrument.soc, "-");
    lv_label_set_text(instrument.cellDiff, "-");
    lv_label_set_text(instrument.batteryValue, "-");
    lv_bar_set_value(instrument.batteryBar, 0, LV_ANIM_OFF);
  }
}

void lvglUiShowBmsDetail(const BmsData* data, uint32_t bmsRevision) {
  if (!ready) return;
  createBms();
  loadPage(bmsUi.screen, Page::BMS);
  const bool valid = data && data->valid;
  lv_obj_set_style_text_color(bmsUi.statusWifi,
                              wifiStaConnected() ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(bmsUi.statusGps,
                              gpsGetState().valid ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(bmsUi.statusBle, valid ? C_WHITE : C_FAINT, 0);
  if (!valid) {
    lv_label_set_text(bmsUi.state, "--");
    lv_obj_set_style_text_color(bmsUi.state, C_DIM, 0);
    lv_obj_set_style_border_color(bmsUi.statePanel, C_FAINT, 0);
    lv_label_set_text(bmsUi.power, "0000");
    lv_label_set_text(bmsUi.totalVoltage, "-");
    lv_label_set_text(bmsUi.current, "-");
    lv_label_set_text(bmsUi.soc, "-");
    for (lv_obj_t* field : bmsUi.temp) lv_label_set_text(field, "-");
    static const char* titles[3] = {"dV", "L#-", "H#-"};
    for (uint8_t i = 0; i < 3; ++i) {
      lv_label_set_text(bmsUi.bottomTitle[i], titles[i]);
      lv_label_set_text(bmsUi.bottomValue[i], "-");
    }
    lv_obj_set_style_text_color(bmsUi.power, C_DIM, 0);
    lv_obj_set_style_text_color(bmsUi.totalVoltage, C_DIM, 0);
    lv_obj_set_style_text_color(bmsUi.current, C_DIM, 0);
    lv_obj_set_style_text_color(bmsUi.soc, C_DIM, 0);
    updateBmsSocBar(false, 0);
    drawBmsChart(false);
    return;
  }

  const char* state = data->current < -0.05f ? "放电" :
                      data->current > 0.05f ? "充电" : "静置";
  lv_label_set_text(bmsUi.state, state);
  lv_obj_set_style_text_color(bmsUi.state, C_GREEN, 0);
  lv_obj_set_style_border_color(bmsUi.statePanel, C_GREEN, 0);
  setLabelPrintf(bmsUi.power, "%.0f", fabsf(data->power));
  setLabelPrintf(bmsUi.totalVoltage,
                 data->totalVoltage >= 100.0f ? "%.1f" : "%.2f",
                 data->totalVoltage);
  setLabelPrintf(bmsUi.current,
                 fabsf(data->current) >= 100.0f ? "%+.0f" : "%+.1f",
                 data->current);
  setLabelPrintf(bmsUi.soc, "%u", data->soc);
  lv_obj_set_style_text_color(bmsUi.power, C_WHITE, 0);
  lv_obj_set_style_text_color(bmsUi.totalVoltage, C_WHITE, 0);
  lv_obj_set_style_text_color(bmsUi.current,
                              data->current < 0.0f ? C_ORANGE : C_GREEN, 0);
  lv_obj_set_style_text_color(bmsUi.soc,
                              socGradientLv(data->soc / 100.0f), 0);
  for (uint8_t i = 0; i < 3; ++i) {
    setLabelPrintf(bmsUi.temp[i], "%.1f°", data->temp[i]);
  }
  setLabelPrintf(bmsUi.bottomTitle[0], "dV");
  setLabelPrintf(bmsUi.bottomTitle[1], "L#%u", data->minCellIdx + 1);
  setLabelPrintf(bmsUi.bottomTitle[2], "H#%u", data->maxCellIdx + 1);
  setLabelPrintf(bmsUi.bottomValue[0], "%03d mV",
                 constrain(static_cast<int>(lroundf(data->cellDiff)), 0, 999));
  setLabelPrintf(bmsUi.bottomValue[1], "%.3f V", data->minCell);
  setLabelPrintf(bmsUi.bottomValue[2], "%.3f V", data->maxCell);
  updateBmsSocBar(true, data->soc);
  if (bmsUi.lastSampleRevision != bmsRevision) {
    bmsUi.lastSampleRevision = bmsRevision;
    pushBmsPower(data->power);
    drawBmsChart(true);
  }
}

void lvglUiShowCells(const BmsData* data) {
  if (!ready) return;
  createCells();
  loadPage(cellsUi.screen, Page::CELLS);
  const bool valid = data && data->valid;
  const uint8_t visibleCells = valid
      ? std::min<uint16_t>(data->cellCount, 24) : 0;
  const bool layoutChanged = cellsUi.layoutCellCount != visibleCells;
  if (valid) setLabelPrintf(cellsUi.count, "%uS", data->cellCount);
  else lv_label_set_text(cellsUi.count, "-S");
  lv_obj_set_style_text_color(cellsUi.count, valid ? C_WHITE : C_DIM, 0);
  const int columns = CellPageLayout::GRID_COLS;
  const int rows = std::max(1, (visibleCells + columns - 1) / columns);
  const int gridWidth = CellPageLayout::GRID_RIGHT -
                        CellPageLayout::GRID_LEFT + 1;
  const int gridHeight = CellPageLayout::GRID_BOTTOM -
                         CellPageLayout::GRID_TOP + 1;
  const int cellWidth = (gridWidth - (columns - 1) *
                         CellPageLayout::GRID_GAP_X) / columns;
  const int availableHeight = (gridHeight - (rows - 1) *
                               CellPageLayout::GRID_GAP_Y) / rows;
  const int cellHeight = std::min(46, availableHeight);
  for (uint8_t i = 0; i < 24; ++i) {
    if (i < visibleCells) {
      const int column = i % columns;
      const int row = i / columns;
      const int x = CellPageLayout::GRID_LEFT +
                    column * (cellWidth + CellPageLayout::GRID_GAP_X);
      const int y = CellPageLayout::GRID_TOP +
                    row * (cellHeight + CellPageLayout::GRID_GAP_Y);
      if (layoutChanged) {
        lv_obj_set_pos(cellsUi.card[i], x, y);
        lv_obj_set_size(cellsUi.card[i], cellWidth, cellHeight);
      }
      lv_obj_clear_flag(cellsUi.card[i], LV_OBJ_FLAG_HIDDEN);
      const int groupTop = std::max(1, (cellHeight - 28) / 2);
      if (layoutChanged) {
        lv_obj_set_pos(cellsUi.number[i], 4, groupTop);
        lv_obj_set_pos(cellsUi.cell[i], 2, groupTop + 10);
        lv_obj_set_width(cellsUi.cell[i], cellWidth - 4);
      }
      setLabelPrintf(cellsUi.cell[i], "%.3f", data->cellVoltage[i]);
      const lv_color_t color = i == data->maxCellIdx ? C_RED :
                               i == data->minCellIdx ? C_GREEN : C_WHITE;
      lv_obj_set_style_text_color(cellsUi.cell[i], color, 0);
      lv_obj_set_style_border_color(cellsUi.card[i],
                                    i == data->maxCellIdx ? C_RED :
                                    i == data->minCellIdx ? C_GREEN : C_FAINT,
                                    0);
    } else {
      lv_obj_add_flag(cellsUi.card[i], LV_OBJ_FLAG_HIDDEN);
    }
  }
  cellsUi.layoutCellCount = visibleCells;
  drawCellBattery(valid ? data : nullptr);
  if (!valid) {
    lv_label_set_text(cellsUi.state, "-");
    lv_label_set_text(cellsUi.soc, "--%");
    lv_label_set_text(cellsUi.capacity, "--.- Ah");
    lv_label_set_text(cellsUi.eta, "--:--");
    lv_label_set_text(cellsUi.chargeCurrent, "--.- A");
    lv_obj_set_style_text_color(cellsUi.state, C_DIM, 0);
    lv_obj_set_style_text_color(cellsUi.soc, C_DIM, 0);
    lv_obj_set_style_text_color(cellsUi.eta, C_DIM, 0);
    return;
  }

  const char* state = data->current > 0.05f ? "充电" :
                      data->current < -0.05f ? "放电" : "静置";
  lv_label_set_text(cellsUi.state, state);
  setLabelPrintf(cellsUi.soc, "%u%%", data->soc);
  char capacity[16];
  formatRemainingCapacity(*data, capacity, sizeof(capacity));
  setLabelPrintf(cellsUi.capacity, "%s Ah", capacity);
  char eta[16];
  const bool etaValid = formatChargeEta(*data, eta, sizeof(eta));
  lv_label_set_text(cellsUi.eta, eta);
  setLabelPrintf(cellsUi.chargeCurrent, "%.1f A",
                 data->current > 0.05f ? data->current : 0.0f);
  lv_obj_set_style_text_color(cellsUi.state, C_GREEN, 0);
  lv_obj_set_style_text_color(cellsUi.soc,
                              socGradientLv(data->soc / 100.0f), 0);
  lv_obj_set_style_text_color(cellsUi.capacity,
                              hasRemainingCapacity(*data) ? C_WHITE : C_DIM, 0);
  lv_obj_set_style_text_color(cellsUi.eta, etaValid ? C_GREEN : C_DIM, 0);
  lv_obj_set_style_text_color(cellsUi.chargeCurrent, C_WHITE, 0);
}

void lvglUiShowUnavailable(const char* title, uint8_t page) {
  (void)title;
  if (page == 1) lvglUiShowBmsDetail(nullptr, 0);
  else if (page == 2) lvglUiShowCells(nullptr);
  else lvglUiShowInstrument(nullptr, GpsState{}, 0);
}

void lvglUiShowGps(const GpsState& gps) {
  if (!ready) return;
  createGps();
  loadPage(gpsUi.screen, Page::GPS);
  lv_label_set_text(gpsUi.state, gps.valid ? "FIX" : "NO FIX");
  lv_obj_set_style_text_color(gpsUi.state, gps.valid ? C_GREEN : C_DIM, 0);
  if (gps.speedValid) setLabelPrintf(gpsUi.speed, "%.0f", gps.speedKmh);
  else lv_label_set_text(gpsUi.speed, "-");
  if (gps.detailsValid) {
    lv_label_set_text_fmt(gpsUi.satellites, "%u", gps.satellites);
    setLabelPrintf(gpsUi.hdop, "HDOP %.1f", gps.hdopX10 / 10.0f);
    setLabelPrintf(gpsUi.altitude, "ALT %.0f m", gps.altitudeM);
  } else {
    lv_label_set_text(gpsUi.satellites, "-");
    lv_label_set_text(gpsUi.hdop, "HDOP -");
    lv_label_set_text(gpsUi.altitude, "ALT -");
  }
  if (gps.speedValid) setLabelPrintf(gpsUi.heading, "HEADING %.0f°", gps.headingDeg);
  else lv_label_set_text(gpsUi.heading, "HEADING -");
  if (gps.valid) setLabelPrintf(gpsUi.coordinates, "LAT  %.6f\nLON  %.6f", gps.latitude, gps.longitude);
  else lv_label_set_text(gpsUi.coordinates, "LAT  -\nLON  -");
  if (gps.valid) setLabelPrintf(gpsUi.trip, "%.2f km", gps.tripKm);
  else lv_label_set_text(gpsUi.trip, "-");
  if (gps.speedValid) setLabelPrintf(gpsUi.maxSpeed, "%.0f km/h", gps.maxSpeedKmh);
  else lv_label_set_text(gpsUi.maxSpeed, "-");
}

void lvglUiShowSettings(const SettingsMenuItem* items, uint8_t itemCount,
                        uint8_t selected, bool editing, const char* wifiInfo,
                        const char* apInfo) {
  if (!ready) return;
  createSettings();
  loadPage(settingsUi.screen, Page::SETTINGS);
  const uint8_t visible = std::min<uint8_t>(itemCount, 6);
  uint8_t first = selected > 2 ? selected - 2 : 0;
  if (first + visible > itemCount) first = itemCount > visible ? itemCount - visible : 0;
  for (uint8_t row = 0; row < 6; ++row) {
    if (row >= visible) {
      lv_obj_add_flag(settingsUi.rows[row], LV_OBJ_FLAG_HIDDEN);
      continue;
    }
    lv_obj_clear_flag(settingsUi.rows[row], LV_OBJ_FLAG_HIDDEN);
    const uint8_t index = first + row;
    lv_label_set_text(settingsUi.labels[row], items[index].label);
    lv_label_set_text(settingsUi.values[row], items[index].value);
    const bool active = index == selected;
    lv_obj_set_style_bg_color(settingsUi.rows[row], active ? C_CARD_ALT : C_CARD, 0);
    lv_obj_set_style_text_color(settingsUi.labels[row], active ? C_WHITE : C_DIM, 0);
    lv_obj_set_style_text_color(settingsUi.values[row], active ? C_GREEN : C_WHITE, 0);
    lv_obj_set_style_outline_width(settingsUi.rows[row], active && editing ? 1 : 0, 0);
    lv_obj_set_style_outline_color(settingsUi.rows[row], C_GREEN, 0);
  }
  const bool addressDetails = wifiInfo && strncmp(wifiInfo, "IPv4 ", 5) == 0;
  lv_obj_set_style_text_font(settingsUi.wifi,
                             addressDetails ? &lv_font_montserrat_8
                                            : &lv_font_jkbms_12, 0);
  lv_obj_set_style_text_line_space(settingsUi.wifi, addressDetails ? 3 : 0, 0);
  lv_label_set_text(settingsUi.wifi,
                    (addressDetails || uiFontSupports(wifiInfo))
                        ? wifiInfo : "WiFi 已配置");
  lv_label_set_text(settingsUi.ap,
                    uiFontSupports(apInfo) ? apInfo : "热点已开启");
}

#undef ClockView
#undef BmsData
#undef GpsState
#undef SettingsMenuItem

namespace {

LegacyBmsData toLegacyBms(const AppSnapshot& snapshot) {
  LegacyBmsData result;
  const auto& source = snapshot.bms;
  result.valid = source.valid;
  result.totalVoltage = source.total_voltage;
  result.current = source.current;
  result.power = source.power;
  result.soc = source.soc;
  result.cellCount = std::min<uint16_t>(source.cell_count, 24);
  for (uint16_t index = 0; index < result.cellCount; ++index) {
    result.cellVoltage[index] = source.cell_voltage[index];
  }
  result.minCell = source.min_cell;
  result.maxCell = source.max_cell;
  result.minCellIdx = source.min_cell_index;
  result.maxCellIdx = source.max_cell_index;
  result.cellDiff = source.cell_diff_mv;
  std::copy(std::begin(source.temperature_c), std::end(source.temperature_c),
            std::begin(result.temp));
  result.chargeMOS = source.charge_mos;
  result.dischargeMOS = source.discharge_mos;
  result.remainingCapacity = source.remaining_capacity_mah;
  result.cycleCount = source.cycle_count;
  result.faultCode = source.fault_code;
  return result;
}

LegacyGpsState toLegacyGps(const AppSnapshot& snapshot) {
  LegacyGpsState result;
  const auto& source = snapshot.gps;
  result.valid = source.valid;
  result.speedValid = source.speed_valid;
  result.detailsValid = source.details_valid;
  result.speedKmh = source.speed_kmh;
  result.maxSpeedKmh = source.max_speed_kmh;
  result.tripKm = source.trip_km;
  result.headingDeg = source.heading_deg;
  result.altitudeM = source.altitude_m;
  result.satellites = source.satellites;
  result.hdopX10 = source.hdop_x10;
  result.hasFix = source.has_fix;
  result.latitude = source.latitude;
  result.longitude = source.longitude;
  return result;
}

const char* weatherText(uint8_t code) {
  if (code <= 1) return "晴朗";
  if (code <= 3) return "多云";
  if (code <= 48) return "雾";
  if (code <= 67) return "降雨";
  if (code <= 77) return "降雪";
  if (code <= 82) return "阵雨";
  return "雷暴";
}

const char* sleepText(uint32_t seconds) {
  switch (seconds) {
    case 0: return "关闭";
    case 60: return "1 分钟";
    case 180: return "3 分钟";
    case 300: return "5 分钟";
    case 600: return "10 分钟";
    case 1800: return "30 分钟";
    default: return "自定义";
  }
}

LegacyClockView toLegacyClock(const AppSnapshot& snapshot) {
  LegacyClockView view;
  const time_t now = time(nullptr);
  view.valid = now >= 1704067200;
  static const char* weekdays[] = {
      "星期日", "星期一", "星期二", "星期三",
      "星期四", "星期五", "星期六"};
  if (view.valid) {
    tm local{};
    localtime_r(&now, &local);
    snprintf(view.timeText, sizeof(view.timeText), "%02d:%02d",
             local.tm_hour, local.tm_min);
    snprintf(view.secondsText, sizeof(view.secondsText), "%02d", local.tm_sec);
    strftime(view.dateText, sizeof(view.dateText), "%Y.%m.%d", &local);
    view.weekdayText = weekdays[local.tm_wday];
    view.second = static_cast<uint8_t>(local.tm_sec);
    view.syncText = "时间有效";
  } else {
    view.weekdayText = "等待卫星授时";
    view.syncText = "未校时";
  }

  const auto& weather = snapshot.weather;
  view.weatherOnline = weather.valid;
  view.weatherLive = weather.fetched_online && snapshot.wifi_connected;
  view.weatherTemperatureC = weather.temperature_c;
  view.weatherHumidity = weather.humidity;
  view.weatherCode = weather.weather_code;
  view.weatherApparentC = weather.apparent_temperature_c;
  view.weatherWindSpeedKmh = weather.wind_speed_kmh;
  view.weatherWindGustKmh = weather.wind_gust_kmh;
  view.weatherPressureHpa = weather.surface_pressure_hpa;
  view.weatherVisibilityKm = weather.visibility_km;
  view.weatherWindDirectionDeg = weather.wind_direction_deg;
  view.weatherCloudCover = weather.cloud_cover;
  view.weatherHourlyCount = std::min<uint8_t>(weather.hourly_count,
                                               APP_WEATHER_HOURS);
  for (uint8_t index = 0; index < view.weatherHourlyCount; ++index) {
    view.weatherHourlyC[index] = weather.hourly_temperature_c[index];
    view.weatherHourlyHumidity[index] = weather.hourly_humidity[index];
  }
  view.weatherDistrict = weather.district;
  view.weatherText = weatherText(weather.weather_code);
  view.wifiConnected = snapshot.wifi_connected;
  view.gpsActive = snapshot.gps.valid;
  view.launcherVisible = snapshot.launcher_visible;
  view.selectedAppName = snapshot.launcher_app_name;
  view.selectedAppIndex = snapshot.launcher_selected;
  view.enabledAppCount = snapshot.launcher_count;
  for (uint8_t index = 0; index < APP_MAX_LAUNCHER_APPS; ++index) {
    view.launcherAppNames[index] = snapshot.launcher_app_names[index];
    view.launcherAppIds[index] = snapshot.launcher_app_ids[index];
  }
  return view;
}

lv_obj_t* messageScreen = nullptr;
lv_obj_t* messageTitle = nullptr;
lv_obj_t* messageBody = nullptr;

struct NasUi {
  lv_obj_t* screen = nullptr;
  lv_obj_t* state = nullptr;
  lv_obj_t* statusWifi = nullptr;
  lv_obj_t* statusGps = nullptr;
  lv_obj_t* statusBle = nullptr;
  lv_obj_t* cpu = nullptr;
  lv_obj_t* memory = nullptr;
  lv_obj_t* temperature = nullptr;
  lv_obj_t* download = nullptr;
  lv_obj_t* upload = nullptr;
  lv_obj_t* chart = nullptr;
  lv_obj_t* diskLabel[APP_NAS_DISK_COUNT]{};
  lv_obj_t* diskBar[APP_NAS_DISK_COUNT]{};
  uint16_t* chartPixels = nullptr;
  uint32_t downHistory[POWER_HISTORY_POINTS]{};
  uint32_t upHistory[POWER_HISTORY_POINTS]{};
  uint8_t historyCount = 0;
  // The graph follows recent traffic rather than holding a one-off burst as
  // its scale for the whole 60-second history.  Older bursts remain visible
  // at the top edge, while the current low-rate trace stays readable.
  uint32_t networkScalePeak = 0;
  uint32_t lastRevision = 0;
};

NasUi nasUi;

void createMessageScreen() {
  if (messageScreen) return;
  messageScreen = createScreen();
  messageTitle = createLabel(messageScreen, &lv_font_jkbms_16, C_GREEN,
                             8, 78, 224, LV_TEXT_ALIGN_CENTER);
  messageBody = createLabel(messageScreen, &lv_font_jkbms_16, C_DIM,
                            8, 126, 224, LV_TEXT_ALIGN_CENTER);
  // The generic message screen starts as a single-line notice.  NAS status is
  // a compact multi-line dashboard, so override that default clipping mode.
  lv_obj_set_size(messageBody, 224, 108);
  lv_label_set_long_mode(messageBody, LV_LABEL_LONG_WRAP);
}

void createNasScreen() {
  if (nasUi.screen) return;
  nasUi.screen = createScreen();
  lv_obj_t* title = createLabel(nasUi.screen, &lv_font_jkbms_12, C_WHITE,
                                7, 5, 125);
  lv_label_set_text(title, "UGOS Monitor");
  nasUi.state = createLabel(nasUi.screen, &lv_font_dashboard_micro_7, C_DIM,
                            128, 8, 40, LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(nasUi.state, "OFFLINE");
  nasUi.statusWifi = createLabel(nasUi.screen, &lv_font_montserrat_10,
                                 C_FAINT, 174, 5, 16, LV_TEXT_ALIGN_CENTER);
  nasUi.statusGps = createLabel(nasUi.screen, &lv_font_montserrat_10,
                                C_FAINT, 194, 5, 16, LV_TEXT_ALIGN_CENTER);
  nasUi.statusBle = createLabel(nasUi.screen, &lv_font_montserrat_10,
                                C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(nasUi.statusWifi, LV_SYMBOL_WIFI);
  lv_label_set_text(nasUi.statusGps, LV_SYMBOL_GPS);
  lv_label_set_text(nasUi.statusBle, LV_SYMBOL_BLUETOOTH);

  // This 3-column metric strip intentionally mirrors the weather clock's
  // bottom indicators: one shared panel, value above, muted label below.
  lv_obj_t* metrics = createPanel(nasUi.screen, 8, 25, 224, 62, 10);
  const char* metricTitles[3] = {"CPU", "MEM", "TEMP"};
  const lv_color_t metricColors[3] = {C_BLUE, C_GREEN, C_ORANGE};
  for (uint8_t index = 0; index < 3; ++index) {
    const int x = index * 74;
    if (index) iconPart(metrics, x, 8, 1, 46, C_FAINT, 0);
    // Color-coded shape icons: no icon-font dependency, so they cannot turn
    // into missing-character squares on the display.
    if (index == 0) {
      // CPU: blue chip body, dark core and pins on all four sides.
      iconPart(metrics, x + 9, 9, 11, 11, C_BLUE, 3);
      iconPart(metrics, x + 11, 11, 7, 7, C_CARD, 1);
      iconPart(metrics, x + 11, 7, 2, 3, C_BLUE, 0);
      iconPart(metrics, x + 16, 7, 2, 3, C_BLUE, 0);
      iconPart(metrics, x + 11, 19, 2, 3, C_BLUE, 0);
      iconPart(metrics, x + 16, 19, 2, 3, C_BLUE, 0);
      iconPart(metrics, x + 7, 11, 3, 2, C_BLUE, 0);
      iconPart(metrics, x + 7, 16, 3, 2, C_BLUE, 0);
      iconPart(metrics, x + 19, 11, 3, 2, C_BLUE, 0);
      iconPart(metrics, x + 19, 16, 3, 2, C_BLUE, 0);
    } else if (index == 1) {
      // Memory: green module, recessed label and gold contacts.
      iconPart(metrics, x + 8, 10, 13, 9, C_GREEN, 2);
      iconPart(metrics, x + 10, 12, 9, 3, C_CARD, 1);
      iconPart(metrics, x + 10, 19, 2, 2, C_YELLOW, 0);
      iconPart(metrics, x + 14, 19, 2, 2, C_YELLOW, 0);
      iconPart(metrics, x + 18, 19, 2, 2, C_YELLOW, 0);
    } else {
      // Thermometer: orange stem, warm bulb and a yellow highlight.
      iconPart(metrics, x + 13, 8, 4, 11, C_ORANGE, 2);
      iconPart(metrics, x + 11, 17, 10, 6, C_ORANGE, 4);
      iconPart(metrics, x + 14, 10, 1, 8, C_YELLOW, 0);
      iconPart(metrics, x + 14, 19, 3, 2, C_YELLOW, 1);
    }
    lv_obj_t* label = createLabel(metrics, &lv_font_jkbms_12, C_DIM,
                                  x + 8, 42, 58, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(label, metricTitles[index]);
    lv_obj_t* value = createLabel(metrics, &lv_font_dashboard_metric_20,
                                  metricColors[index], x + 7, 20, 60,
                                  LV_TEXT_ALIGN_CENTER);
    if (index == 0) nasUi.cpu = value;
    else if (index == 1) nasUi.memory = value;
    else nasUi.temperature = value;
  }

  lv_obj_t* networkCard = createPanel(nasUi.screen, 8, 94, 224, 112, 10);
  nasUi.chartPixels = allocCanvasPixels(POWER_CHART_W, POWER_CHART_H,
                                        "NAS network");
  if (nasUi.chartPixels) {
    nasUi.chart = lv_canvas_create(networkCard);
    lv_canvas_set_buffer(nasUi.chart, nasUi.chartPixels, POWER_CHART_W,
                         POWER_CHART_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(nasUi.chart, 2, 1);
  }
  lv_obj_t* networkTitle = createLabel(networkCard, &lv_font_jkbms_12,
                                       C_WHITE, 8, 6, 120);
  lv_label_set_text(networkTitle, "ETH0  60 SEC");

  lv_obj_t* downIcon = createLabel(nasUi.screen, &lv_font_montserrat_10,
                                   C_BLUE, 12, 213, 12, LV_TEXT_ALIGN_CENTER);
  lv_obj_t* upIcon = createLabel(nasUi.screen, &lv_font_montserrat_10,
                                 C_GREEN, 124, 213, 12, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(downIcon, LV_SYMBOL_DOWN);
  lv_label_set_text(upIcon, LV_SYMBOL_UP);
  nasUi.download = createLabel(nasUi.screen, &lv_font_jkbms_12, C_WHITE,
                               27, 211, 88, LV_TEXT_ALIGN_LEFT);
  nasUi.upload = createLabel(nasUi.screen, &lv_font_jkbms_12, C_WHITE,
                             139, 211, 88, LV_TEXT_ALIGN_LEFT);

  // Keep the original bottom edge at y=304 while giving the volume panel a
  // little more headroom under the network-rate row.
  lv_obj_t* disks = createPanel(nasUi.screen, 8, 233, 224, 71, 10);
  lv_obj_t* disksTitle = createLabel(disks, &lv_font_jkbms_12,
                                     C_DIM, 10, 2, 100);
  lv_label_set_text(disksTitle, "VOLUMES");
  for (uint8_t index = 0; index < APP_NAS_DISK_COUNT; ++index) {
    const int column = index % 3;
    const int row = index / 3;
    const int x = 10 + column * 70;
    const int y = 16 + row * 21;
    nasUi.diskLabel[index] = createLabel(disks, &lv_font_jkbms_12,
                                         C_DIM, x, y, 59);
    nasUi.diskBar[index] = lv_bar_create(disks);
    lv_obj_set_pos(nasUi.diskBar[index], x, y + 13);
    lv_obj_set_size(nasUi.diskBar[index], 58, 4);
    lv_bar_set_range(nasUi.diskBar[index], 0, 100);
    lv_obj_set_style_bg_color(nasUi.diskBar[index], C_FAINT, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(nasUi.diskBar[index], LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(nasUi.diskBar[index], 2, LV_PART_MAIN);
    lv_obj_set_style_radius(nasUi.diskBar[index], 2, LV_PART_INDICATOR);
  }
  addPageDots(nasUi.screen, 0, 3);
}

void pushNasNetwork(uint32_t down, uint32_t up) {
  if (nasUi.historyCount < POWER_HISTORY_POINTS) {
    nasUi.downHistory[nasUi.historyCount] = down;
    nasUi.upHistory[nasUi.historyCount++] = up;
    return;
  }
  memmove(nasUi.downHistory, nasUi.downHistory + 1,
          (POWER_HISTORY_POINTS - 1) * sizeof(uint32_t));
  memmove(nasUi.upHistory, nasUi.upHistory + 1,
          (POWER_HISTORY_POINTS - 1) * sizeof(uint32_t));
  nasUi.downHistory[POWER_HISTORY_POINTS - 1] = down;
  nasUi.upHistory[POWER_HISTORY_POINTS - 1] = up;
}

void drawNasChart() {
  if (!nasUi.chartPixels || !nasUi.chart) return;
  fillCanvas(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H, rgb565(11, 11, 12));
  constexpr int plotLeft = 7;
  constexpr int plotRight = POWER_CHART_W - 7;
  constexpr int plotTop = 23;
  constexpr int plotBottom = POWER_CHART_H - 8;
  for (int x : {plotLeft, 75, 145, plotRight}) {
    drawLine(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H,
             x, plotTop, x, plotBottom, rgb565(29, 29, 31));
  }
  for (int y : {plotTop, (plotTop + plotBottom) / 2, plotBottom}) {
    drawLine(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H,
             plotLeft, y, plotRight, y, rgb565(29, 29, 31));
  }
  if (nasUi.historyCount < 2) { lv_obj_invalidate(nasUi.chart); return; }
  // A single transfer burst used to set the scale for all 60 samples.  Once
  // the burst ended, normal traffic was drawn against that stale maximum and
  // looked like a flat line.  Use the most recent four samples as the target
  // range; scale up immediately, but decay a former peak quickly and smoothly.
  constexpr uint8_t kNetworkScaleWindow = 4;
  const uint8_t firstRecent = nasUi.historyCount > kNetworkScaleWindow
      ? nasUi.historyCount - kNetworkScaleWindow : 0;
  uint32_t recentPeak = 1;
  for (uint8_t index = firstRecent; index < nasUi.historyCount; ++index) {
    recentPeak = std::max(recentPeak, nasUi.downHistory[index]);
    recentPeak = std::max(recentPeak, nasUi.upHistory[index]);
  }
  const uint32_t targetPeak = std::max<uint32_t>(1, recentPeak + recentPeak / 5);
  if (nasUi.networkScalePeak < targetPeak) {
    nasUi.networkScalePeak = targetPeak;
  } else {
    // 70% per new sample: after a burst, useful detail returns within a few
    // three-second refreshes rather than waiting for it to leave history.
    nasUi.networkScalePeak = std::max<uint32_t>(
        targetPeak, (nasUi.networkScalePeak * 70 + 99) / 100);
  }
  const uint32_t peak = std::max<uint32_t>(1, nasUi.networkScalePeak);
  auto mapY = [=](uint32_t value) {
    return plotBottom - static_cast<int>(
        static_cast<uint64_t>(std::min(value, peak)) *
        (plotBottom - plotTop) / peak);
  };
  const uint8_t offset = POWER_HISTORY_POINTS - nasUi.historyCount;
  int xs[POWER_HISTORY_POINTS];
  int downYs[POWER_HISTORY_POINTS];
  int upYs[POWER_HISTORY_POINTS];
  for (uint8_t index = 0; index < nasUi.historyCount; ++index) {
    xs[index] = plotLeft + (offset + index) * (plotRight - plotLeft) /
                (POWER_HISTORY_POINTS - 1);
    downYs[index] = mapY(nasUi.downHistory[index]);
    upYs[index] = mapY(nasUi.upHistory[index]);
  }
  drawCurveShadow(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H, xs, downYs,
                  nasUi.historyCount, plotBottom, rgb565(28, 143, 255));
  drawSmoothCurve(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H, xs, downYs,
                  nasUi.historyCount, rgb565(28, 143, 255));
  drawCurveShadow(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H, xs, upYs,
                  nasUi.historyCount, plotBottom, rgb565(0, 232, 74));
  drawSmoothCurve(nasUi.chartPixels, POWER_CHART_W, POWER_CHART_H, xs, upYs,
                  nasUi.historyCount, rgb565(0, 232, 74));
  lv_obj_invalidate(nasUi.chart);
}

void renderNasOverview(const NasState& nas, bool wifiConnected, uint32_t revision) {
  createNasScreen();
  const bool live = nas.connected && nas.valid;
  const char* state = !nas.configured ? "SETUP" : live ? "LIVE" :
                      wifiConnected ? "CONNECTING" : "NO WIFI";
  const lv_color_t stateColor = live ? C_GREEN : C_DIM;
  lv_label_set_text(nasUi.state, state);
  lv_obj_set_style_text_color(nasUi.state, stateColor, 0);
  lv_obj_set_style_text_color(nasUi.statusWifi, wifiConnected ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(nasUi.statusGps, C_FAINT, 0);
  lv_obj_set_style_text_color(nasUi.statusBle, C_FAINT, 0);
  if (!live) {
    nasUi.historyCount = 0;
    nasUi.networkScalePeak = 0;
    lv_label_set_text(nasUi.cpu, "--");
    lv_label_set_text(nasUi.memory, "--");
    lv_label_set_text(nasUi.temperature, "--");
    lv_label_set_text(nasUi.download, "--");
    lv_label_set_text(nasUi.upload, "--");
  } else {
    char rate[20];
    setLabelPrintf(nasUi.cpu, "%.0f%%", nas.cpu_percent);
    setLabelPrintf(nasUi.memory, "%.0f%%", nas.memory_percent);
    setLabelPrintf(nasUi.temperature, "%.0f°", nas.cpu_temperature_c);
    formatNetworkRate(rate, sizeof(rate), nas.lan_rx_bps);
    lv_label_set_text(nasUi.download, rate);
    formatNetworkRate(rate, sizeof(rate), nas.lan_tx_bps);
    lv_label_set_text(nasUi.upload, rate);
    if (revision != nasUi.lastRevision) {
      pushNasNetwork(nas.lan_rx_bps, nas.lan_tx_bps);
      nasUi.lastRevision = revision;
    }
  }
  for (uint8_t index = 0; index < APP_NAS_DISK_COUNT; ++index) {
    if (live && nas.disk_online[index]) {
      const float used = nas.disk_used_percent[index];
      const lv_color_t color = used >= 90.0f ? C_RED : used > 75.0f ? C_YELLOW : C_GREEN;
      setLabelPrintf(nasUi.diskLabel[index], "盘 %u  %.0f%%", index + 1, used);
      lv_obj_set_style_text_color(nasUi.diskLabel[index], color, 0);
      lv_obj_set_style_bg_color(nasUi.diskBar[index], color, LV_PART_INDICATOR);
      lv_obj_set_style_bg_opa(nasUi.diskBar[index], LV_OPA_COVER, LV_PART_INDICATOR);
      lv_bar_set_value(nasUi.diskBar[index],
                       constrain(static_cast<int>(lroundf(used)), 0, 100), LV_ANIM_OFF);
    } else {
      setLabelPrintf(nasUi.diskLabel[index], "盘 %u  --", index + 1);
      lv_obj_set_style_text_color(nasUi.diskLabel[index], C_DIM, 0);
      lv_bar_set_value(nasUi.diskBar[index], 0, LV_ANIM_OFF);
    }
  }
  drawNasChart();
  loadPage(nasUi.screen, Page::NAS);
}

struct NasAuxHeader {
  lv_obj_t* state = nullptr;
  lv_obj_t* wifi = nullptr;
  lv_obj_t* gps = nullptr;
  lv_obj_t* ble = nullptr;
};

constexpr int16_t NAS_TREND_CHART_W = 204;
constexpr int16_t NAS_TREND_CHART_H = 30;
constexpr uint8_t NAS_TREND_HISTORY_POINTS = 20;

struct NasTrendUi {
  lv_obj_t* screen = nullptr;
  NasAuxHeader header;
  lv_obj_t* value[3]{};
  lv_obj_t* detail[3]{};
  lv_obj_t* chart[3]{};
  uint16_t* pixels[3]{};
  float history[3][NAS_TREND_HISTORY_POINTS]{};
  uint8_t historyCount = 0;
  uint32_t lastSampleMs = 0;
};

struct NasStorageUi {
  lv_obj_t* screen = nullptr;
  NasAuxHeader header;
  lv_obj_t* name[APP_NAS_DISK_COUNT]{};
  lv_obj_t* percent[APP_NAS_DISK_COUNT]{};
  lv_obj_t* detail[APP_NAS_DISK_COUNT]{};
  lv_obj_t* bar[APP_NAS_DISK_COUNT]{};
};

NasTrendUi nasTrend;
NasStorageUi nasStorage;

void createNasAuxHeader(lv_obj_t* screen, NasAuxHeader& header,
                        const char* title, uint8_t selected) {
  lv_obj_t* titleLabel = createLabel(screen, &lv_font_jkbms_12, C_WHITE,
                                     7, 5, 124);
  lv_label_set_text(titleLabel, title);
  header.state = createLabel(screen, &lv_font_dashboard_micro_7, C_DIM,
                             128, 8, 40, LV_TEXT_ALIGN_RIGHT);
  header.wifi = createLabel(screen, &lv_font_montserrat_10,
                            C_FAINT, 174, 5, 16, LV_TEXT_ALIGN_CENTER);
  header.gps = createLabel(screen, &lv_font_montserrat_10,
                           C_FAINT, 194, 5, 16, LV_TEXT_ALIGN_CENTER);
  header.ble = createLabel(screen, &lv_font_montserrat_10,
                           C_FAINT, 214, 5, 16, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(header.wifi, LV_SYMBOL_WIFI);
  lv_label_set_text(header.gps, LV_SYMBOL_GPS);
  lv_label_set_text(header.ble, LV_SYMBOL_BLUETOOTH);
  addPageDots(screen, selected, 3);
}

void updateNasAuxHeader(NasAuxHeader& header, const NasState& nas,
                        bool wifiConnected) {
  const bool live = nas.connected && nas.valid;
  lv_label_set_text(header.state, !nas.configured ? "SETUP" : live ? "LIVE" :
                    wifiConnected ? "CONNECTING" : "NO WIFI");
  lv_obj_set_style_text_color(header.state, live ? C_GREEN : C_DIM, 0);
  lv_obj_set_style_text_color(header.wifi, wifiConnected ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(header.gps, C_FAINT, 0);
  lv_obj_set_style_text_color(header.ble, C_FAINT, 0);
}

void createNasTrendScreen() {
  if (nasTrend.screen) return;
  nasTrend.screen = createScreen();
  createNasAuxHeader(nasTrend.screen, nasTrend.header, "SYSTEM TRENDS", 1);
  const char* titles[3] = {"CPU LOAD", "MEMORY", "CPU TEMP"};
  const char* details[3] = {"FREQ", "MEM", "FAN"};
  const lv_color_t colors[3] = {C_BLUE, C_GREEN, C_ORANGE};
  for (uint8_t index = 0; index < 3; ++index) {
    const int y = 26 + index * 86;
    lv_obj_t* panel = createPanel(nasTrend.screen, 8, y, 224, 80, 10);
    lv_obj_t* title = createLabel(panel, &lv_font_jkbms_12, C_DIM,
                                  9, 5, 100);
    lv_label_set_text(title, titles[index]);
    nasTrend.value[index] = createLabel(panel, &lv_font_dashboard_label_12,
                                        colors[index], 125, 5, 90,
                                        LV_TEXT_ALIGN_RIGHT);
    nasTrend.pixels[index] = allocCanvasPixels(NAS_TREND_CHART_W,
                                               NAS_TREND_CHART_H,
                                               "NAS trend");
    if (nasTrend.pixels[index]) {
      nasTrend.chart[index] = lv_canvas_create(panel);
      lv_canvas_set_buffer(nasTrend.chart[index], nasTrend.pixels[index],
                           NAS_TREND_CHART_W, NAS_TREND_CHART_H,
                           LV_COLOR_FORMAT_RGB565);
      lv_obj_set_pos(nasTrend.chart[index], 8, 23);
    }
    lv_obj_t* detailTitle = createLabel(panel, &lv_font_jkbms_12,
                                        C_DIM, 9, 58, 52);
    lv_label_set_text(detailTitle, details[index]);
    nasTrend.detail[index] = createLabel(panel, &lv_font_jkbms_12,
                                         C_WHITE, 65, 58, 150,
                                         LV_TEXT_ALIGN_RIGHT);
  }
}

// Canvas lines are normally drawn at integer coordinates, which makes low-rate
// telemetry look noticeably stair-stepped.  Blend the edge pixels and sample a
// Catmull-Rom spline between the measured points for the live data traces.
void blendPixel(uint16_t* pixels, int width, int height, int x, int y,
                uint16_t color, uint8_t alpha) {
  if (!pixels || x < 0 || y < 0 || x >= width || y >= height) return;
  uint16_t& pixel = pixels[y * width + x];
  pixel = blend565(pixel, color, alpha);
}

void drawSoftLine(uint16_t* pixels, int width, int height, float x0, float y0,
                  float x1, float y1, uint16_t color) {
  const int steps = std::max(1, static_cast<int>(ceilf(std::max(fabsf(x1 - x0),
                                                              fabsf(y1 - y0)))));
  for (int step = 0; step <= steps; ++step) {
    const float t = step / static_cast<float>(steps);
    const float x = x0 + (x1 - x0) * t;
    const float y = y0 + (y1 - y0) * t;
    const int px = static_cast<int>(floorf(x));
    const int py = static_cast<int>(floorf(y));
    const float fx = x - px;
    const float fy = y - py;
    blendPixel(pixels, width, height, px, py, color,
               static_cast<uint8_t>((1.0f - fx) * (1.0f - fy) * 255));
    blendPixel(pixels, width, height, px + 1, py, color,
               static_cast<uint8_t>(fx * (1.0f - fy) * 255));
    blendPixel(pixels, width, height, px, py + 1, color,
               static_cast<uint8_t>((1.0f - fx) * fy * 255));
    blendPixel(pixels, width, height, px + 1, py + 1, color,
               static_cast<uint8_t>(fx * fy * 255));
  }
}

void drawCurveShadow(uint16_t* pixels, int width, int height, const int* xs,
                     const int* ys, uint8_t count, int baseline,
                     uint16_t color, uint8_t peakAlpha) {
  if (!pixels || !xs || !ys || count < 2) return;
  baseline = constrain(baseline, 0, height - 1);
  for (uint8_t segment = 0; segment + 1 < count; ++segment) {
    const int x0 = xs[segment];
    const int x1 = xs[segment + 1];
    for (int x = x0; x <= x1; ++x) {
      const float t = x1 == x0 ? 0.0f : (x - x0) / static_cast<float>(x1 - x0);
      const int y = static_cast<int>(lroundf(ys[segment] +
                                             (ys[segment + 1] - ys[segment]) * t));
      const int distance = std::max(1, baseline - y);
      for (int fillY = y + 1; fillY <= baseline; ++fillY) {
        const uint8_t alpha = static_cast<uint8_t>(
            peakAlpha * (baseline - fillY + 1) / static_cast<float>(distance));
        blendPixel(pixels, width, height, x, fillY, color, alpha);
      }
    }
  }
}

void drawSmoothCurve(uint16_t* pixels, int width, int height, const int* xs,
                     const int* ys, uint8_t count, uint16_t color) {
  if (!pixels || !xs || !ys || count < 2) return;
  for (uint8_t segment = 0; segment + 1 < count; ++segment) {
    const int p0 = segment ? segment - 1 : segment;
    const int p1 = segment;
    const int p2 = segment + 1;
    const int p3 = segment + 2 < count ? segment + 2 : p2;
    const int steps = std::max(2, (xs[p2] - xs[p1]) / 2);
    float lastX = static_cast<float>(xs[p1]);
    float lastY = static_cast<float>(ys[p1]);
    for (int step = 1; step <= steps; ++step) {
      const float t = step / static_cast<float>(steps);
      const float t2 = t * t;
      const float t3 = t2 * t;
      const float x = 0.5f * ((2.0f * xs[p1]) + (-xs[p0] + xs[p2]) * t +
          (2.0f * xs[p0] - 5.0f * xs[p1] + 4.0f * xs[p2] - xs[p3]) * t2 +
          (-xs[p0] + 3.0f * xs[p1] - 3.0f * xs[p2] + xs[p3]) * t3);
      const float y = 0.5f * ((2.0f * ys[p1]) + (-ys[p0] + ys[p2]) * t +
          (2.0f * ys[p0] - 5.0f * ys[p1] + 4.0f * ys[p2] - ys[p3]) * t2 +
          (-ys[p0] + 3.0f * ys[p1] - 3.0f * ys[p2] + ys[p3]) * t3);
      drawSoftLine(pixels, width, height, lastX, lastY, x, y, color);
      lastX = x;
      lastY = y;
    }
  }
}

void createNasStorageScreen() {
  if (nasStorage.screen) return;
  nasStorage.screen = createScreen();
  createNasAuxHeader(nasStorage.screen, nasStorage.header, "STORAGE", 2);
  for (uint8_t index = 0; index < APP_NAS_DISK_COUNT; ++index) {
    const int y = 26 + index * 45;
    lv_obj_t* panel = createPanel(nasStorage.screen, 8, y, 224, 41, 8);
    nasStorage.name[index] = createLabel(panel, &lv_font_jkbms_12, C_WHITE,
                                         8, 5, 50);
    nasStorage.percent[index] = createLabel(panel, &lv_font_jkbms_12, C_DIM,
                                            174, 5, 42, LV_TEXT_ALIGN_RIGHT);
    nasStorage.bar[index] = lv_bar_create(panel);
    lv_obj_set_pos(nasStorage.bar[index], 8, 25);
    lv_obj_set_size(nasStorage.bar[index], 208, 5);
    lv_bar_set_range(nasStorage.bar[index], 0, 100);
    lv_obj_set_style_bg_color(nasStorage.bar[index], C_FAINT, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(nasStorage.bar[index], LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(nasStorage.bar[index], 3, LV_PART_MAIN);
    lv_obj_set_style_radius(nasStorage.bar[index], 3, LV_PART_INDICATOR);
    nasStorage.detail[index] = createLabel(panel, &lv_font_jkbms_12,
                                           C_DIM, 62, 5, 105,
                                           LV_TEXT_ALIGN_CENTER);
  }
}

void pushNasTrend(const NasState& nas) {
  if (nasTrend.historyCount < NAS_TREND_HISTORY_POINTS) {
    const uint8_t point = nasTrend.historyCount++;
    nasTrend.history[0][point] = nas.cpu_percent;
    nasTrend.history[1][point] = nas.memory_percent;
    nasTrend.history[2][point] = nas.cpu_temperature_c;
    return;
  }
  for (uint8_t line = 0; line < 3; ++line) {
    memmove(nasTrend.history[line], nasTrend.history[line] + 1,
            (NAS_TREND_HISTORY_POINTS - 1) * sizeof(float));
  }
  nasTrend.history[0][NAS_TREND_HISTORY_POINTS - 1] = nas.cpu_percent;
  nasTrend.history[1][NAS_TREND_HISTORY_POINTS - 1] = nas.memory_percent;
  nasTrend.history[2][NAS_TREND_HISTORY_POINTS - 1] = nas.cpu_temperature_c;
}

void drawNasTrend(uint8_t index, lv_color_t color) {
  if (!nasTrend.pixels[index] || !nasTrend.chart[index]) return;
  fillCanvas(nasTrend.pixels[index], NAS_TREND_CHART_W, NAS_TREND_CHART_H,
             rgb565(11, 11, 12));
  constexpr int left = 2;
  constexpr int right = NAS_TREND_CHART_W - 3;
  constexpr int top = 2;
  constexpr int bottom = NAS_TREND_CHART_H - 3;
  for (int x : {left, NAS_TREND_CHART_W / 2, right}) {
    drawLine(nasTrend.pixels[index], NAS_TREND_CHART_W, NAS_TREND_CHART_H,
             x, top, x, bottom, rgb565(29, 29, 31));
  }
  if (nasTrend.historyCount < 2) {
    lv_obj_invalidate(nasTrend.chart[index]);
    return;
  }
  float minimum = nasTrend.history[index][0];
  float maximum = minimum;
  for (uint8_t point = 1; point < nasTrend.historyCount; ++point) {
    minimum = std::min(minimum, nasTrend.history[index][point]);
    maximum = std::max(maximum, nasTrend.history[index][point]);
  }
  const float padding = index == 2 ? 2.0f : 5.0f;
  minimum -= padding;
  maximum += padding;
  if (maximum - minimum < padding * 2.0f) maximum = minimum + padding * 2.0f;
  const uint8_t offset = NAS_TREND_HISTORY_POINTS - nasTrend.historyCount;
  auto mapY = [&](float value) {
    return top + static_cast<int>(lroundf(
        (maximum - value) / (maximum - minimum) * (bottom - top)));
  };
  int xs[NAS_TREND_HISTORY_POINTS];
  int ys[NAS_TREND_HISTORY_POINTS];
  for (uint8_t point = 0; point < nasTrend.historyCount; ++point) {
    xs[point] = left + (offset + point) * (right - left) /
                (NAS_TREND_HISTORY_POINTS - 1);
    ys[point] = mapY(nasTrend.history[index][point]);
  }
  const uint16_t trace = lv_color_to_u16(color);
  drawCurveShadow(nasTrend.pixels[index], NAS_TREND_CHART_W, NAS_TREND_CHART_H,
                  xs, ys, nasTrend.historyCount, bottom, trace, 50);
  drawSmoothCurve(nasTrend.pixels[index], NAS_TREND_CHART_W, NAS_TREND_CHART_H,
                  xs, ys, nasTrend.historyCount, trace);
  lv_obj_invalidate(nasTrend.chart[index]);
}

void formatNasBytes(char* text, size_t textSize, uint64_t bytes) {
  if (!bytes) { std::snprintf(text, textSize, "--"); return; }
  constexpr uint64_t kTiB = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
  constexpr uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;
  constexpr uint64_t kMiB = 1024ULL * 1024ULL;
  if (bytes >= kTiB) std::snprintf(text, textSize, "%.1f TB", bytes / static_cast<float>(kTiB));
  else if (bytes >= kGiB) std::snprintf(text, textSize, "%.1f GB", bytes / static_cast<float>(kGiB));
  else std::snprintf(text, textSize, "%.0f MB", bytes / static_cast<float>(kMiB));
}

void formatNasCompactBytes(char* text, size_t textSize, uint64_t bytes) {
  if (!bytes) { std::snprintf(text, textSize, "--"); return; }
  constexpr uint64_t kTiB = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
  constexpr uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;
  constexpr uint64_t kMiB = 1024ULL * 1024ULL;
  if (bytes >= kTiB) std::snprintf(text, textSize, "%.1fT", bytes / static_cast<float>(kTiB));
  else if (bytes >= kGiB) std::snprintf(text, textSize, "%.1fG", bytes / static_cast<float>(kGiB));
  else std::snprintf(text, textSize, "%.0fM", bytes / static_cast<float>(kMiB));
}

void renderNasTrend(const NasState& nas, bool wifiConnected) {
  createNasTrendScreen();
  updateNasAuxHeader(nasTrend.header, nas, wifiConnected);
  const bool live = nas.connected && nas.valid;
  if (!live) {
    nasTrend.historyCount = 0;
    nasTrend.lastSampleMs = 0;
    for (uint8_t index = 0; index < 3; ++index) {
      lv_label_set_text(nasTrend.value[index], "--");
      lv_label_set_text(nasTrend.detail[index], "--");
      drawNasTrend(index, index == 0 ? C_BLUE : index == 1 ? C_GREEN : C_ORANGE);
    }
  } else {
    const uint32_t now = millis();
    if (!nasTrend.lastSampleMs || now - nasTrend.lastSampleMs >= 3000) {
      pushNasTrend(nas);
      nasTrend.lastSampleMs = now;
    }
    setLabelPrintf(nasTrend.value[0], "%.0f%%", nas.cpu_percent);
    setLabelPrintf(nasTrend.value[1], "%.0f%%", nas.memory_percent);
    setLabelPrintf(nasTrend.value[2], "%.0f°", nas.cpu_temperature_c);
    if (nas.cpu_frequency_mhz) setLabelPrintf(nasTrend.detail[0], "%lu MHz", static_cast<unsigned long>(nas.cpu_frequency_mhz));
    else lv_label_set_text(nasTrend.detail[0], "--");
    char total[20]; char available[20];
    formatNasBytes(total, sizeof(total), nas.memory_total_bytes);
    formatNasBytes(available, sizeof(available), nas.memory_available_bytes);
    if (nas.memory_total_bytes) setLabelPrintf(nasTrend.detail[1], "%s / %s", total, available);
    else lv_label_set_text(nasTrend.detail[1], "--");
    if (nas.fan_rpm) setLabelPrintf(nasTrend.detail[2], "%u RPM", nas.fan_rpm);
    else lv_label_set_text(nasTrend.detail[2], "--");
    drawNasTrend(0, C_BLUE);
    drawNasTrend(1, C_GREEN);
    drawNasTrend(2, C_ORANGE);
  }
  loadPage(nasTrend.screen, Page::NAS);
}

void renderNasStorage(const NasState& nas, bool wifiConnected) {
  createNasStorageScreen();
  updateNasAuxHeader(nasStorage.header, nas, wifiConnected);
  const bool live = nas.connected && nas.valid;
  for (uint8_t index = 0; index < APP_NAS_DISK_COUNT; ++index) {
    if (live && nas.disk_online[index]) {
      const float used = nas.disk_used_percent[index];
      const lv_color_t color = used >= 90.0f ? C_RED : used > 75.0f ? C_YELLOW : C_GREEN;
      if (nas.disk_name[index][0]) lv_label_set_text(nasStorage.name[index], nas.disk_name[index]);
      else setLabelPrintf(nasStorage.name[index], "DISK %u", index + 1);
      setLabelPrintf(nasStorage.percent[index], "%.0f%%", used);
      lv_obj_set_style_text_color(nasStorage.percent[index], color, 0);
      lv_obj_set_style_bg_color(nasStorage.bar[index], color, LV_PART_INDICATOR);
      lv_obj_set_style_bg_opa(nasStorage.bar[index], LV_OPA_COVER, LV_PART_INDICATOR);
      lv_bar_set_value(nasStorage.bar[index], constrain(static_cast<int>(lroundf(used)), 0, 100), LV_ANIM_OFF);
      char total[12]; char available[12];
      formatNasCompactBytes(total, sizeof(total), nas.disk_total_bytes[index]);
      formatNasCompactBytes(available, sizeof(available), nas.disk_available_bytes[index]);
      if (nas.disk_total_bytes[index]) setLabelPrintf(nasStorage.detail[index], "%s / %s", total, available);
      else lv_label_set_text(nasStorage.detail[index], "-- / --");
    } else {
      setLabelPrintf(nasStorage.name[index], "DISK %u", index + 1);
      lv_label_set_text(nasStorage.percent[index], "--");
      lv_obj_set_style_text_color(nasStorage.percent[index], C_DIM, 0);
      lv_obj_set_style_bg_color(nasStorage.bar[index], C_DIM, LV_PART_INDICATOR);
      lv_bar_set_value(nasStorage.bar[index], 0, LV_ANIM_OFF);
      lv_label_set_text(nasStorage.detail[index], "OFFLINE");
    }
  }
  loadPage(nasStorage.screen, Page::NAS);
}

void renderNas(const NasState& nas, bool wifiConnected, uint32_t revision,
               uint8_t page) {
  switch (page % 3) {
    case 0: renderNasOverview(nas, wifiConnected, revision); break;
    case 1: renderNasTrend(nas, wifiConnected); break;
    default: renderNasStorage(nas, wifiConnected); break;
  }
}

}  // namespace

esp_err_t app_ui_init() {
  lvglUiInit();
  if (!ready) return ESP_ERR_INVALID_STATE;
  if (!lvgl_port_lock(100)) return ESP_ERR_TIMEOUT;
  createKeyHoldIndicator();
  lvgl_port_unlock();
  app_ui_show_message("ESP32 GOGO", "启动中");
  return ESP_OK;
}

bool app_ui_render(const AppSnapshot& snapshot) {
  if (!ready || !lvgl_port_lock(100)) return false;
  runtimeWifiConnected = snapshot.wifi_connected;
  runtimeGps = toLegacyGps(snapshot);
  const LegacyBmsData bms = toLegacyBms(snapshot);
  const LegacyBmsData* bmsData = bms.valid && snapshot.ble_connected ? &bms : nullptr;

  switch (snapshot.page) {
    case AppPage::CLOCK: {
      const LegacyClockView clock = toLegacyClock(snapshot);
      lvglUiShowClock(clock);
      break;
    }
    case AppPage::INSTRUMENT:
      lvglUiShowInstrument(bmsData, runtimeGps, snapshot.bms_revision);
      break;
    case AppPage::BMS:
      lvglUiShowBmsDetail(bmsData, snapshot.bms_revision);
      break;
    case AppPage::CELLS:
      lvglUiShowCells(bmsData);
      break;
    case AppPage::GPS:
      lvglUiShowGps(runtimeGps);
      break;
    case AppPage::SETTINGS: {
      char brightness[12];
      const char* rotation = snapshot.settings.display_rotation_180 ?
                             "旋转 180°" : "正常";
      char gpsRate[12];
      char slideshow[12];
      snprintf(brightness, sizeof(brightness), "%u%%",
               snapshot.settings.brightness);
      snprintf(gpsRate, sizeof(gpsRate), "%u Hz",
               snapshot.settings.gps_update_hz);
      snprintf(slideshow, sizeof(slideshow), "%u 秒",
               snapshot.settings.slideshow_sec);
      const LegacySettingsMenuItem items[] = {
          {"自动休眠", sleepText(snapshot.settings.sleep_sec), false},
          {"屏幕亮度", brightness, false},
          {"显示方向", rotation, false},
          {"GPS 更新率", gpsRate, false},
          {"WiFi", snapshot.settings.wifi_enabled ? "连接路由" : "关闭", false},
          {"WiFi 热点", snapshot.settings.wifi_ap_enabled ? "开启" : "关闭", false},
          {"相册间隔", slideshow, false},
          {"保存并退出", "长按执行", true},
      };
      char wifiInfo[96] = {};
      if (snapshot.wifi_connected) {
        if (snapshot.wifi_ipv6_ready) {
          std::snprintf(wifiInfo, sizeof(wifiInfo), "IPv4 %s\nIPv6 %s",
                        snapshot.wifi_ipv4, snapshot.wifi_ipv6);
        } else {
          std::snprintf(wifiInfo, sizeof(wifiInfo), "IPv4 %s\nIPv6 获取中",
                        snapshot.wifi_ipv4);
        }
      } else {
        std::snprintf(wifiInfo, sizeof(wifiInfo), "%s",
                      snapshot.settings.wifi_enabled ? "WiFi 连接中" : "WiFi 已关闭");
      }
      const char* apInfo = snapshot.settings.wifi_ap_enabled ?
                           "热点已开启" : "热点已关闭";
      lvglUiShowSettings(items, std::size(items), snapshot.settings_selected,
                         snapshot.settings_editing,
                         wifiInfo, apInfo);
      break;
    }
    case AppPage::GALLERY:
      break;
    case AppPage::NAS: {
      renderNas(snapshot.nas, snapshot.wifi_connected, snapshot.nas_revision,
                snapshot.nas_page);
      break;
    }
    case AppPage::CAMERA:
      // Camera preview writes RGB565 frames directly while LVGL is paused.
      break;
  }
  lvgl_port_unlock();
  lvgl_port_task_wake(LVGL_PORT_EVENT_USER, nullptr);
  return true;
}

void app_ui_show_message(const char* title, const char* message) {
  if (!ready || !lvgl_port_lock(100)) return;
  createMessageScreen();
  lv_obj_set_pos(messageBody, 8, 126);
  lv_obj_set_size(messageBody, 224, lv_font_jkbms_16.line_height);
  lv_label_set_long_mode(messageBody, LV_LABEL_LONG_CLIP);
  lv_obj_set_style_text_font(messageBody, &lv_font_jkbms_16, 0);
  lv_obj_set_style_text_align(messageBody, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(messageTitle, title ? title : "");
  lv_label_set_text(messageBody, message ? message : "");
  loadPage(messageScreen, Page::NONE);
  lvgl_port_unlock();
  lvgl_port_task_wake(LVGL_PORT_EVENT_USER, nullptr);
}

bool app_ui_set_button_hold(bool pressed, uint32_t held_ms, uint32_t long_press_ms,
                            uint32_t complete_ms) {
  // This runs only on press/release transitions.  A short wait guarantees the
  // indicator is not lost when the LVGL renderer happens to own the mutex.
  if (!ready || !keyHoldOverlay) return true;
  if (!lvgl_port_lock(50)) return false;
  bool changed = false;
  if (!pressed || complete_ms == 0) {
    if (keyHoldVisible) {
      lv_anim_del(keyHoldBar, setKeyHoldValue);
      lv_obj_add_flag(keyHoldOverlay, LV_OBJ_FLAG_HIDDEN);
      keyHoldVisible = false;
      keyHoldValue = -1;
      changed = true;
    }
    lvgl_port_unlock();
    if (changed) lvgl_port_task_wake(LVGL_PORT_EVENT_USER, nullptr);
    return true;
  }

  if (!keyHoldVisible) {
    lv_obj_clear_flag(keyHoldOverlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(keyHoldOverlay);
    keyHoldVisible = true;
    keyHoldLongValue = static_cast<int32_t>(
        keyHoldEaseOut(long_press_ms / static_cast<float>(complete_ms)) * 1000.0f + 0.5f);
    lv_obj_set_x(keyHoldLongMark, (keyHoldLongValue * 219) / 1000);
    setKeyHoldValue(nullptr, 0);
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, keyHoldBar);
    lv_anim_set_exec_cb(&animation, setKeyHoldValue);
    lv_anim_set_values(&animation, 0, 1000);
    lv_anim_set_duration(&animation, complete_ms);
    lv_anim_set_path_cb(&animation, keyHoldAnimationPath);
    lv_anim_start(&animation);
    changed = true;
  }
  lvgl_port_unlock();
  if (changed) lvgl_port_task_wake(LVGL_PORT_EVENT_USER, nullptr);
  return true;
}
