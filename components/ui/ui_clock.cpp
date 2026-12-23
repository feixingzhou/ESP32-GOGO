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

constexpr uint8_t kWindyBackdrop = 0xfe;

struct WeatherMediaGroup {
  const char* name;
  const uint8_t* variants;
  size_t count;
};

#define WEATHER_GROUP(name, ...)                                  \
  constexpr uint8_t name##Variants[]{__VA_ARGS__};                 \
  static_assert(std::size(name##Variants) >= 2 &&                  \
                std::size(name##Variants) <= 6);                   \
  constexpr WeatherMediaGroup name{#name, name##Variants, std::size(name##Variants)};
#include "weather_variants.inc"
#undef WEATHER_GROUP

const WeatherMediaGroup& mediaForCode(uint8_t code) {
  if (code == kWindyBackdrop) return windy;
  if (code == 0) return sunny;
  if (code <= 2) return cloudy;
  if (code == 3) return overcast;
  if (code <= 48) return fog;
  if (code <= 67 || (code >= 80 && code <= 82)) return rain;
  if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) return snow;
  return thunder;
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

void makeWeatherMediaFallback(uint16_t* pixels, int width, int height, uint8_t code) {
  const uint16_t top = code == 0 ? rgb565(71, 47, 16) : rgb565(24, 48, 65);
  const uint16_t bottom = code >= 95 ? rgb565(42, 12, 15) : rgb565(8, 14, 23);
  for (int y = 0; y < height; ++y) {
    const uint16_t color = lerp565(top, bottom, y / float(std::max(1, height - 1)));
    std::fill(pixels + y * width, pixels + (y + 1) * width, color);
  }
}

constexpr size_t kWeatherNameLength = 12;

#ifdef GOGO_EMBED_WEATHER_REFRESH
uint32_t weatherPackWord(const uint8_t* bytes) {
  return bytes[0] | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) |
         (uint32_t(bytes[3]) << 24);
}

bool readPackedWeather(uint16_t* pixels, int width, int height, const char* name) {
  const auto size = reinterpret_cast<uintptr_t>(weather_pack_end) -
                    reinterpret_cast<uintptr_t>(weather_pack_start);
  constexpr size_t entrySize = kWeatherNameLength + 8;
  if (size < 8 || std::memcmp(weather_pack_start, "WXPK", 4) != 0) return false;
  const auto count = weatherPackWord(weather_pack_start + 4);
  if (count > (size - 8) / entrySize) return false;
  const auto* entry = weather_pack_start + 8;
  for (uint32_t i = 0; i < count; ++i, entry += entrySize) {
    if (std::strncmp(reinterpret_cast<const char*>(entry), name, kWeatherNameLength)) continue;
    const size_t offset = weatherPackWord(entry + kWeatherNameLength);
    const size_t length = weatherPackWord(entry + kWeatherNameLength + 4);
    if (offset > size || length > size - offset) return false;
    const bool exact = width == MEDIA_W && height == MEDIA_H;
    auto* decoded = exact ? pixels : allocCanvasPixels(MEDIA_W, MEDIA_H, "weather crop");
    if (!decoded) return false;
    constexpr uLongf decodedSize = MEDIA_W * MEDIA_H * sizeof(uint16_t);
    auto outputSize = decodedSize;
    const bool loaded = uncompress(reinterpret_cast<Bytef*>(decoded), &outputSize,
                                  weather_pack_start + offset, length) == Z_OK &&
                        outputSize == decodedSize;
    if (!exact) {
      if (loaded) {
        const int left = (MEDIA_W - width) / 2;
        const int top = (MEDIA_H - height) / 2;
        for (int y = 0; y < height; ++y)
          std::copy_n(decoded + (y + top) * MEDIA_W + left, width, pixels + y * width);
      }
      free(decoded);
    }
    return loaded;
  }
  return false;
}
#endif

bool readWeatherMedia(uint16_t* pixels, int width, int height, const char* name) {
#ifdef GOGO_EMBED_WEATHER_REFRESH
  if (readPackedWeather(pixels, width, height, name)) return true;
#endif
  char path[64];
  snprintf(path, sizeof(path), "/littlefs/weather/%s.r565", name);
  FILE* file = fopen(path, "rb");
  bool loaded = false;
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
      if (width == MEDIA_W && height == MEDIA_H) {
        loaded = fread(pixels, sizeof(uint16_t), width * height, file) ==
                 static_cast<size_t>(width * height);
      } else {
        const int left = (MEDIA_W - width) / 2;
        const int top = (MEDIA_H - height) / 2;
        uint16_t row[MEDIA_W];
        loaded = fseek(file, sizeof(header) + top * sizeof(row), SEEK_SET) == 0;
        for (int y = 0; loaded && y < height; ++y) {
          loaded = fread(row, sizeof(uint16_t), MEDIA_W, file) == MEDIA_W;
          if (loaded) std::copy_n(row + left, width, pixels + y * width);
        }
      }
    }
    fclose(file);
  }
  return loaded;
}

void shadeWeatherMedia(uint16_t* pixels, int width, int height) {
  const int start = height / 4;
  const int end = height * 4 / 5;
  for (int y = start; y < height; ++y) {
    const unsigned light = 255 - 164 * std::min(y - start, end - start) / (end - start);
    for (int x = 0; x < width; ++x) {
      auto& pixel = pixels[y * width + x];
      const unsigned red = ((pixel >> 11) * light + 127) / 255;
      const unsigned green = (((pixel >> 5) & 63) * light + 127) / 255;
      const unsigned blue = ((pixel & 31) * light + 127) / 255;
      pixel = (red << 11) | (green << 5) | blue;
    }
  }
}

void loadWeatherBackdrop(lv_obj_t* canvas, uint16_t* pixels, int width, int height,
                         const ClockView& clock, WeatherBackdrop& backdrop) {
  if (!canvas || !pixels || width <= 0 || width > MEDIA_W || height <= 0 || height > MEDIA_H)
    return;
  uint8_t code = clock.weatherOnline ? clock.weatherCode : 3;
  if (clock.weatherOnline && code <= 3 &&
      (clock.weatherWindSpeedKmh >= 40 || clock.weatherWindGustKmh >= 55))
    code = kWindyBackdrop;
  if (backdrop.code == code && backdrop.epoch == clock.weatherUpdatedEpoch) return;
  const auto& group = mediaForCode(code);
  uint8_t variant = esp_random() % group.count;
  if (backdrop.code == code && backdrop.variant < group.count) {
    variant = esp_random() % (group.count - 1);
    if (variant >= backdrop.variant) ++variant;
  }
  const uint8_t photo = group.variants[variant];
  char name[kWeatherNameLength];
  if (photo) snprintf(name, sizeof(name), "%s_%u", group.name, unsigned(photo));
  else strlcpy(name, group.name, sizeof(name));
  if (readWeatherMedia(pixels, width, height, name) ||
      (photo && readWeatherMedia(pixels, width, height, group.name)))
    shadeWeatherMedia(pixels, width, height);
  else makeWeatherMediaFallback(pixels, width, height, code);
  backdrop = {code, variant, clock.weatherUpdatedEpoch};
  lv_obj_invalidate(canvas);
}

void updateHomeWeatherMetrics(const ClockView& view, lv_obj_t* const* valuesUi,
                              lv_obj_t* const* titlesUi) {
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
    lv_label_set_text(valuesUi[i], values[i]);
    lv_label_set_text(titlesUi[i], titles[i]);
    lv_obj_set_style_text_color(valuesUi[i],
                                view.weatherOnline ? colors[i] : C_DIM, 0);
  }
  if (view.weatherOnline && view.weatherUsAqi >= 0) {
    const lv_color_t aqiColor = view.weatherUsAqi <= 50 ? C_GREEN
                              : view.weatherUsAqi <= 100 ? C_YELLOW : C_RED;
    lv_obj_set_style_text_color(valuesUi[1], aqiColor, 0);
  }
}

void rebuildLauncherIcon(lv_obj_t* root, uint8_t appId, lv_color_t color) {
  if (!root) return;
  lv_obj_clean(root);
  switch (static_cast<AppId>(appId)) {
    case AppId::BMS:
      iconPart(root, 4, 11, 28, 14, color, 3);
      iconPart(root, 8, 14, 20, 8, C_CARD, 2);
      iconPart(root, 14, 7, 8, 4, color, 1);
      break;
    case AppId::SETTINGS:
      iconPart(root, 11, 4, 14, 28, color, 5);
      iconPart(root, 4, 11, 28, 14, color, 5);
      iconPart(root, 13, 13, 10, 10, C_CARD, LV_RADIUS_CIRCLE);
      break;
    case AppId::GALLERY:
      iconPart(root, 3, 6, 30, 24, color, 4);
      iconPart(root, 6, 9, 24, 18, C_CARD, 2);
      iconPart(root, 9, 12, 5, 5, C_YELLOW, LV_RADIUS_CIRCLE);
      iconPart(root, 9, 22, 15, 2, color, 1);
      iconPart(root, 18, 19, 8, 5, color, 1);
      break;
    case AppId::NAS:
      iconPart(root, 5, 6, 28, 25, color, 4);
      iconPart(root, 8, 10, 22, 1, C_CARD, 0);
      iconPart(root, 8, 18, 22, 1, C_CARD, 0);
      iconPart(root, 9, 13, 3, 3, C_GREEN, LV_RADIUS_CIRCLE);
      iconPart(root, 9, 21, 3, 3, C_GREEN, LV_RADIUS_CIRCLE);
      break;
    case AppId::CAMERA:
      iconPart(root, 4, 11, 29, 18, color, 5);
      iconPart(root, 10, 7, 10, 5, color, 1);
      iconPart(root, 13, 14, 11, 11, C_CARD, LV_RADIUS_CIRCLE);
      iconPart(root, 16, 17, 5, 5, color, LV_RADIUS_CIRCLE);
      break;
    case AppId::BAMBU:
      iconPart(root, 5, 5, 26, 25, color, 3);
      iconPart(root, 8, 8, 20, 17, C_CARD, 2);
      iconPart(root, 10, 20, 16, 2, color, 0);
      iconPart(root, 16, 10, 4, 6, color, 1);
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

void setRollingTextY(void* label, int32_t y) { lv_obj_set_y(static_cast<lv_obj_t*>(label), y); }

void animateRollingText(lv_obj_t* label, int from, int to, uint32_t duration) {
  lv_anim_t animation;
  lv_anim_init(&animation);
  lv_anim_set_var(&animation, label);
  lv_anim_set_values(&animation, from, to);
  lv_anim_set_exec_cb(&animation, setRollingTextY);
  lv_anim_set_duration(&animation, duration);
  lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
  lv_anim_start(&animation);
}

void createRollingText(RollingText& roll, lv_obj_t* parent, int x, int y, int width,
                       const lv_font_t* font, UiColor color, lv_text_align_t align) {
  auto* viewport = lv_obj_create(parent);
  lv_obj_remove_style_all(viewport);
  lv_obj_set_pos(viewport, x, y);
  lv_obj_set_size(viewport, width, font->line_height);
  lv_obj_clear_flag(viewport, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_clear_flag(viewport, LV_OBJ_FLAG_SCROLLABLE);
  roll.height = font->line_height;
  for (auto*& label : roll.label) {
    label = createLabel(viewport, font, color, 0, roll.height, width, align);
    lv_label_set_text(label, "");
  }
  lv_obj_set_y(roll.label[0], 0);
}

void updateRollingText(RollingText& roll, const char* text, uint32_t duration) {
  auto* outgoing = roll.label[roll.front];
  const char* current = lv_label_get_text(outgoing);
  if (!std::strcmp(current, text)) return;
  if (!*current) {
    lv_label_set_text(outgoing, text);
    return;
  }
  auto* incoming = roll.label[roll.front ^ 1];
  lv_anim_delete(outgoing, setRollingTextY);
  lv_anim_delete(incoming, setRollingTextY);
  lv_label_set_text(incoming, text);
  animateRollingText(outgoing, 0, -roll.height, duration);
  animateRollingText(incoming, roll.height, 0, duration);
  roll.front ^= 1;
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

  // Weather poster with separate hour/minute and rolling seconds labels.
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
                          12, 118, 172, LV_TEXT_ALIGN_LEFT);
  // Equal-width cells keep the seconds fixed while the hour/minute glyphs change.
  constexpr int secondCellWidth = 16;
  for (size_t i = 0; i < std::size(home.seconds); ++i)
    createRollingText(home.seconds[i], home.screen, 190 + secondCellWidth * i, 144,
                      secondCellWidth, &lv_font_dashboard_time_18, C_WHITE, LV_TEXT_ALIGN_CENTER);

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

void updatePortraitWeather(const ClockView& view) {
  const char* district = *view.weatherDistrict ? view.weatherDistrict : "--";
  // Reverse geocoding can return uncommon place-name glyphs. Never render a
  // missing-glyph square: retain the cached/default district until supported.
  lv_label_set_text(home.location,
                    uiFontSupports(district) ? district : "--");
  if (view.weatherOnline) {
    lv_label_set_text_fmt(home.temperature, "%ld°", lroundf(view.weatherTemperatureC));
    lv_label_set_text_fmt(home.humidity, "%u%%", view.weatherHumidity);
  } else {
    lv_label_set_text(home.temperature, "-°");
    lv_label_set_text(home.humidity, "-%");
  }
  const uint8_t iconCode = view.weatherOnline ? view.weatherCode : 3;
  loadWeatherBackdrop(home.media, home.mediaPixels, MEDIA_W, MEDIA_H, view, home.backdrop);
  if (home.iconCode != iconCode) {
    home.iconCode = iconCode;
    rebuildWeatherIcon(home.weatherIcon, iconCode);
  }
  lv_obj_set_style_opa_layered(home.weatherIcon,
                               view.weatherOnline ? LV_OPA_COVER : LV_OPA_30, 0);
  lv_obj_set_style_opa_layered(home.humidityIcon,
                               view.weatherOnline ? LV_OPA_COVER : LV_OPA_30, 0);
  updateHomeWeatherMetrics(view, home.weatherMetricValue, home.weatherMetricTitle);
}

void lvglUiShowClock(const ClockView& view, uint32_t weatherRevision) {
  if (!ready) return;
  if (view.weatherRainVisible) {
    showRainPage(view);
    return;
  }
  createHome();
  const bool entering = lv_screen_active() != home.screen;
  if (entering) loadPage(home.screen, Page::HOME, 0, 0, "时钟");
  if (entering || home.wifiConnected != view.wifiConnected || home.gpsActive != view.gpsActive) {
    home.wifiConnected = view.wifiConnected;
    home.gpsActive = view.gpsActive;
    lv_obj_set_style_text_color(home.statusWifi, view.wifiConnected ? C_WHITE : C_FAINT, 0);
    lv_obj_set_style_text_color(home.statusGps, view.gpsActive ? C_WHITE : C_FAINT, 0);
    updateStatusBarIcons(view.wifiConnected, view.gpsActive, false);
  }
  if (std::strcmp(lv_label_get_text(home.time), view.timeText))
    lv_label_set_text(home.time, view.timeText);
  for (size_t i = 0; i < std::size(home.seconds); ++i) {
    const char glyph[]{view.secondsText[i], '\0'};
    updateRollingText(home.seconds[i], glyph, 135);
  }
  if (!home.weatherSampled || home.weatherRevision != weatherRevision) {
    home.weatherSampled = true;
    home.weatherRevision = weatherRevision;
    updatePortraitWeather(view);
  }
  if (home.launcherVisible != view.launcherVisible) {
    home.launcherVisible = view.launcherVisible;
    animateY(home.launcher, view.launcherVisible ? 148 : 330);
  }
  if (!view.launcherVisible) return;
  const uint8_t count = std::min<uint8_t>(view.enabledAppCount,
                                          APP_MAX_LAUNCHER_APPS);
  for (uint8_t slot = 0; slot < 3; ++slot) {
    const bool selected = slot == 1;
    const uint8_t index = launcherWrap(view.selectedAppIndex,
                                       static_cast<int>(slot) - 1, count);
    const char* name = count && view.launcherAppNames[index] ? view.launcherAppNames[index] : "";
    const uint8_t appId = count ? view.launcherAppIds[index] : 0;
    if (home.launcherIconAppId[slot] == appId &&
        !std::strcmp(lv_label_get_text(home.launcherName[slot]), name)) continue;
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
