#include "ui_fwd.h"

lv_obj_t* legacyDivider(lv_obj_t* parent, int x, int y, int width, int height) {
  return iconPart(parent, x, y, width, height, lv_color_hex(0x081A0C), 0);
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

void paintBmsPower(const ChartRaster& raster, const float* history, uint8_t count, bool valid) {
  if (!raster.pixels || !raster.object || raster.width > SCREEN_W) return;
  fillCanvas(raster.pixels, raster.width, raster.height, rgb565(0, 0, 0));
  constexpr int plotLeft = 1;
  const int plotRight = raster.width - 2;
  constexpr int plotTop = 1;
  const int plotBottom = raster.height - 2;
  auto mapY = [=](float power) {
    const float clipped = constrain(power, -1500.0f, 2200.0f);
    return plotTop + static_cast<int>(lroundf(
        (2200.0f - clipped) / 3700.0f * (plotBottom - plotTop)));
  };
  const int zeroY = mapY(0.0f);
  for (int x = plotLeft; x <= plotRight; x += 4) {
    drawLine(raster.pixels, raster.width, raster.height,
             x, zeroY, std::min(x + 1, plotRight), zeroY, rgb565(0, 40, 0));
  }
  if (valid && count) {
    int16_t curve[SCREEN_W];
    std::fill(curve, curve + raster.width, static_cast<int16_t>(-1));
    const uint8_t firstValid = BMS_HISTORY_POINTS - count;
    for (int x = plotLeft; x <= plotRight; ++x) {
      const uint8_t globalIndex = static_cast<uint8_t>(
          (x - plotLeft) * (BMS_HISTORY_POINTS - 1) / (plotRight - plotLeft));
      if (globalIndex >= firstValid) {
        curve[x] = mapY(history[globalIndex - firstValid]);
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
        uint16_t& pixel = raster.pixels[y * raster.width + x];
        pixel = blend565(pixel, shaded, static_cast<uint8_t>(opacity * 255));
      }
      drawSoftLine(raster.pixels, raster.width, raster.height,
                   static_cast<float>(x - 1), static_cast<float>(curve[x - 1]),
                   static_cast<float>(x), static_cast<float>(curve[x]), color);
    }
  }
  lv_obj_invalidate(raster.object);
}


void drawBmsChart(bool valid) {
  paintBmsPower({bmsUi.chart, bmsUi.chartPixels, BMS_CHART_W, BMS_CHART_H},
                bmsUi.history, bmsUi.historyCount, valid);
}

void createBms() {
  if (bmsUi.screen) return;
  bmsUi.screen = createScreen();
  bmsUi.headerStatus = createPageHeader(bmsUi.screen, "JK-BMS",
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
  drawBmsChart(false);
  updateBmsSocBar(false, 0);
}

bool hasRemainingCapacity(const UiBmsData& data) {
  return data.remainingCapacity > 0 && data.remainingCapacity <= 2000000UL &&
         data.soc <= 100;
}

void formatRemainingCapacity(const UiBmsData& data, char* output, size_t size) {
  if (!hasRemainingCapacity(data)) {
    snprintf(output, size, "--.-");
    return;
  }
  const float ampHours = data.remainingCapacity / 1000.0f;
  snprintf(output, size, ampHours >= 100.0f ? "%.0f" : "%.1f", ampHours);
}

bool formatChargeEta(const UiBmsData& data, char* output, size_t size) {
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

void drawCellBattery(const UiBmsData* data) {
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
  cellsUi.count = createPageHeader(cellsUi.screen, "电芯电压",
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
  drawCellBattery(nullptr);
}

void lvglUiShowBmsDetail(const UiBmsData* data, uint32_t bmsRevision) {
  if (!ready) return;
  createBms();
  loadPage(bmsUi.screen, Page::BMS, 1, 4, "电池概览");
  const bool valid = data && data->valid;
  lv_obj_set_style_text_color(bmsUi.statusWifi,
                              wifiStaConnected() ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(bmsUi.statusGps,
                              gpsGetState().valid ? C_WHITE : C_FAINT, 0);
  lv_obj_set_style_text_color(bmsUi.statusBle, valid ? C_WHITE : C_FAINT, 0);
  updateStatusBarIcons(wifiStaConnected(), gpsGetState().valid, valid);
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

void lvglUiShowCells(const UiBmsData* data) {
  if (!ready) return;
  createCells();
  loadPage(cellsUi.screen, Page::CELLS, 2, 4, "电芯电压");
  const bool valid = data && data->valid;
  updateStatusBarIcons(wifiStaConnected(), gpsGetState().valid, valid);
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
