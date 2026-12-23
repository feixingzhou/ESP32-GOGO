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
uint16_t* landscape_pixels;

int last_width;
int last_height;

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

bool render_landscape(int width, int height, int dst_width, int dst_height) {
    if (!landscape_pixels) {
        landscape_pixels = static_cast<uint16_t*>(heap_caps_malloc(
            size_t(dst_width) * dst_height * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!landscape_pixels) return false;

    const int crop_width = std::max(1, std::min(width, height * dst_width / dst_height));
    const int crop_height = std::max(1, std::min(height, width * dst_height / dst_width));
    const int left = (width - crop_width) / 2;
    const int top = (height - crop_height) / 2;
    for (int y = 0; y < dst_height; ++y) {
        const auto* src = image_pixels + (top + y * crop_height / dst_height) * width + left;
        auto* dst = landscape_pixels + y * dst_width;
        for (int x = 0; x < dst_width; ++x) {
            const uint16_t pixel = src[x * crop_width / dst_width];
            dst[x] = static_cast<uint16_t>((pixel << 8) | (pixel >> 8));
        }
    }
    if (display_draw_rgb565(0, 0, dst_width, dst_height, landscape_pixels, false) != ESP_OK)
        return false;
    last_width = dst_width;
    last_height = dst_height;
    return true;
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
    bool okay = std::fread(image_pixels, sizeof(uint16_t), pixel_count, file) == pixel_count;
    const int screen_width = display_width();
    const int screen_height = display_height();
    if (okay && screen_width > screen_height) {
        std::fclose(file);
        return render_landscape(width, height, screen_width, screen_height);
    }
    int fitted_width = width;
    int fitted_height = height;
    if (fitted_width > screen_width || fitted_height > screen_height) {
        if (width * screen_height > height * screen_width) {
            fitted_width = screen_width;
            fitted_height = std::max(1, height * screen_width / width);
        } else {
            fitted_height = screen_height;
            fitted_width = std::max(1, width * screen_height / height);
        }
    }
    if (okay && (fitted_width != width || fitted_height != height)) {
        // Downsampling reads from the same or a later offset, so it is safe
        // to compact the image in place from top left to bottom right.
        for (int y = 0; y < fitted_height; ++y) {
            const uint16_t* row = image_pixels + (y * height / fitted_height) * width;
            for (int x = 0; x < fitted_width; ++x)
                image_pixels[y * fitted_width + x] = row[x * width / fitted_width];
        }
    }
    if (okay && (last_width != fitted_width || last_height != fitted_height)) {
        okay = display_clear() == ESP_OK;
    }
    if (okay) {
        const size_t fitted_count = static_cast<size_t>(fitted_width) * fitted_height;
        for (size_t index = 0; index < fitted_count; ++index) {
            const uint16_t value = image_pixels[index];
            image_pixels[index] = static_cast<uint16_t>((value << 8) | (value >> 8));
        }
        okay = display_draw_rgb565((screen_width - fitted_width) / 2,
                                   (screen_height - fitted_height) / 2,
                                   fitted_width, fitted_height, image_pixels, false) == ESP_OK;
        if (okay) {
            last_width = fitted_width;
            last_height = fitted_height;
        }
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
    last_width = last_height = 0;
    render();
    next_at = 0;
    return ESP_OK;
}

void gallery_exit() {
    active = false;
    heap_caps_free(files);
    files = nullptr;
    file_count = 0;
    // Release the 150 KB PSRAM canvas so other modules can
    // reuse it; the next gallery session allocates it lazily again.
    heap_caps_free(landscape_pixels);
    landscape_pixels = nullptr;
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

void gallery_relayout() {
    if (!active) return;
    last_width = last_height = 0;
    render();
}

void gallery_rescan() {
    last_width = last_height = 0;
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
