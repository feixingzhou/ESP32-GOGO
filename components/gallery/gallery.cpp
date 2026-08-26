#include "gallery.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>

#include "display.h"
#include "esp_log.h"

namespace {
constexpr const char* TAG = "gallery";
constexpr size_t kMaxImages = 48;
constexpr size_t kHeaderSize = 12;
char files[kMaxImages][80];
size_t file_count;
size_t current;
uint32_t interval_ms = 10000;
uint32_t next_at;
bool active;

bool is_r565(const char* name) {
    const char* extension = std::strrchr(name, '.');
    return extension && strcasecmp(extension, ".r565") == 0;
}

void scan() {
    file_count = 0;
    DIR* directory = opendir("/littlefs/images");
    if (!directory) return;
    while (dirent* entry = readdir(directory)) {
        if (entry->d_type == DT_DIR || !is_r565(entry->d_name) || file_count >= kMaxImages) continue;
        if (std::strlen(entry->d_name) > sizeof(files[0]) - sizeof("/littlefs/images/")) continue;
        strlcpy(files[file_count], "/littlefs/images/", sizeof(files[0]));
        strlcat(files[file_count], entry->d_name, sizeof(files[0]));
        ++file_count;
    }
    closedir(directory);
    if (current >= file_count) current = 0;
}

bool render() {
    if (!file_count) return false;
    FILE* file = std::fopen(files[current], "rb");
    if (!file) return false;
    uint8_t header[kHeaderSize];
    if (std::fread(header, 1, sizeof(header), file) != sizeof(header) ||
        std::memcmp(header, "R565", 4) != 0 || header[8] != 1) {
        std::fclose(file);
        return false;
    }
    const uint16_t width = header[4] | header[5] << 8;
    const uint16_t height = header[6] | header[7] << 8;
    if (!width || !height || width > 240 || height > 320) { std::fclose(file); return false; }
    uint16_t row[240];
    const int x = (240 - width) / 2;
    const int y = (320 - height) / 2;
    bool okay = true;
    for (uint16_t line = 0; line < height; ++line) {
        if (std::fread(row, sizeof(uint16_t), width, file) != width ||
            display_draw_rgb565(x, y + line, width, 1, row, true) != ESP_OK) {
            okay = false;
            break;
        }
    }
    std::fclose(file);
    if (!okay) ESP_LOGW(TAG, "invalid image: %s", files[current]);
    return okay;
}
}

esp_err_t gallery_enter(uint16_t seconds) {
    interval_ms = std::clamp<uint16_t>(seconds, 5, 60) * 1000U;
    scan();
    display_pause_ui();
    active = true;
    const esp_err_t clear_result = display_clear();
    if (clear_result != ESP_OK) ESP_LOGW(TAG, "clear display: %s", esp_err_to_name(clear_result));
    render();
    next_at = 0;
    return file_count ? ESP_OK : ESP_ERR_NOT_FOUND;
}

void gallery_exit() {
    active = false;
    display_resume_ui();
}

void gallery_next() {
    if (!active || !file_count) return;
    current = (current + 1) % file_count;
    render();
    next_at = 0;
}

void gallery_rescan() {
    if (!active) return;
    scan();
    render();
    next_at = 0;
}

void gallery_update(uint32_t now_ms) {
    if (!active || file_count < 2) return;
    if (!next_at) next_at = now_ms + interval_ms;
    if (static_cast<int32_t>(now_ms - next_at) >= 0) {
        gallery_next();
        next_at = now_ms + interval_ms;
    }
}
