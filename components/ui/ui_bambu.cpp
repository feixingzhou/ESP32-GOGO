// The printer uses its own layout at each orientation and shares the top status bar.
struct BambuView {
  lv_obj_t* screen = nullptr;
  lv_obj_t* name = nullptr;
  lv_obj_t* status = nullptr;
  lv_obj_t* job = nullptr;
  lv_obj_t* thumbnail = nullptr;
  lv_obj_t* progress = nullptr;
  lv_obj_t* percentUnit = nullptr;
  lv_obj_t* progressBar = nullptr;
  lv_obj_t* remainingCaption = nullptr;
  lv_obj_t* remaining = nullptr;
  lv_obj_t* eta = nullptr;
  lv_obj_t* feed = nullptr;
  lv_obj_t* feedColor = nullptr;
  lv_obj_t* metric[4]{};
  lv_obj_t* target[2]{};
  lv_obj_t* trayCard[4]{};
  lv_obj_t* tray[4]{};
  lv_obj_t* trayPercent[4]{};
  lv_obj_t* swatch[4]{};
  lv_obj_t* warnings = nullptr;
  lv_obj_t* warningCodes = nullptr;
  uint32_t thumbnailRevision = 0;
};
BambuView bambuViews[2][2];
uint16_t* bambuThumbnailPixels = nullptr;
uint32_t bambuThumbnailRevision = 0;

const char* bambuStage(int stage) {
  switch (stage) {
    case 1: case 40: return "热床调平";
    case 2: return "热床预热";
    case 3: return "振动校准";
    case 4: return "正在换料";
    case 7: return "喷嘴加热";
    case 8: case 19: return "流量校准";
    case 13: return "正在归零";
    case 14: return "清洁喷嘴";
    case 22: return "正在退料";
    case 24: return "正在进料";
    case 25: case 31: return "电机校准";
    case 50: return "热床降温";
    default: return nullptr;
  }
}

bool bambuPhase(const BambuState& state, const char* phase) {
  return std::strcmp(state.phase, phase) == 0;
}

struct BambuStatus {
  const char* text;
  UiColor background;
};

BambuStatus bambuStatus(const BambuState& state) {
  constexpr UiColor gray{0x464D56}, blue{0x145A94}, green{0x147847};
  constexpr UiColor amber{0xA65010}, red{0xA72731}, teal{0x126B73};
  switch (state.connection) {
    case BambuConnection::UNCONFIGURED: return {"请在网页配置", gray};
    case BambuConnection::WIFI: return {"等待联网校时", blue};
    case BambuConnection::CONNECTING: return {"正在连接云端", blue};
    case BambuConnection::WAITING: return {"等待打印机数据", blue};
    case BambuConnection::OFFLINE: return {"打印机离线", gray};
    case BambuConnection::AUTH_ERROR: return {"登录失效", red};
    case BambuConnection::LIVE: break;
  }

  const bool printing = bambuPhase(state, "RUNNING");
  BambuStatus status{"已连接", blue};
  if (printing || bambuPhase(state, "PREPARE")) {
    const char* stage = bambuStage(state.stage);
    status = printing ? BambuStatus{stage ? stage : "打印中", green}
                      : BambuStatus{stage ? stage : "准备中", amber};
  } else if (bambuPhase(state, "PAUSE")) {
    status = {"已暂停", amber};
  } else if (bambuPhase(state, "FINISH")) {
    status = {"已完成", teal};
  } else if (bambuPhase(state, "FAILED")) {
    status = {"打印失败", red};
  } else if (bambuPhase(state, "SLICING")) {
    status = {"切片中", blue};
  } else if (bambuPhase(state, "IDLE")) {
    status = {"待机", gray};
  }
  if (state.print_error || state.hms_count) status.background = red;
  return status;
}

lv_obj_t* bambuLabel(lv_obj_t* parent, int x, int y, int width, const lv_font_t* font,
                     UiColor color, const char* text, lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
  auto* label = createLabel(parent, font, color, x, y, width, align);
  lv_label_set_text(label, text);
  return label;
}

void bambuDisplayName(lv_obj_t* label, const char* text, const char* fallback) {
  const auto* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
  constexpr char omission[] = "...";
  char output[96]{};
  size_t used = 0;
  bool omitted = false;
  bool hasVisibleText = false;
  while (*text) {
    const char* first = text;
    const uint32_t glyph = nextUtf8Codepoint(text);
    const size_t length = text - first;
    lv_font_glyph_dsc_t descriptor{};
    if (glyph < 32 || (glyph == '?' && *first != '?') ||
        !lv_font_get_glyph_dsc(font, &descriptor, glyph, 0) || descriptor.is_placeholder) {
      omitted = true;
      continue;
    }
    const size_t gap = omitted ? sizeof(omission) - 1 : 0;
    if (used + gap + length >= sizeof(output)) break;
    std::memcpy(output + used, omission, gap);
    used += gap;
    std::memcpy(output + used, first, length);
    used += length;
    hasVisibleText |= glyph != ' ';
    omitted = false;
  }
  if (omitted && used + sizeof(omission) <= sizeof(output))
    std::memcpy(output + used, omission, sizeof(omission));
  lv_label_set_text(label, hasVisibleText ? output : fallback);
}

void createBambuFeed(BambuView& view, lv_obj_t* parent, int x, int y, int width) {
  view.feedColor = iconPart(parent, x, y + 3, 8, 8, C_FAINT, 2);
  view.feed = bambuLabel(parent, x + 13, y, width - 13, &lv_font_jkbms_12, C_DIM, "");
  lv_label_set_long_mode(view.feed, LV_LABEL_LONG_DOT);
}

void createBambuOverview(BambuView& view, bool landscape, int w, lv_obj_t* hero) {
  view.thumbnail = lv_canvas_create(hero);
  lv_obj_set_pos(view.thumbnail, 8, landscape ? 29 : 45);
  lv_obj_add_flag(view.thumbnail, LV_OBJ_FLAG_HIDDEN);
  view.job = bambuLabel(hero, 9, 27, w - 20, &lv_font_jkbms_12, C_WHITE, "");
  lv_label_set_long_mode(view.job, LV_LABEL_LONG_DOT);
  view.progress = bambuLabel(hero, 8, 43, LV_SIZE_CONTENT, &lv_font_manrope_48, C_WHITE, "--");
  view.percentUnit = bambuLabel(hero, 0, 0, LV_SIZE_CONTENT, &lv_font_manrope_20, C_DIM, "%");
  view.remainingCaption = bambuLabel(hero, w - 100, 42, 89, &lv_font_jkbms_12, C_DIM,
                                    "剩余时间", LV_TEXT_ALIGN_RIGHT);
  view.remaining = bambuLabel(hero, w - 100, 57, 89, &lv_font_manrope_20, C_GREEN,
                              "--", LV_TEXT_ALIGN_RIGHT);
  view.eta = bambuLabel(hero, w - 122, 81, 111, &lv_font_jkbms_12, C_DIM, "",
                        LV_TEXT_ALIGN_RIGHT);
  view.progressBar = lv_bar_create(hero);
  lv_obj_set_pos(view.progressBar, 9, 96);
  lv_obj_set_size(view.progressBar, w - 20, 5);
  lv_bar_set_range(view.progressBar, 0, 100);
  lv_obj_set_style_bg_color(view.progressBar, C_CARD_ALT, LV_PART_MAIN);
  lv_obj_set_style_bg_color(view.progressBar, C_GREEN, LV_PART_INDICATOR);

  constexpr const char* captions[]{"喷嘴温度", "热床温度", "打印层数", "模型风扇"};
  constexpr UiColor colors[]{C_ORANGE, C_YELLOW, C_BLUE, C_GREEN};
  const int cols = landscape ? 4 : 2;
  const int gap = 5;
  const int cardHeight = landscape ? 61 : 58;
  for (int i = 0; i < 4; ++i) {
    const int col = i % cols;
    const int left = col * (w + gap) / cols;
    const int width = (col + 1) * (w + gap) / cols - left - gap;
    auto* card = createPanel(view.screen, 8 + left, (landscape ? 150 : 165) +
                             i / cols * (cardHeight + gap),
                             width, cardHeight, 8);
    bambuLabel(card, 6, 6, width - 14, &lv_font_jkbms_12, C_DIM, captions[i]);
    view.metric[i] = bambuLabel(card, 6, i < 2 ? 21 : 24, width - 13,
                               i == 2 ? &lv_font_montserrat_16 : &lv_font_dashboard_metric_20,
                               colors[i], "--");
    if (i < 2)
      view.target[i] = bambuLabel(card, 6, 41, width - 13, &lv_font_jkbms_12, C_DIM, "");
  }
  auto* feed = createPanel(view.screen, 8, landscape ? 215 : 290, w, 20, 7);
  const int swatchesX = w - 81;
  createBambuFeed(view, feed, 8, 2, w - 93);
  for (int i = 0; i < 4; ++i)
    view.swatch[i] = iconPart(feed, swatchesX + i * 18, 4, 14, 10,
                              C_FAINT, 3);
}

void createBambuDetail(BambuView& view, bool landscape, int w, lv_obj_t* hero) {
  createBambuFeed(view, hero, 9, 28, w - 20);
  const int cols = landscape ? 4 : 2;
  const int gap = 5;
  const int top = 76;
  const int cardHeight = 64;
  for (int i = 0; i < 4; ++i) {
    const int col = i % cols;
    const int left = col * (w + gap) / cols;
    const int width = (col + 1) * (w + gap) / cols - left - gap;
    auto* card = createPanel(view.screen, 8 + left, top + (i / cols) * (cardHeight + gap),
                             width, cardHeight, 8);
    view.trayCard[i] = card;
    view.swatch[i] = iconPart(card, 6, 8, 12, 12, C_FAINT, 3);
    auto* title = bambuLabel(card, 24, 7, width - 28, &lv_font_jkbms_12, C_DIM, "");
    setLabelPrintf(title, "料槽 %d", i + 1);
    view.tray[i] = bambuLabel(card, 6, 26, width - 12, &lv_font_jkbms_16, C_WHITE,
                             "--", LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(view.tray[i], LV_LABEL_LONG_DOT);
    view.trayPercent[i] = bambuLabel(card, 6, 47, width - 12, &lv_font_jkbms_12,
                                    C_DIM, "", LV_TEXT_ALIGN_CENTER);
  }
  const int detailY = landscape ? 146 : 211;
  auto* report = createPanel(view.screen, 8, detailY, w, display_height() - detailY - 7, 8);
  const int colWidth = (w - 19) / 2;
  bambuLabel(report, 9, 5, colWidth, &lv_font_jkbms_12, C_DIM, "速度档位");
  bambuLabel(report, 9 + colWidth, 5, colWidth, &lv_font_jkbms_12, C_DIM, "打印机信号",
             LV_TEXT_ALIGN_RIGHT);
  view.metric[0] = bambuLabel(report, 9, 21, colWidth, &lv_font_jkbms_16, C_BLUE, "--");
  view.metric[1] = bambuLabel(report, 9 + colWidth, 21, colWidth, &lv_font_jkbms_16,
                              C_GREEN, "--", LV_TEXT_ALIGN_RIGHT);
  view.warnings = bambuLabel(report, 9, landscape ? 43 : 48, w - 20, &lv_font_jkbms_12,
                             C_DIM, "");
  view.warningCodes = bambuLabel(report, 9, landscape ? 60 : 71, w - 20,
                                 &lv_font_jkbms_12, C_RED, "");
  lv_label_set_long_mode(view.warningCodes, LV_LABEL_LONG_DOT);
}

void createBambuView(BambuView& view, bool detail, bool landscape) {
  if (view.screen) return;
  view.screen = createScreen();
  const int w = display_width() - 16;
  auto* hero = createPanel(view.screen, 8, 24, w, detail ? 47 : landscape ? 120 : 136, 9);
  view.name = bambuLabel(hero, 9, 7, w - 124, &lv_font_jkbms_16, C_WHITE, "拓竹 A1");
  lv_label_set_long_mode(view.name, LV_LABEL_LONG_DOT);
  view.status = bambuLabel(hero, 0, 0, LV_SIZE_CONTENT, &lv_font_jkbms_12, UiColor{0xFFFFFF},
                           "", LV_TEXT_ALIGN_CENTER);
  lv_obj_set_style_pad_hor(view.status, 7, 0);
  lv_obj_set_style_pad_ver(view.status, 3, 0);
  lv_obj_set_style_radius(view.status, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(view.status, LV_OPA_COVER, 0);
  lv_obj_align(view.status, LV_ALIGN_TOP_RIGHT, -10, 5);
  if (detail) createBambuDetail(view, landscape, w, hero);
  else createBambuOverview(view, landscape, w, hero);
}

void renderBambuFeed(BambuView& view, const BambuState& state, bool live) {
  const int slot = state.active_tray;
  const bool usingAms = live && state.has_ams && slot >= 0 && slot < 4;
  const bool external = live && slot == 254;
  const char* material = usingAms ? state.material[slot] : external ? state.external_material : "";
  char feed[50]{};
  if (usingAms) std::snprintf(feed, sizeof(feed), "AMS Lite %d  %s", slot + 1, material);
  else if (external) std::snprintf(feed, sizeof(feed), "外置料盘  %s", material);
  else std::snprintf(feed, sizeof(feed), "%s", !live ? "等待耗材数据" :
                     state.has_ams ? "AMS Lite" : "未检测到 AMS Lite");
  bambuDisplayName(view.feed, feed, "");
  lv_obj_set_style_bg_color(view.feedColor, material[0] ?
      lv_color_hex(usingAms ? state.color[slot] : state.external_color) : lv_color_t(C_FAINT), 0);
}

void renderBambuSlots(BambuView& view, const BambuState& state, bool live, bool detail) {
  for (int i = 0; i < 4; ++i) {
    const bool loaded = live && state.has_ams && state.material[i][0];
    const bool active = live && state.has_ams && state.active_tray == i;
    lv_obj_set_style_bg_color(view.swatch[i], loaded ? lv_color_hex(state.color[i]) :
                              lv_color_t(C_CARD_ALT), 0);
    lv_obj_set_style_border_width(view.swatch[i], active ? 2 : 1, 0);
    lv_obj_set_style_border_color(view.swatch[i], active ? C_GREEN : C_FAINT, 0);
    if (detail) {
      bambuDisplayName(view.tray[i], loaded ? state.material[i] : "",
                       loaded ? "耗材" : live && state.has_ams ? "空槽" : "--");
      if (loaded && state.tray_remaining[i] >= 0)
        setLabelPrintf(view.trayPercent[i], "余量 %d%%", state.tray_remaining[i]);
      else lv_label_set_text(view.trayPercent[i], "");
      lv_obj_set_style_border_color(view.trayCard[i], active ? C_GREEN : C_FAINT, 0);
    }
  }
}

void renderBambuTiming(BambuView& view, const BambuState& state, bool active) {
  if (!active || state.minutes < 0) {
    lv_label_set_text(view.remaining, "--");
    lv_label_set_text(view.eta, "");
    return;
  }
  setLabelPrintf(view.remaining, "%d:%02d", state.minutes / 60, state.minutes % 60);
  lv_label_set_text(view.eta, "");
  if (bambuPhase(state, "PAUSE") || !state.completion_time) return;
  const time_t finish = static_cast<time_t>(state.completion_time);
  if (finish < std::time(nullptr)) return;
  std::tm local{};
  if (localtime_r(&finish, &local))
    setLabelPrintf(view.eta, "预计完成 %02d:%02d", local.tm_hour, local.tm_min);
}

bool renderBambuThumbnail(BambuView& view, uint32_t revision) {
  constexpr size_t pixels = BAMBU_THUMBNAIL_SIZE * BAMBU_THUMBNAIL_SIZE;
  if (revision && !bambuThumbnailPixels)
    bambuThumbnailPixels = allocCanvasPixels(BAMBU_THUMBNAIL_SIZE, BAMBU_THUMBNAIL_SIZE,
                                             "Bambu thumbnail");
  bool ready = revision && bambuThumbnailPixels;
  if (ready && revision != bambuThumbnailRevision) {
    ready = bambu_cloud_copy_thumbnail(revision, bambuThumbnailPixels, pixels);
    if (ready) bambuThumbnailRevision = revision;
  }
  if (ready && view.thumbnailRevision != revision) {
    lv_canvas_set_buffer(view.thumbnail, bambuThumbnailPixels, BAMBU_THUMBNAIL_SIZE,
                         BAMBU_THUMBNAIL_SIZE, LV_COLOR_FORMAT_RGB565);
    lv_obj_invalidate(view.thumbnail);
    view.thumbnailRevision = revision;
  }
  if (ready) lv_obj_clear_flag(view.thumbnail, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(view.thumbnail, LV_OBJ_FLAG_HIDDEN);
  return ready;
}

void renderBambuOverview(BambuView& view, const BambuState& state, bool live) {
  const bool hasJob = live && !bambuPhase(state, "IDLE");
  const bool active = hasJob && !bambuPhase(state, "FAILED") && !bambuPhase(state, "FINISH");
  const bool landscape = display_width() > display_height();
  const bool preview = renderBambuThumbnail(view, hasJob ? state.thumbnail_revision : 0);
  const int w = display_width() - 16;
  const bool stacked = preview && !landscape;
  const int left = preview ? 102 : 8;
  lv_obj_set_x(view.job, landscape ? left : 8);
  lv_obj_set_width(view.job, w - (landscape ? left : 8) - 11);
  bambuDisplayName(view.job, hasJob ? state.job : "", live ? "打印任务" : "等待打印任务");
  lv_obj_set_pos(view.progress, left, stacked ? 39 : 43);
  if (hasJob && state.percent >= 0) setLabelPrintf(view.progress, "%d", state.percent);
  else lv_label_set_text(view.progress, "--");
  lv_point_t progressSize{};
  lv_text_get_size(&progressSize, lv_label_get_text(view.progress), &lv_font_manrope_48,
                   0, 0, w - left, LV_TEXT_FLAG_NONE);
  lv_obj_set_pos(view.percentUnit, left + progressSize.x + 1, stacked ? 60 : 66);
  lv_obj_set_y(view.remainingCaption, stacked ? 84 : 43);
  lv_obj_set_y(view.remaining, stacked ? 97 : 57);
  lv_obj_set_y(view.eta, stacked ? 113 : 82);
  lv_obj_set_pos(view.progressBar, left, landscape ? 104 : stacked ? 128 : 115);
  lv_obj_set_size(view.progressBar, w - left - 11, stacked ? 3 : 5);
  lv_bar_set_value(view.progressBar, hasJob && state.percent >= 0 ? state.percent : 0, LV_ANIM_OFF);
  renderBambuTiming(view, state, active);
  const float temp[]{state.nozzle, state.bed};
  const float target[]{state.nozzle_target, state.bed_target};
  for (int i = 0; i < 2; ++i) {
    if (live && temp[i] >= 0) setLabelPrintf(view.metric[i], "%.0f°", temp[i]);
    else lv_label_set_text(view.metric[i], "--");
    if (live && target[i] >= 0) setLabelPrintf(view.target[i], "目标 %.0f°", target[i]);
    else lv_label_set_text(view.target[i], "目标 --");
  }
  if (hasJob && state.layer >= 0 && state.layers > 0)
    setLabelPrintf(view.metric[2], "%d/%d", state.layer, state.layers);
  else lv_label_set_text(view.metric[2], "--");
  if (live && state.fan >= 0) setLabelPrintf(view.metric[3], "%d%%", state.fan);
  else lv_label_set_text(view.metric[3], "--");
}

void renderBambuDetail(BambuView& view, const BambuState& state, bool live) {
  constexpr const char* speed[]{"--", "静音", "标准", "运动", "狂暴"};
  lv_label_set_text(view.metric[0], live && state.speed_level >= 1 && state.speed_level <= 4 ?
                    speed[state.speed_level] : "--");
  if (live && state.wifi_dbm < 0) setLabelPrintf(view.metric[1], "%d dBm", state.wifi_dbm);
  else lv_label_set_text(view.metric[1], "--");
  const int warnings = state.hms_count + (state.print_error != 0);
  if (live && warnings) setLabelPrintf(view.warnings, "告警 %d 项", warnings);
  else lv_label_set_text(view.warnings, live ? "无告警" : "等待告警数据");
  lv_label_set_text(view.warningCodes, "");
  if (!live) return;
  if (state.print_error && state.hms_code)
    setLabelPrintf(view.warningCodes, "打印 %08lX  HMS %08lX",
                   static_cast<unsigned long>(state.print_error),
                   static_cast<unsigned long>(state.hms_code));
  else if (state.print_error || state.hms_code)
    setLabelPrintf(view.warningCodes, "%s %08lX", state.print_error ? "打印" : "HMS",
                   static_cast<unsigned long>(state.print_error ? state.print_error : state.hms_code));
}

void showBambu(uint8_t panel) {
  const bool detail = panel != 0;
  const bool landscape = display_width() > display_height();
  auto& view = bambuViews[landscape][detail];
  createBambuView(view, detail, landscape);
  loadPage(view.screen, detail ? Page::BAMBU_DETAIL : Page::BAMBU, 0, 0,
           detail ? "耗材与告警" : "拓竹打印机");
  const auto state = bambu_cloud_state();
  const bool live = state.connection == BambuConnection::LIVE;
  const auto status = bambuStatus(state);
  lv_label_set_text(view.status, status.text);
  lv_obj_set_style_bg_color(view.status, status.background, 0);
  bambuDisplayName(view.name, state.printer, "拓竹 A1");
  renderBambuFeed(view, state, live);
  renderBambuSlots(view, state, live, detail);
  if (detail) renderBambuDetail(view, state, live);
  else renderBambuOverview(view, state, live);
}

