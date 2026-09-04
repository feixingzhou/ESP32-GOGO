#include "ui_fwd.h"

// file-local forward declarations
static lv_color_t rainIntensityColor(float mm);

static lv_color_t rainIntensityColor(float mm) {
  if (mm < 0.1f) return C_FAINT;   // 无雨 / 微量
  if (mm <= 2.5f) return C_GREEN;  // 小雨
  if (mm <= 8.0f) return C_YELLOW; // 中雨
  if (mm <= 16.0f) return C_ORANGE;// 大雨
  return C_RED;                    // 暴雨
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

void addCloud(lv_obj_t* root, lv_color_t color, int y) {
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

void updateHomeWeatherMetrics(const ClockView& view) {
  static const char* titles[6] = {
      "体感温度", "空气质量", "阵风", "气压", "云量", "能见度"};
  char values[6][18];
  if (view.weatherOnline) {
    snprintf(values[0], sizeof(values[0]), "%.0f°", view.weatherApparentC);
    if (view.weatherUsAqi >= 0) {
      snprintf(values[1], sizeof(values[1]), "%d", view.weatherUsAqi);
    } else {
      snprintf(values[1], sizeof(values[1]), "-");
    }
    snprintf(values[2], sizeof(values[2]), "%.0f", view.weatherWindGustKmh);
    snprintf(values[3], sizeof(values[3]), "%.0f", view.weatherPressureHpa);
    snprintf(values[4], sizeof(values[4]), "%u%%", view.weatherCloudCover);
    snprintf(values[5], sizeof(values[5]), "%.1f", view.weatherVisibilityKm);
  } else {
    for (char (&value)[18] : values) snprintf(value, sizeof(value), "-");
  }
  static const lv_color_t colors[6] = {C_ORANGE, C_GREEN, C_YELLOW,
                                       C_WHITE, C_DIM, C_GREEN};
  for (uint8_t i = 0; i < 6; ++i) {
    lv_label_set_text(home.weatherMetricValue[i], values[i]);
    lv_label_set_text(home.weatherMetricTitle[i], titles[i]);
    lv_obj_set_style_text_color(home.weatherMetricValue[i],
                                view.weatherOnline ? colors[i] : C_DIM, 0);
  }
  if (view.weatherOnline && view.weatherUsAqi >= 0) {
    const lv_color_t aqiColor = view.weatherUsAqi <= 50 ? C_GREEN
                              : view.weatherUsAqi <= 100 ? C_YELLOW : C_RED;
    lv_obj_set_style_text_color(home.weatherMetricValue[1], aqiColor, 0);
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

  // Weather summary row. Values, district and weather icon sit 2px lower than
  // the humidity icon, whose source asset is deliberately left unchanged.
  home.location = createLabel(home.screen, &lv_font_jkbms_16, C_WHITE, 5, 176, 94);
  lv_obj_set_style_text_letter_space(home.location, -1, 0);
  lv_label_set_long_mode(home.location, LV_LABEL_LONG_DOT);
  home.weatherIcon = lv_obj_create(home.screen);
  lv_obj_remove_style_all(home.weatherIcon);
  lv_obj_set_pos(home.weatherIcon, 104, 173);
  lv_obj_set_size(home.weatherIcon, 24, 24);
  home.temperature = createLabel(home.screen, &lv_font_dashboard_metric_20,
                                 C_WHITE, 129, 174, 34, LV_TEXT_ALIGN_LEFT);
  home.humidityIcon = lv_image_create(home.screen);
  lv_image_set_src(home.humidityIcon, &lv_image_dashboard_humidity);
  lv_obj_set_pos(home.humidityIcon, 166, 171);
  lv_obj_set_size(home.humidityIcon, 24, 24);
  home.humidity = createLabel(home.screen, &lv_font_dashboard_metric_20,
                              C_WHITE, 189, 174, 46, LV_TEXT_ALIGN_RIGHT);

  home.chartPanel = createPanel(home.screen, 5, 198, 230, 116, 12);
  static constexpr int x[3] = {8, 84, 160};
  for (uint8_t i = 0; i < 6; ++i) {
    const int row = i / 3;
    const int col = i % 3;
    home.weatherMetricValue[i] = createLabel(home.chartPanel,
        &lv_font_dashboard_metric_20, C_WHITE, x[col], 10 + row * 52 + (row ? 4 : 0), 66,
        LV_TEXT_ALIGN_CENTER);
    home.weatherMetricTitle[i] = createLabel(home.chartPanel,
        &lv_font_jkbms_12, C_DIM, x[col], 33 + row * 52 + (row ? 4 : 0), 66,
        LV_TEXT_ALIGN_CENTER);
  }
  for (int dividerX : {77, 153}) {
    iconPart(home.chartPanel, dividerX, 10, 1, 92, C_FAINT, 0);
  }
  iconPart(home.chartPanel, 8, 56, 214, 1, C_FAINT, 0);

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

void createRainPage() {
  if (rainUi.screen) return;
  rainUi.screen = createScreen();
  createHeader(rainUi.screen, "降雨预报", 0);
  lv_obj_t* hint = createLabel(rainUi.screen, &lv_font_jkbms_12, C_DIM,
                               8, 28, 224, LV_TEXT_ALIGN_CENTER);
  lv_label_set_text(hint, "未来 12 小时 · 概率 / 雨量");
  for (uint8_t index = 0; index < 12; ++index) {
    const int column = index % 3;
    const int row = index / 3;
    lv_obj_t* card = createPanel(rainUi.screen, 8 + column * 76,
                                 47 + row * 65, 72, 59, 8);
    rainUi.card[index] = card;
    rainUi.time[index] = createLabel(card, &lv_font_jkbms_12, C_DIM,
                                     4, 3, 64, LV_TEXT_ALIGN_CENTER);
    rainUi.probability[index] = createLabel(card, &lv_font_dashboard_metric_20,
                                            C_BLUE, 4, 16, 64, LV_TEXT_ALIGN_CENTER);
    rainUi.amount[index] = createLabel(card, &lv_font_jkbms_12, C_DIM,
                                       4, 40, 64, LV_TEXT_ALIGN_CENTER);
  }
}

void showRainPage(const ClockView& view) {
  createRainPage();
  loadPage(rainUi.screen, Page::HOME, 1, 2, "降雨预报");
  int currentHour = -1;
  if (view.timeText[0] >= '0' && view.timeText[0] <= '9') {
    currentHour = (view.timeText[0] - '0') * 10 + (view.timeText[1] - '0');
  }
  for (uint8_t index = 0; index < 12; ++index) {
    if (!view.weatherOnline || index >= view.weatherHourlyCount) {
      lv_label_set_text(rainUi.time[index], "--:--");
      lv_label_set_text(rainUi.probability[index], "-");
      lv_label_set_text(rainUi.amount[index], "- mm");
      lv_obj_set_style_text_color(rainUi.amount[index], C_DIM, 0);
      continue;
    }
    lv_label_set_text_fmt(rainUi.time[index], "%02d:00",
                          currentHour < 0 ? index : (currentHour + index) % 24);
    lv_label_set_text_fmt(rainUi.probability[index], "%u%%",
                          view.weatherRainProbability[index]);
    setLabelPrintf(rainUi.amount[index], "%.1f mm",
                   view.weatherRainMm[index]);
    const float rainMm = view.weatherRainMm[index];
    const lv_color_t textColor = rainMm < 0.1f ? C_DIM
                                                 : rainIntensityColor(rainMm);
    lv_obj_set_style_text_color(rainUi.amount[index], textColor, 0);
  }
}

void lvglUiShowClock(const ClockView& view) {
  if (!ready) return;
  if (view.weatherRainVisible) {
    showRainPage(view);
    return;
  }
  createHome();
  // The weather dashboard fills the bottom of the screen, so it deliberately
  // omits the pager. The forecast subpage still exposes the two-page context.
  loadPage(home.screen, Page::HOME, 0, 0, "时钟");
  lv_obj_set_style_text_color(home.statusWifi,
                              view.wifiConnected ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(home.statusGps,
                              view.gpsActive ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(home.statusBle, C_FAINT, 0);
  updateStatusBarIcons(view.wifiConnected, view.gpsActive, false);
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
    const uint16_t colorValue = lv_color_to_u16(color);
    if (home.launcherIconAppId[slot] != appId ||
        home.launcherIconColor[slot] != colorValue) {
      rebuildLauncherIcon(home.launcherIcon[slot], appId, color);
      home.launcherIconAppId[slot] = appId;
      home.launcherIconColor[slot] = colorValue;
    }
  }
  if (view.launcherVisible && home.launcherSelected != view.selectedAppIndex) {
    home.launcherSelected = view.selectedAppIndex;
    lv_obj_fade_in(home.launcherRow[1], 140, 0);
  }
}
