// Landscape widgets use the same display fonts and chart data as portrait.
constexpr UiColor LANDSCAPE_BG{0x0B0E12}, LANDSCAPE_CARD{0x151B22};
constexpr UiColor LANDSCAPE_STROKE{0x303B45}, LANDSCAPE_TEXT{0xF7FAFC}, LANDSCAPE_MUTED{0xB2BDC8};
constexpr UiColor LANDSCAPE_ACCENT{0x75E5D0};
constexpr UiColor LANDSCAPE_INK{0x171323};
constexpr UiColor LANDSCAPE_BLUE{0x76DEFF};
constexpr UiColor NAS_GREEN{0x43F46D}, NAS_YELLOW{0xFFDC31}, NAS_ORANGE{0xFF9B45};
constexpr UiColor NAS_RED{0xFF5965}, NAS_WHITE{0xF5F8FC};
constexpr int WIDE_DRAWER_WIDTH = 124;

struct LandscapeMetric { lv_obj_t* card; lv_obj_t* label; lv_obj_t* value; lv_obj_t* detail; };
struct LandscapePowerHistory {
  float samples[BMS_HISTORY_POINTS];
  uint32_t revision;
  uint8_t count;
  uint8_t profile;
  bool sampled;
};
struct LandscapeView {
  lv_obj_t* screen;
  LandscapeMetric metrics[24];
  lv_obj_t* label[6];
  lv_obj_t* bar[APP_NAS_DISK_COUNT];
  ChartRaster trends[3];
  RollingText hourMinute[5];
  RollingText seconds[2];
  lv_obj_t* drawer;
  LandscapeMetric drawerRows[3];
  WeatherBackdrop backdrop;
  uint32_t revision;
  uint8_t key;
  uint8_t drawerSelection;
  bool sampled;
  bool weatherLive;
  bool drawerOpen;
};
LandscapePowerHistory landscapePowerHistory[2];

bool landscapeCreate(LandscapeView& view) {
  if (view.screen) return false;
  view.screen = createScreen();
  lv_obj_set_style_bg_color(view.screen, LANDSCAPE_BG, 0);
  view.key = 0xff;
  return true;
}

lv_obj_t* landscapePanel(lv_obj_t* parent, int x, int y, int width, int height,
                         UiColor color, int radius) {
  auto* panel = createPanel(parent, x, y, width, height, radius);
  lv_obj_set_style_border_width(panel, 0, 0);
  lv_obj_set_style_bg_color(panel, color, 0);
  return panel;
}

lv_obj_t* landscapeText(lv_obj_t* parent, int x, int y, int width, const char* text,
                        const lv_font_t* font = &lv_font_jkbms_12,
                        UiColor color = LANDSCAPE_TEXT, lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
  auto* label = createLabel(parent, font, color, x, y, width, align);
  lv_label_set_text(label, text);
  return label;
}

void landscapeLoad(LandscapeView& view, Page page, uint8_t index, uint8_t count, const char* title) {
  loadPage(view.screen, page, index, count, title);
  if (statusBar.root) lv_obj_set_style_bg_color(statusBar.root, LANDSCAPE_BG, 0);
  for (unsigned i = 0; i < count && i < MAX_PAGE_DOTS; ++i)
    lv_obj_set_style_bg_color(pageDots[i], i == index ? LANDSCAPE_ACCENT : LANDSCAPE_STROKE, 0);
}

lv_obj_t* landscapeBar(lv_obj_t* parent, int x, int y, int width, UiColor color) {
  auto* bar = lv_bar_create(parent);
  lv_obj_remove_style_all(bar);
  lv_obj_set_pos(bar, x, y);
  lv_obj_set_size(bar, width, 4);
  lv_obj_set_style_radius(bar, 2, LV_PART_MAIN);
  lv_obj_set_style_bg_color(bar, LANDSCAPE_STROKE, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(bar, 2, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(bar, color, LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_bar_set_range(bar, 0, 100);
  return bar;
}

template <typename... Args>
void landscapeValue(LandscapeView& view, int index, bool valid, const char* format, Args... args) {
  if (valid) setLabelPrintf(view.metrics[index].value, format, args...);
  else lv_label_set_text(view.metrics[index].value, "--");
}

ChartRaster landscapeCanvas(lv_obj_t* parent, int x, int y, int width, int height) {
  auto* pixels = allocCanvasPixels(width, height, "landscape canvas");
  if (!pixels) return {};
  auto* canvas = lv_canvas_create(parent);
  lv_canvas_set_buffer(canvas, pixels, width, height, LV_COLOR_FORMAT_RGB565);
  lv_obj_set_pos(canvas, x, y);
  return {canvas, pixels, width, height};
}

void landscapePower(LandscapeView& view, LandscapePowerHistory& history,
                    const UiBmsData* bms, uint32_t revision,
                    int left, int top, int bottom, bool detail = false) {
  const bool profileChanged = history.profile != runtimeBmsProfile;
  if (profileChanged) {
    history = {};
    history.profile = runtimeBmsProfile;
  }
  const bool newSample = bms && (!history.sampled || history.revision != revision);
  if (newSample) {
    history.sampled = true;
    history.revision = revision;
    const uint8_t capacity = detail ? BMS_HISTORY_POINTS : POWER_HISTORY_POINTS;
    if (history.count == capacity) {
      std::memmove(history.samples, history.samples + 1, (capacity - 1) * sizeof(float));
      --history.count;
    }
    history.samples[history.count++] = bms->power;
  }
  if (!view.sampled || profileChanged || newSample || view.key != (bms != nullptr)) {
    if (detail) paintBmsPower(view.trends[0], history.samples, history.count, bms != nullptr);
    else paintInstrumentPower(view.trends[0], history.samples, history.count, bms != nullptr,
                              left, top, bottom, view.trends[0].width - 3);
    view.sampled = true;
    view.key = bms != nullptr;
  }
}

void landscapeUpdateClock(LandscapeView& view, const ClockView& clock) {
  for (unsigned i = 0; i < std::size(view.hourMinute); ++i) {
    const char glyph[]{clock.timeText[i], '\0'};
    updateRollingText(view.hourMinute[i], glyph, 210);
  }
  for (unsigned i = 0; i < std::size(view.seconds); ++i) {
    const char glyph[]{clock.secondsText[i], '\0'};
    updateRollingText(view.seconds[i], glyph, 135);
  }
  char date[48];
  std::snprintf(date, sizeof(date), "%s  %s", clock.dateText, clock.weekdayText);
  if (std::strcmp(lv_label_get_text(view.label[1]), date)) lv_label_set_text(view.label[1], date);
}


bool updateLandscapeNasNetworkHistory(const NasState& nas, bool live, uint32_t revision) {
  if (!live) {
    const bool changed = nasUi.historyCount != 0;
    nasUi.historyCount = 0;
    nasUi.networkScalePeak = 0;
    return changed;
  }
  if (nasUi.historyCount && nasUi.lastRevision == revision) return false;
  pushNasNetwork(nas.lan_rx_bps, nas.lan_tx_bps);
  nasUi.lastRevision = revision;
  return true;
}

// 320x240 landscape layout. The pager occupies y=228..233.
enum class WideScreen : uint8_t {
  CLOCK, RAIN, INSTRUMENT, BMS, CELLS, GPS, SETTINGS, NAS, NAS_TREND, NAS_STORAGE, COUNT
};

LandscapeView wideViews[static_cast<unsigned>(WideScreen::COUNT)];

LandscapeView& wideView(WideScreen id) {
  return wideViews[static_cast<unsigned>(id)];
}

void pruneWideViews(bool landscape) {
  auto* display = display_lvgl_handle();
  const auto* active = lv_display_get_screen_active(display);
  const auto* previous = lv_display_get_screen_prev(display);
  const auto* loading = lv_display_get_screen_loading(display);
  for (auto& view : wideViews) {
    if (!view.screen || view.screen == active || view.screen == previous ||
        view.screen == loading || (landscape && view.trends[0].object)) continue;
    lv_obj_delete(view.screen);
    for (auto& raster : view.trends) free(raster.pixels);
    view = {};
  }
}

void wideGrid(LandscapeView& view, const char* const* titles, int count, int columns,
              int x, int y, int width, int height, const lv_font_t* font,
              const UiColor* colors = nullptr, bool detail = false, int first = 0) {
  constexpr int gap = 5;
  const int available = width - (columns - 1) * gap;
  for (int i = 0; i < count; ++i) {
    const int column = i % columns;
    const int left = available * column / columns;
    const int w = available * (column + 1) / columns - left;
    const int textHeight = lv_font_jkbms_12.line_height + 2 + font->line_height +
                           (detail ? 2 + lv_font_montserrat_12.line_height : 0);
    const int top = (height - textHeight) / 2;
    const int valueY = top + lv_font_jkbms_12.line_height + 2;
    auto* card = landscapePanel(view.screen, x + left + column * gap,
                         y + (i / columns) * (height + gap), w, height, LANDSCAPE_CARD, 8);
    view.metrics[first + i] = {
        card,
        landscapeText(card, 3, top, w - 6, titles ? titles[i] : "",
               &lv_font_jkbms_12, LANDSCAPE_MUTED, LV_TEXT_ALIGN_CENTER),
        landscapeText(card, 3, valueY, w - 6, "--", font, colors ? colors[i] : LANDSCAPE_TEXT,
               LV_TEXT_ALIGN_CENTER),
        detail ? landscapeText(card, 3, valueY + font->line_height + 2, w - 6, "",
                        &lv_font_montserrat_12, LANDSCAPE_MUTED, LV_TEXT_ALIGN_CENTER) : nullptr};
  }
}

// The original screens use black panels, hairline dividers and the dashboard fonts.
bool classicCreate(LandscapeView& view) {
  if (!landscapeCreate(view)) return false;
  lv_obj_set_style_bg_color(view.screen, C_BG, 0);
  return true;
}

LandscapeMetric classicMetric(lv_obj_t* parent, int x, int y, int w, int h, const char* title,
                              const lv_font_t* font, UiColor color, bool valueFirst = false) {
  const int total = font->line_height + 2 + lv_font_jkbms_12.line_height;
  const int top = std::max<int>(0, (h - total) / 2);
  const int titleY = top + (valueFirst ? font->line_height + 2 : 0);
  const int valueY = top + (valueFirst ? 0 : lv_font_jkbms_12.line_height + 2);
  return {parent,
          landscapeText(parent, x, y + titleY, w, title, &lv_font_jkbms_12, C_DIM, LV_TEXT_ALIGN_CENTER),
          landscapeText(parent, x, y + valueY, w, "-", font, color, LV_TEXT_ALIGN_CENTER), nullptr};
}

void wideRain(const ClockView& clock) {
  auto& view = wideView(WideScreen::RAIN);
  if (classicCreate(view)) {
    landscapeText(view.screen, 8, 25, 304, "未来 12 小时 · 概率 / 雨量",
                  &lv_font_jkbms_12, C_DIM, LV_TEXT_ALIGN_CENTER);
    for (int i = 0; i < 12; ++i) {
      auto* card = createPanel(view.screen, 8 + (i % 4) * 77, 43 + (i / 4) * 60, 73, 56, 8);
      view.metrics[i] = {
          card,
          landscapeText(card, 3, 4, 65, "", &lv_font_jkbms_12, C_DIM, LV_TEXT_ALIGN_CENTER),
          landscapeText(card, 3, 17, 65, "-", &lv_font_dashboard_metric_20, C_BLUE, LV_TEXT_ALIGN_CENTER),
          landscapeText(card, 3, 38, 65, "- mm", &lv_font_jkbms_12, C_DIM, LV_TEXT_ALIGN_CENTER)};
    }
  }
  loadPage(view.screen, Page::HOME, 1, 2, "降雨预报");
  const int hour = clock.valid ? 10 * (clock.timeText[0] - '0') + clock.timeText[1] - '0' : 0;
  for (int i = 0; i < 12; ++i) {
    auto& metric = view.metrics[i];
    const bool valid = clock.weatherOnline && i < clock.weatherHourlyCount;
    if (valid) {
      lv_label_set_text_fmt(metric.label, "%02d:00", (hour + i) % 24);
      setLabelPrintf(metric.value, "%u%%", unsigned(clock.weatherRainProbability[i]));
      setLabelPrintf(metric.detail, "%.1f mm", clock.weatherRainMm[i]);
    } else {
      lv_label_set_text(metric.label, "--:--");
      lv_label_set_text(metric.value, "-");
      lv_label_set_text(metric.detail, "- mm");
    }
    lv_obj_set_style_text_color(metric.detail, valid && clock.weatherRainMm[i] >= 0.1f
        ? rainIntensityColor(clock.weatherRainMm[i]) : lv_color_t(C_DIM), 0);
  }
}

void wideClockDigits(LandscapeView& view, lv_obj_t* card, int y) {
  const auto* font = &lv_font_dashboard_time_48;
  const int digitWidth = lv_font_get_glyph_width(font, '0', 0);
  const int colonWidth = lv_font_get_glyph_width(font, ':', 0);
  int left = (184 - 4 * digitWidth - colonWidth) / 2;
  for (unsigned i = 0; i < std::size(view.hourMinute); ++i) {
    const int cell = i == 2 ? colonWidth : digitWidth;
    createRollingText(view.hourMinute[i], card, left, y, cell, font, C_WHITE, LV_TEXT_ALIGN_CENTER);
    left += cell;
  }
  view.label[1] = landscapeText(card, 12, y + 54, 124, "", &lv_font_jkbms_12, C_WHITE);
  for (unsigned i = 0; i < std::size(view.seconds); ++i)
    createRollingText(view.seconds[i], card, 143 + i * 13, y + 51, 13,
                        &lv_font_montserrat_16, C_DIM, LV_TEXT_ALIGN_CENTER);
}

void setWideDrawerX(void* drawer, int32_t x) {
  lv_obj_set_x(static_cast<lv_obj_t*>(drawer), x);
}

void createWideDrawer(LandscapeView& view) {
  auto* viewport = createPanel(view.screen, 192, 26, WIDE_DRAWER_WIDTH, 202, 0);
  lv_obj_remove_style_all(viewport);
  lv_obj_set_size(viewport, WIDE_DRAWER_WIDTH, 202);
  lv_obj_set_pos(viewport, 192, 26);
  lv_obj_clear_flag(viewport, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(viewport, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  view.drawer = createPanel(viewport, WIDE_DRAWER_WIDTH, 0, WIDE_DRAWER_WIDTH, 202, 12);
  view.drawerSelection = 0xff;
  for (int i = 0; i < 3; ++i) {
    const bool selected = i == 1;
    auto* row = createPanel(view.drawer, 3, 5 + i * 64, 116, 61, 8);
    lv_obj_set_style_bg_color(row, selected ? C_CARD_ALT : C_CARD, 0);
    lv_obj_set_style_border_color(row, selected ? C_GREEN : C_FAINT, 0);
    view.drawerRows[i].detail = iconPart(row, 4, 18, 36, 36,
                                        selected ? C_CARD_ALT : C_CARD, 0);
    lv_obj_set_style_transform_scale_x(view.drawerRows[i].detail, 166, 0);
    lv_obj_set_style_transform_scale_y(view.drawerRows[i].detail, 166, 0);
    view.drawerRows[i].value = landscapeText(row, 30, 21, 83, "", &lv_font_launcher_16,
                                             selected ? C_WHITE : NAS_WHITE);
    lv_label_set_long_mode(view.drawerRows[i].value, LV_LABEL_LONG_DOT);
  }
}

void wideUpdateDrawer(LandscapeView& view, const ClockView& clock) {
  const bool open = clock.launcherVisible && clock.enabledAppCount;
  if (open && !view.drawer) createWideDrawer(view);
  if (!view.drawer) return;
  if (open && view.drawerSelection != clock.selectedAppIndex) {
    for (int i = 0; i < 3; ++i) {
      const auto index = launcherWrap(clock.selectedAppIndex, i - 1, clock.enabledAppCount);
      const char* name = clock.launcherAppNames[index];
      lv_label_set_text(view.drawerRows[i].value, name ? name : "");
      rebuildLauncherIcon(view.drawerRows[i].detail, clock.launcherAppIds[index],
                          i == 1 ? C_GREEN : C_DIM);
    }
    view.drawerSelection = clock.selectedAppIndex;
  }
  if (view.drawerOpen == open) return;
  view.drawerOpen = open;
  lv_anim_delete(view.drawer, setWideDrawerX);
  lv_anim_t animation;
  lv_anim_init(&animation);
  lv_anim_set_var(&animation, view.drawer);
  lv_anim_set_values(&animation, lv_obj_get_style_x(view.drawer, LV_PART_MAIN),
                     open ? 0 : WIDE_DRAWER_WIDTH);
  lv_anim_set_duration(&animation, 230);
  lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&animation, setWideDrawerX);
  lv_anim_start(&animation);
}

void wideShowClock(const ClockView& clock, uint32_t revision) {
  if (clock.weatherRainVisible) { wideRain(clock); return; }
  auto& view = wideView(WideScreen::CLOCK);
  if (classicCreate(view)) {
    auto* hero = createPanel(view.screen, 8, 26, 184, 148, 12);
    lv_obj_set_style_border_width(hero, 0, 0);
    lv_obj_set_style_bg_color(hero, lv_color_hex(0x2E3D52), 0);
    view.trends[0] = landscapeCanvas(hero, 0, 0, 184, 148);
    wideClockDigits(view, hero, 69);
    auto* summary = createPanel(view.screen, 8, 181, 184, 47, 8);
    view.label[2] = iconPart(summary, 5, 13, 23, 24, C_CARD, 0);
    view.label[3] = landscapeText(summary, 30, 5, 142, "", &lv_font_jkbms_12, C_WHITE);
    view.label[4] = landscapeText(summary, 30, 20, 67, "-", &lv_font_dashboard_metric_20, C_WHITE);
    auto* humidity = lv_image_create(summary);
    lv_image_set_src(humidity, &lv_image_dashboard_humidity);
    lv_obj_set_pos(humidity, 95, 18);
    lv_obj_set_size(humidity, 24, 24);
    view.label[5] = landscapeText(summary, 119, 20, 56, "-", &lv_font_dashboard_metric_20,
                                   C_WHITE, LV_TEXT_ALIGN_RIGHT);

    auto* metrics = createPanel(view.screen, 200, 26, 112, 202, 12);
    legacyDivider(metrics, 55, 10, 1, 180);
    for (int i = 0; i < 6; ++i) {
      const int y = (i / 2) * 66;
      view.metrics[i] = classicMetric(metrics, 2 + (i % 2) * 54, y, 52, 66, "",
                                       &lv_font_dashboard_metric_20,
                                       C_WHITE, true);
      lv_obj_set_style_text_letter_space(view.metrics[i].value, -1, 0);
      if (i > 0 && i % 2 == 0) legacyDivider(metrics, 5, y, 100, 1);
    }
  }
  if (lv_screen_active() != view.screen) loadPage(view.screen, Page::HOME, 0, 0, "时钟");
  landscapeUpdateClock(view, clock);
  wideUpdateDrawer(view, clock);
  if (view.sampled && view.revision == revision && view.weatherLive == clock.weatherLive) return;
  view.sampled = true;
  view.revision = revision;
  view.weatherLive = clock.weatherLive;
  const uint8_t code = clock.weatherOnline ? clock.weatherCode : 3;
  if (view.key != code) {
    view.key = code;
    rebuildWeatherIcon(view.label[2], code);
  }
  auto& wall = view.trends[0];
  loadWeatherBackdrop(wall.object, wall.pixels, wall.width, wall.height, clock, view.backdrop);
  const char* district = clock.weatherDistrict;
  lv_label_set_text(view.label[3], *district && uiFontSupports(district) ? district : "--");
  if (clock.weatherOnline) {
    setLabelPrintf(view.label[4], "%.0f°", clock.weatherTemperatureC);
    setLabelPrintf(view.label[5], "%u%%", unsigned(clock.weatherHumidity));
  } else {
    lv_label_set_text(view.label[4], "-°");
    lv_label_set_text(view.label[5], "-%");
  }

  lv_obj_t* values[6];
  lv_obj_t* titles[6];
  for (int i = 0; i < 6; ++i) {
    values[i] = view.metrics[i].value;
    titles[i] = view.metrics[i].label;
  }
  updateHomeWeatherMetrics(clock, values, titles);
}

void wideShowInstrument(const UiBmsData* bms, const UiGpsState& gps, uint32_t revision) {
  auto& view = wideView(WideScreen::INSTRUMENT);
  if (classicCreate(view)) {
    auto* speed = createPanel(view.screen, 8, 26, 133, 136, 12);
    view.label[0] = landscapeText(speed, 3, 7, 125, "--", &lv_font_dashboard_speed_72,
                                   C_WHITE, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_text_letter_space(view.label[0], -4, 0);
    landscapeText(speed, 6, 77, 119, "km/h", &lv_font_dashboard_small_10, C_DIM,
                  LV_TEXT_ALIGN_CENTER);
    legacyDivider(speed, 9, 95, 113, 1);
    landscapeText(speed, 10, 105, 31, "SOC", &lv_font_dashboard_label_12, C_DIM);
    view.label[1] = landscapeText(speed, 83, 104, 38, "-%", &lv_font_dashboard_label_12,
                                   C_GREEN, LV_TEXT_ALIGN_RIGHT);
    view.bar[0] = landscapeBar(speed, 10, 122, 110, C_GREEN);

    auto* power = createPanel(view.screen, 149, 26, 163, 136, 12);
    view.trends[0] = landscapeCanvas(power, 3, 55, 154, 75);
    landscapeText(power, 7, 6, 77, "POWER (W)", &lv_font_dashboard_micro_7, C_DIM);
    view.label[2] = landscapeText(power, 9, 13, 127, "0000", &lv_font_dashboard_power_40,
                                   C_WHITE, LV_TEXT_ALIGN_RIGHT);
    lv_obj_set_style_text_letter_space(view.label[2], -2, 0);
    landscapeText(power, 141, 36, 13, "W", &lv_font_dashboard_small_10, C_DIM);
    constexpr const char* scale[]{"-2200", "0", "+1500"};
    constexpr int y[]{59, 96, 119};
    for (int i = 0; i < 3; ++i)
      landscapeText(power, 6, y[i], 27, scale[i], &lv_font_dashboard_micro_7, C_DIM);

    auto* strip = createPanel(view.screen, 8, 169, 304, 54, 9);
    constexpr const char* titles[]{"PACK VOLT", "CURRENT", "SOC", "DELTA"};
    constexpr const char* units[]{"V", "A", "%", "mV"};
    for (int i = 0; i < 4; ++i) {
      const int x = i * 75;
      if (i != 0) legacyDivider(strip, x, 9, 1, 34);
      view.metrics[i].value = landscapeText(strip, x + 2, 7, 51, "-",
                                             &lv_font_dashboard_metric_20, C_WHITE, LV_TEXT_ALIGN_RIGHT);
      landscapeText(strip, x + 55, 15, 18, units[i], &lv_font_dashboard_micro_7, C_DIM);
      landscapeText(strip, x + 2, 33, 70, titles[i], &lv_font_dashboard_micro_7,
                    C_DIM, LV_TEXT_ALIGN_CENTER);
    }
  }
  loadPage(view.screen, Page::INSTRUMENT, 0, 4, "仪表");
  const bool compact = gps.speedValid && gps.speedKmh >= 99.5f;
  lv_obj_set_style_text_font(view.label[0], compact ? &lv_font_dashboard_time_48 :
                             &lv_font_dashboard_speed_72, 0);
  lv_obj_set_y(view.label[0], compact ? 19 : 7);
  if (gps.speedValid) setLabelPrintf(view.label[0], "%.0f", gps.speedKmh);
  else lv_label_set_text(view.label[0], "--");
  if (bms) {
    setLabelPrintf(view.label[1], "%u%%", unsigned(bms->soc));
    setLabelPrintf(view.label[2], "%.0f", fabsf(bms->power));
    setLabelPrintf(view.metrics[0].value, "%.0f", bms->totalVoltage);
    setLabelPrintf(view.metrics[1].value, "%.1f", fabsf(bms->current));
    setLabelPrintf(view.metrics[2].value, "%u", unsigned(bms->soc));
    setLabelPrintf(view.metrics[3].value, "%.0f", bms->cellDiff);
    lv_obj_set_style_text_color(view.label[1], C_GREEN, 0);
    lv_obj_set_style_text_color(view.label[2], C_WHITE, 0);
    lv_obj_set_style_text_color(view.metrics[0].value, C_BLUE, 0);
    lv_obj_set_style_text_color(view.metrics[1].value, bms->current < 0 ? C_RED : C_BLUE, 0);
    lv_obj_set_style_text_color(view.metrics[2].value, socGradientLv(bms->soc / 100.0f), 0);
    lv_obj_set_style_text_color(view.metrics[3].value, bms->cellDiff > 80.0f ? C_RED :
                                bms->cellDiff > 30.0f ? C_YELLOW : C_GREEN, 0);
  } else {
    lv_label_set_text(view.label[1], "-%");
    lv_label_set_text(view.label[2], "0000");
    lv_obj_set_style_text_color(view.label[1], C_DIM, 0);
    lv_obj_set_style_text_color(view.label[2], C_DIM, 0);
    for (int i = 0; i < 4; ++i) {
      lv_label_set_text(view.metrics[i].value, "-");
      lv_obj_set_style_text_color(view.metrics[i].value, C_DIM, 0);
    }
  }
  lv_bar_set_value(view.bar[0], bms ? bms->soc : 0, LV_ANIM_OFF);
  landscapePower(view, landscapePowerHistory[0], bms, revision, 32, 7, 68);
}

const char* classicBmsState(const UiBmsData* bms) {
  if (!bms) return "--";
  if (bms->current > 0.05f) return "充电";
  if (bms->current < -0.05f) return "放电";
  return "静置";
}

void wideShowBms(const UiBmsData* bms, uint32_t revision) {
  auto& view = wideView(WideScreen::BMS);
  if (classicCreate(view)) {
    auto* power = createPanel(view.screen, 8, 26, 150, 147, 10);
    auto* state = createPanel(power, 6, 6, 55, 19, 9);
    lv_obj_set_style_border_color(state, C_GREEN, 0);
    view.label[0] = landscapeText(state, 0, 2, 52, "--", &lv_font_jkbms_12, C_GREEN,
                                   LV_TEXT_ALIGN_CENTER);
    view.label[1] = landscapeText(power, 57, 3, 74, "-", &lv_font_montserrat_24,
                                   C_WHITE, LV_TEXT_ALIGN_RIGHT);
    landscapeText(power, 133, 12, 12, "W", &lv_font_montserrat_10, C_DIM);
    view.trends[0] = landscapeCanvas(power, 4, 36, 140, 105);
    landscapeText(power, 9, 38, 42, "+2200", &lv_font_montserrat_8, C_DIM);
    landscapeText(power, 9, 129, 42, "-1500", &lv_font_montserrat_8, C_DIM);

    auto* electrical = createPanel(view.screen, 166, 26, 146, 147, 10);
    constexpr const char* titles[]{"总电压", "总电流", "容量"};
    constexpr UiColor colors[]{C_WHITE, C_GREEN, C_GREEN};
    for (int i = 0; i < 3; ++i) {
      view.metrics[i] = classicMetric(electrical, 4, 4 + 46 * i, 136, 44, titles[i],
                                      &lv_font_montserrat_20, colors[i]);
      if (i != 0) legacyDivider(electrical, 9, 46 * i, 126, 1);
    }
    view.bar[0] = landscapeBar(electrical, 9, 140, 126, C_GREEN);

    auto* bottom = createPanel(view.screen, 8, 179, 304, 44, 8);
    constexpr const char* footer[]{"电池1", "电池2", "MOS", "dV", "L#-", "H#-"};
    constexpr UiColor footerColors[]{C_RED, C_ORANGE, C_YELLOW, C_YELLOW, C_GREEN, C_RED};
    for (int i = 0; i < 6; ++i) {
      if (i) legacyDivider(bottom, 50 * i, 7, 1, 28);
      view.metrics[3+i] = classicMetric(bottom, 50 * i + 2, 1, 46, 40, footer[i],
                                        &lv_font_montserrat_12, footerColors[i]);
    }
  }
  loadPage(view.screen, Page::BMS, 1, 4, "JK-BMS");
  lv_label_set_text(view.label[0], bms && bms->faultCode ? "故障" : classicBmsState(bms));
  lv_obj_set_style_text_color(view.label[0], bms ? (bms->faultCode ? C_RED : C_GREEN) : C_DIM, 0);
  if (bms) setLabelPrintf(view.label[1], "%.0f", fabsf(bms->power));
  else lv_label_set_text(view.label[1], "-");
  landscapeValue(view, 0, bms, "%.2f V", bms ? bms->totalVoltage : 0);
  landscapeValue(view, 1, bms, "%+.1f A", bms ? bms->current : 0);
  landscapeValue(view, 2, bms, "%u%%", bms ? unsigned(bms->soc) : 0);
  lv_obj_set_style_text_color(view.metrics[1].value, bms && bms->current < 0 ? C_ORANGE : C_GREEN, 0);
  lv_obj_set_style_text_color(view.metrics[2].value, bms ? socGradientLv(bms->soc / 100.0f) :
                              lv_color_t(C_DIM), 0);
  lv_bar_set_value(view.bar[0], bms ? bms->soc : 0, LV_ANIM_OFF);
  for (int i = 0; i < 3; ++i)
    landscapeValue(view, 3+i, bms, "%.1f°", bms ? bms->temp[i] : 0);
  landscapeValue(view, 6, bms, "%.0f mV", bms ? bms->cellDiff : 0);
  landscapeValue(view, 7, bms, "%.3f", bms ? bms->minCell : 0);
  landscapeValue(view, 8, bms, "%.3f", bms ? bms->maxCell : 0);
  if (bms) {
    lv_label_set_text_fmt(view.metrics[7].label, "L#%u", unsigned(bms->minCellIdx) + 1);
    lv_label_set_text_fmt(view.metrics[8].label, "H#%u", unsigned(bms->maxCellIdx) + 1);
  } else {
    lv_label_set_text(view.metrics[7].label, "L#-");
    lv_label_set_text(view.metrics[8].label, "H#-");
  }
  landscapePower(view, landscapePowerHistory[1], bms, revision, 0, 0, 0, true);
}

void wideShowCells(const UiBmsData* bms) {
  auto& view = wideView(WideScreen::CELLS);
  constexpr unsigned maxCells = std::size(UiBmsData{}.cellVoltage);
  if (classicCreate(view)) {
    auto* header = createPanel(view.screen, 8, 26, 213, 26, 8);
    view.label[0] = landscapeText(header, 5, 4, 45, "-S", &lv_font_montserrat_14, C_WHITE);
    view.label[1] = landscapeText(header, 50, 6, 154, "dV -", &lv_font_jkbms_12,
                                   C_YELLOW, LV_TEXT_ALIGN_RIGHT);
    for (unsigned i = 0; i < maxCells; ++i) {
      auto* card = createPanel(view.screen, 8, 56, 51, 25, 5);
      view.metrics[i] = {
          card,
          landscapeText(card, 2, 1, 45, "", &lv_font_montserrat_8, C_DIM, LV_TEXT_ALIGN_CENTER),
          landscapeText(card, 2, 11, 45, "-", &lv_font_montserrat_12, C_WHITE, LV_TEXT_ALIGN_CENTER),
          nullptr};
      lv_label_set_text_fmt(view.metrics[i].label, "#%02u", i + 1);
    }
    auto* data = createPanel(view.screen, 229, 26, 83, 197, 9);
    view.label[2] = landscapeText(data, 3, 7, 75, "-", &lv_font_jkbms_12, C_GREEN, LV_TEXT_ALIGN_CENTER);
    view.label[3] = landscapeText(data, 3, 24, 75, "--%", &lv_font_montserrat_24, C_GREEN,
                                   LV_TEXT_ALIGN_CENTER);
    view.bar[0] = landscapeBar(data, 7, 56, 67, C_GREEN);
    constexpr const char* titles[]{"容量", "充电电流", "剩余时间"};
    for (int i = 0; i < 3; ++i) {
      const int y = 65 + 42 * i;
      legacyDivider(data, 7, y, 67, 1);
      auto metric = classicMetric(data, 4, y + 2, 73, 38, titles[i], &lv_font_montserrat_14, C_WHITE);
      if (i < 2) view.label[4 + i] = metric.value;
      else view.metrics[0].detail = metric.value;
    }
  }
  loadPage(view.screen, Page::CELLS, 2, 4, "电芯电压");
  const unsigned count = bms ? std::min<unsigned>(maxCells, bms->cellCount) : 0;
  if (view.key != count) {
    view.key = count;
    const int rows = std::max(1U, (count + 3) / 4);
    const int height = std::min(45, (167 - (rows - 1) * 3) / rows);
    for (unsigned i = 0; i < maxCells; ++i) {
      auto& metric = view.metrics[i];
      lv_obj_set_flag(metric.card, LV_OBJ_FLAG_HIDDEN, i >= count);
      if (i >= count) continue;
      const int cols = std::min<unsigned>(4, count - (i / 4) * 4);
      lv_obj_set_pos(metric.card, 8 + (4 - cols) * 27 + (i % 4) * 54, 56 + (i / 4) * (height + 3));
      lv_obj_set_height(metric.card, height);
      const int top = std::max(1, (height - 23) / 2);
      lv_obj_set_y(metric.label, top);
      lv_obj_set_y(metric.value, top + 9);
    }
  }
  for (unsigned i = 0; i < count; ++i) {
    auto& metric = view.metrics[i];
    const lv_color_t color = i == bms->maxCellIdx ? C_RED :
                             i == bms->minCellIdx ? C_GREEN : C_WHITE;
    setLabelPrintf(metric.value, "%.3f", bms->cellVoltage[i]);
    lv_obj_set_style_text_color(metric.value, color, 0);
    lv_obj_set_style_border_color(metric.card, i == bms->maxCellIdx || i == bms->minCellIdx
                                             ? color : lv_color_t(C_FAINT), 0);
  }
  lv_bar_set_value(view.bar[0], bms ? bms->soc : 0, LV_ANIM_OFF);
  lv_label_set_text(view.label[2], classicBmsState(bms));
  if (bms) {
    setLabelPrintf(view.label[0], "%uS", unsigned(bms->cellCount));
    setLabelPrintf(view.label[1], "dV %.0f mV", bms->cellDiff);
    setLabelPrintf(view.label[3], "%u%%", unsigned(bms->soc));
    char capacity[16], eta[16];
    formatRemainingCapacity(*bms, capacity, sizeof(capacity));
    setLabelPrintf(view.label[4], "%s Ah", capacity);
    setLabelPrintf(view.label[5], "%.1f A", bms->current > 0.05f ? bms->current : 0);
    const bool charging = formatChargeEta(*bms, eta, sizeof(eta));
    auto* etaLabel = view.metrics[0].detail;
    lv_label_set_text(etaLabel, eta);
    lv_obj_set_style_text_color(etaLabel, charging ? C_GREEN : C_DIM, 0);
  } else {
    lv_label_set_text(view.label[0], "-S");
    lv_label_set_text(view.label[1], "dV -");
    lv_label_set_text(view.label[3], "--%");
    lv_label_set_text(view.label[4], "--.- Ah");
    lv_label_set_text(view.label[5], "--.- A");
    lv_label_set_text(view.metrics[0].detail, "--:--");
  }
  lv_obj_set_style_text_color(view.label[3], bms ? socGradientLv(bms->soc / 100.0f) :
                              lv_color_t(C_DIM), 0);
}

void wideShowGps(const UiGpsState& gps) {
  auto& view = wideView(WideScreen::GPS);
  if (classicCreate(view)) {
    auto* speed = createPanel(view.screen, 8, 26, 133, 113, 12);
    view.label[0] = landscapeText(speed, 3, 5, 125, "-", &lv_font_manrope_72, C_WHITE,
                                   LV_TEXT_ALIGN_CENTER);
    landscapeText(speed, 4, 82, 123, "km/h", &lv_font_montserrat_10, C_DIM,
                  LV_TEXT_ALIGN_CENTER);
    auto* trip = createPanel(view.screen, 8, 146, 133, 77, 9);
    view.metrics[0] = classicMetric(trip, 3, 1, 125, 36, "TRIP", &lv_font_montserrat_16, C_WHITE);
    legacyDivider(trip, 8, 38, 115, 1);
    view.metrics[1] = classicMetric(trip, 3, 39, 125, 35, "MAX SPEED", &lv_font_montserrat_16, C_WHITE);
    auto* accuracy = createPanel(view.screen, 149, 26, 163, 197, 10);
    constexpr const char* titles[]{"卫星", "HDOP", "ALT", "HEADING"};
    for (int i = 0; i < 4; ++i)
      view.metrics[2+i] = classicMetric(accuracy, 3 + (i % 2) * 79, 4 + (i / 2) * 56,
                                         75, 52, titles[i], &lv_font_montserrat_16, C_WHITE);
    legacyDivider(accuracy, 8, 59, 145, 1);
    legacyDivider(accuracy, 80, 9, 1, 98);
    legacyDivider(accuracy, 8, 117, 145, 1);
    view.label[1] = landscapeText(accuracy, 9, 129, 143, "LAT  -", &lv_font_montserrat_12, C_WHITE);
    view.label[2] = landscapeText(accuracy, 9, 152, 143, "LON  -", &lv_font_montserrat_12, C_WHITE);
    view.label[3] = landscapeText(accuracy, 8, 177, 145, "NO FIX", &lv_font_montserrat_10,
                                   C_DIM, LV_TEXT_ALIGN_RIGHT);
  }
  loadPage(view.screen, Page::GPS, 3, 4, "定位信息");
  const bool compact = gps.speedValid && gps.speedKmh >= 99.5f;
  lv_obj_set_style_text_font(view.label[0], compact ? &lv_font_manrope_48 : &lv_font_manrope_72, 0);
  lv_obj_set_y(view.label[0], compact ? 17 : 5);
  if (gps.speedValid) setLabelPrintf(view.label[0], "%.0f", gps.speedKmh);
  else lv_label_set_text(view.label[0], "-");
  landscapeValue(view, 0, gps.valid, "%.2f km", gps.tripKm);
  landscapeValue(view, 1, gps.speedValid, "%.0f km/h", gps.maxSpeedKmh);
  landscapeValue(view, 2, gps.detailsValid, "%u", unsigned(gps.satellites));
  landscapeValue(view, 3, gps.detailsValid, "%.1f", gps.hdopX10 / 10.0f);
  landscapeValue(view, 4, gps.detailsValid, "%.0f m", gps.altitudeM);
  landscapeValue(view, 5, gps.speedValid, "%.0f°", gps.headingDeg);
  if (gps.valid) {
    setLabelPrintf(view.label[1], "LAT  %.6f", gps.latitude);
    setLabelPrintf(view.label[2], "LON  %.6f", gps.longitude);
  } else {
    lv_label_set_text(view.label[1], "LAT  -");
    lv_label_set_text(view.label[2], "LON  -");
  }
  lv_label_set_text(view.label[3], gps.valid ? "FIX" : "NO FIX");
  lv_obj_set_style_text_color(view.label[3], gps.valid ? C_GREEN : C_DIM, 0);
}

void wideShowSettings(const SettingsMenuItem* items, size_t count, uint8_t selected,
                      bool editing, const char* wifi, const char* ap) {
  auto& view = wideView(WideScreen::SETTINGS);
  if (classicCreate(view)) {
    for (size_t i = 0; i < count; ++i) {
      const bool last = i + 1 == count && count % 2;
      const int width = last ? 304 : 149;
      auto* row = createPanel(view.screen, 8 + 155 * (i % 2), 26 + 34 * (i / 2), width, 30, 7);
      view.metrics[i] = {
          row,
          landscapeText(row, 7, 8, 68, "", &lv_font_jkbms_12, C_DIM),
          landscapeText(row, width - 73, 8, 64, "", &lv_font_jkbms_12, C_WHITE, LV_TEXT_ALIGN_RIGHT),
          nullptr};
    }
    auto* info = createPanel(view.screen, 8, 198, 304, 35, 8);
    view.label[0] = landscapeText(info, 7, 3, 205, "", &lv_font_jkbms_12, C_DIM);
    lv_obj_set_height(view.label[0], 28);
    lv_label_set_long_mode(view.label[0], LV_LABEL_LONG_WRAP);
    view.label[1] = landscapeText(info, 219, 10, 75, "", &lv_font_jkbms_12, C_DIM,
                                   LV_TEXT_ALIGN_RIGHT);
  }
  loadPage(view.screen, Page::SETTINGS, 0, 0, "设置");
  for (size_t i = 0; i < count; ++i) {
    const bool active = i == selected;
    auto& metric = view.metrics[i];
    lv_label_set_text(metric.label, items[i].label);
    lv_label_set_text(metric.value, items[i].value);
    lv_obj_set_style_bg_color(metric.card, active ? C_CARD_ALT : C_CARD, 0);
    lv_obj_set_style_border_color(metric.card, active && editing ? C_GREEN : C_FAINT, 0);
    lv_obj_set_style_text_color(metric.label, active ? C_WHITE : C_DIM, 0);
    lv_obj_set_style_text_color(metric.value, active ? C_GREEN : C_WHITE, 0);
  }
  const bool compact = std::strncmp(wifi, "IPv4 ", 5) == 0 && std::strstr(wifi, "获取中") == nullptr;
  lv_obj_set_style_text_font(view.label[0], compact ? &lv_font_montserrat_8 : &lv_font_jkbms_12, 0);
  lv_obj_set_style_text_line_space(view.label[0], compact ? 3 : 0, 0);
  lv_label_set_text(view.label[0], wifi);
  lv_label_set_text(view.label[1], ap);
}

void wideNasValueUnit(lv_obj_t* value, lv_obj_t* unit, const char* text, bool live) {
  const char* separator = live ? std::strchr(text, ' ') : nullptr;
  const char* suffix = separator ? separator + 1 : nullptr;
  const size_t length = live ? std::strlen(text) : 0;
  if (!separator && length > 1 && std::strchr("MGT", text[length - 1])) {
    separator = text + length - 1;
    suffix = separator;
  }
  if (separator) setLabelPrintf(value, "%.*s", int(separator - text), text);
  else lv_label_set_text(value, live ? text : "--");
  lv_label_set_text(unit, suffix ? suffix : "");
}

void wideNasOverview(const NasState& nas, uint32_t revision) {
  auto& view = wideView(WideScreen::NAS);
  const bool first = landscapeCreate(view);
  if (first) {
    constexpr const char* primary[]{"CPU", "内存", "CPU 温度"};
    constexpr UiColor colors[]{NAS_GREEN, NAS_YELLOW, NAS_ORANGE};
    wideGrid(view, primary, 3, 3, 8, 26, 304, 48, &lv_font_dashboard_metric_20, colors);
    auto* network = landscapePanel(view.screen, 8, 79, 304, 94, LANDSCAPE_CARD, 10);
    for (int i = 0; i < 2; ++i) {
      const int x = 8 + 147 * i;
      const auto color = i == 0 ? NAS_WHITE : NAS_GREEN;
      landscapeText(network, x, 10, 28, i == 0 ? "下载" : "上传", &lv_font_jkbms_12,
                    i == 0 ? LANDSCAPE_BLUE : NAS_GREEN);
      view.label[i] = landscapeText(network, x + 31, 5, 69, "--", &lv_font_dashboard_metric_20,
                                    color, LV_TEXT_ALIGN_RIGHT);
      lv_obj_set_style_text_letter_space(view.label[i], -1, 0);
      view.label[2 + i] = landscapeText(network, x + 104, 11, 39, "",
                                        &lv_font_jkbms_12, LANDSCAPE_MUTED);
    }
    view.trends[0] = landscapeCanvas(network, 6, 29, 292, 59);
    constexpr const char* secondary[]{"CPU 频率", "可用内存", "风扇"};
    constexpr UiColor secondaryColors[]{NAS_WHITE, NAS_GREEN, NAS_ORANGE};
    for (int i = 0; i < 3; ++i) {
      const int left = 309 * i / 3;
      const int w = 309 * (i + 1) / 3 - left - 5;
      auto* card = landscapePanel(view.screen, 8 + left, 178, w, 47, LANDSCAPE_CARD, 8);
      view.metrics[3 + i] = {
          card, landscapeText(card, 4, 5, w - 8, secondary[i], &lv_font_jkbms_12,
                              LANDSCAPE_MUTED, LV_TEXT_ALIGN_CENTER),
          landscapeText(card, 2, 20, w - 34, "--", &lv_font_dashboard_metric_20,
                        secondaryColors[i], LV_TEXT_ALIGN_RIGHT),
          landscapeText(card, w - 29, 27, 27, "", &lv_font_jkbms_12, LANDSCAPE_MUTED)};
    }
  }
  landscapeLoad(view, Page::NAS, 0, 3, "NAS 概览");
  const bool live = nas.connected && nas.valid;
  landscapeValue(view, 0, live, "%.0f%%", nas.cpu_percent);
  landscapeValue(view, 1, live, "%.0f%%", nas.memory_percent);
  landscapeValue(view, 2, live, "%.0f°", nas.cpu_temperature_c);
  char text[24];
  std::snprintf(text, sizeof(text), "%.2f GHz", nas.cpu_frequency_mhz / 1000.0f);
  wideNasValueUnit(view.metrics[3].value, view.metrics[3].detail, text, live && nas.cpu_frequency_mhz);
  formatNasCompactBytes(text, sizeof(text), nas.memory_available_bytes);
  wideNasValueUnit(view.metrics[4].value, view.metrics[4].detail, text, live);
  std::snprintf(text, sizeof(text), "%u rpm", unsigned(nas.fan_rpm));
  wideNasValueUnit(view.metrics[5].value, view.metrics[5].detail, text, live);
  formatNetworkRate(text, sizeof(text), nas.lan_rx_bps);
  wideNasValueUnit(view.label[0], view.label[2], text, live);
  formatNetworkRate(text, sizeof(text), nas.lan_tx_bps);
  wideNasValueUnit(view.label[1], view.label[3], text, live);
  const bool changed = updateLandscapeNasNetworkHistory(nas, live, revision);
  if (first || changed || view.revision != revision || view.sampled != live) {
    view.revision = revision;
    view.sampled = live;
    paintNasNetwork(view.trends[0], 4);
  }
}

void wideNasTrend(const NasState& nas) {
  auto& view = wideView(WideScreen::NAS_TREND);
  constexpr UiColor colors[]{NAS_GREEN, NAS_YELLOW, NAS_ORANGE};
  const bool first = landscapeCreate(view);
  if (first) {
    constexpr const char* titles[]{"CPU", "内存", "CPU 温度"};
    for (int i = 0; i < 3; ++i) {
      auto* panel = landscapePanel(view.screen, 8, 26 + 66 * i, 304, 63, LANDSCAPE_CARD, 10);
      landscapeText(panel, 5, 13, 83, titles[i], &lv_font_jkbms_12, LANDSCAPE_MUTED, LV_TEXT_ALIGN_CENTER);
      view.label[i] = landscapeText(panel, 5, 29, 83, "--", &lv_font_dashboard_metric_20,
                             colors[i], LV_TEXT_ALIGN_CENTER);
      view.trends[i] = landscapeCanvas(panel, 94, 6, 204, 51);
    }
  }
  landscapeLoad(view, Page::NAS, 1, 3, "NAS 趋势");
  const bool live = nas.valid && nas.connected;
  const uint32_t now = millis();
  if (!live) {
    nasTrend.historyCount = 0;
    nasTrend.lastSampleMs = 0;
  } else if (!nasTrend.lastSampleMs || now - nasTrend.lastSampleMs >= 3000) {
    pushNasTrend(nas);
    nasTrend.lastSampleMs = now;
  }
  const bool redraw = first || view.revision != nasTrend.lastSampleMs || view.sampled != live;
  view.revision = nasTrend.lastSampleMs;
  view.sampled = live;
  const float values[]{nas.cpu_percent, nas.memory_percent, nas.cpu_temperature_c};
  for (uint8_t i = 0; i < 3; ++i) {
    if (live) setLabelPrintf(view.label[i], i == 2 ? "%.0f°" : "%.0f%%", values[i]);
    else lv_label_set_text(view.label[i], "--");
    if (redraw) paintNasTrend(view.trends[i], i, colors[i]);
  }
}

void wideNasDisks(const NasState& nas) {
  auto& view = wideView(WideScreen::NAS_STORAGE);
  if (landscapeCreate(view)) {
    for (unsigned i = 0; i < APP_NAS_DISK_COUNT; ++i) {
      auto* panel = landscapePanel(view.screen, 8 + 103 * (i % 3), 26 + 100 * (i / 3),
                            98, 95, LANDSCAPE_CARD, 10);
      view.metrics[i] = {
          panel,
          landscapeText(panel, 4, 13, 90, "", &lv_font_jkbms_12, LANDSCAPE_MUTED, LV_TEXT_ALIGN_CENTER),
          landscapeText(panel, 4, 29, 90, "--", &lv_font_dashboard_metric_20, NAS_GREEN, LV_TEXT_ALIGN_CENTER),
          landscapeText(panel, 4, 69, 90, "", &lv_font_jkbms_12, LANDSCAPE_MUTED, LV_TEXT_ALIGN_CENTER)};
      lv_label_set_long_mode(view.metrics[i].label, LV_LABEL_LONG_DOT);
      lv_label_set_long_mode(view.metrics[i].detail, LV_LABEL_LONG_DOT);
      view.bar[i] = landscapeBar(panel, 9, 57, 80, NAS_GREEN);
    }
  }
  landscapeLoad(view, Page::NAS, 2, 3, "NAS 存储");
  const bool live = nas.valid && nas.connected;
  for (unsigned i = 0; i < APP_NAS_DISK_COUNT; ++i) {
    auto& metric = view.metrics[i];
    if (*nas.disk_name[i] && uiFontSupports(nas.disk_name[i]))
      lv_label_set_text(metric.label, nas.disk_name[i]);
    else lv_label_set_text_fmt(metric.label, "卷 %u", i + 1);
    const bool online = live && nas.disk_online[i];
    const int used = online ? lroundf(constrain(nas.disk_used_percent[i], 0.0f, 100.0f)) : 0;
    const UiColor color = used >= 90 ? NAS_RED : used >= 75 ? NAS_YELLOW : NAS_GREEN;
    lv_bar_set_value(view.bar[i], used, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(view.bar[i], color, LV_PART_INDICATOR);
    lv_obj_set_style_text_color(metric.value, online ? color : LANDSCAPE_MUTED, 0);
    landscapeValue(view, i, online, "%.0f%%", nas.disk_used_percent[i]);
    if (online) {
      char freeBytes[20];
      formatNasCompactBytes(freeBytes, sizeof(freeBytes), nas.disk_available_bytes[i]);
      lv_label_set_text_fmt(metric.detail, "剩余 %s", freeBytes);
    } else lv_label_set_text(metric.detail, "--");
  }
}

void wideShowNas(const NasState& nas, uint32_t revision, uint8_t page) {
  switch (page) {
    case 1: wideNasTrend(nas); break;
    case 2: wideNasDisks(nas); break;
    default: wideNasOverview(nas, revision); break;
  }
}
