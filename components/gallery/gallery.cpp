#include "gallery.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>

#include "display.h"
#include "app_storage.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

namespace {
constexpr const char* TAG = "gallery";
constexpr size_t kMaxImages = 48;
constexpr size_t kHeaderSize = 12;
using ImagePath = char[160];
ImagePath* files;
size_t file_count;
size_t current;
uint32_t interval_ms = 10000;
uint32_t next_at;
bool active;
// Gallery images are at most 240x320 RGB565. Keep one reusable PSRAM canvas
// so an image is submitted as one SPI bitmap instead of 320 row transfers.
uint16_t* image_pixels;

bool is_r565(const char* name) {
    const char* extension = std::strrchr(name, '.');
    return extension && strcasecmp(extension, ".r565") == 0;
}

void scan() {
    file_count = 0;
    char directory_path[96];
    std::snprintf(directory_path, sizeof(directory_path), "%s/images",
                  app_storage_mount_path());
    const size_t prefix_length = std::strlen(directory_path) + 1;  // + '/'
    DIR* directory = opendir(directory_path);
    if (!directory) return;
    while (dirent* entry = readdir(directory)) {
        if (entry->d_type == DT_DIR || !is_r565(entry->d_name) || file_count >= kMaxImages) continue;
        if (prefix_length + std::strlen(entry->d_name) >= sizeof(files[0])) continue;
        std::snprintf(files[file_count], sizeof(files[0]), "%s/%s",
                      directory_path, entry->d_name);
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
    const size_t pixel_count = static_cast<size_t>(width) * height;
    if (!image_pixels) {
        image_pixels = static_cast<uint16_t*>(heap_caps_malloc(
            240 * 320 * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!image_pixels) { std::fclose(file); return false; }
    const int x = (240 - width) / 2;
    const int y = (320 - height) / 2;
    const bool read_ok = std::fread(image_pixels, sizeof(uint16_t), pixel_count, file) == pixel_count;
    bool okay = read_ok;
    if (okay) {
        for (size_t index = 0; index < pixel_count; ++index) {
            const uint16_t value = image_pixels[index];
            image_pixels[index] = static_cast<uint16_t>((value << 8) | (value >> 8));
        }
        okay = display_draw_rgb565(x, y, width, height, image_pixels, false) == ESP_OK;
    }
    std::fclose(file);
    if (!okay) ESP_LOGW(TAG, "invalid image: %s", files[current]);
    return okay;
}
}

esp_err_t gallery_enter(uint16_t seconds) {
    if (!files) {
        files = static_cast<ImagePath*>(heap_caps_calloc(
            kMaxImages, sizeof(ImagePath), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!files) return ESP_ERR_NO_MEM;
    }
    interval_ms = std::clamp<uint16_t>(seconds, 5, 60) * 1000U;
    scan();
    // Do not pause LVGL until there is something for the gallery to show.
    // The caller does not enter the gallery module when this returns an error.
    if (!file_count) {
        heap_caps_free(files);
        files = nullptr;
        return ESP_ERR_NOT_FOUND;
    }
    display_pause_ui();
    active = true;
    const esp_err_t clear_result = display_clear();
    if (clear_result != ESP_OK) ESP_LOGW(TAG, "clear display: %s", esp_err_to_name(clear_result));
    render();
    next_at = 0;
    return ESP_OK;
}

void gallery_exit() {
    active = false;
    heap_caps_free(files);
    files = nullptr;
    file_count = 0;
    // Release the 150 KB PSRAM canvas so the camera and other modules can
    // reuse it; the next gallery session allocates it lazily again.
    heap_caps_free(image_pixels);
    image_pixels = nullptr;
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
