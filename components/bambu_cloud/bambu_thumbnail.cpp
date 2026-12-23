#include "bambu_thumbnail.h"

#include <algorithm>
#include <memory>

#include "bambu_cloud.h"
#include "esp_heap_caps.h"
#include "png.h"

bool bambu_decode_thumbnail(const char* bytes, size_t size, uint16_t* pixels) {
    if (!bytes || !pixels || size < 33 ||
        png_sig_cmp(reinterpret_cast<png_const_bytep>(bytes), 0, 8) != 0) return false;
    const auto* header = reinterpret_cast<const uint8_t*>(bytes);
    // PNG dimensions occupy the first eight bytes of the IHDR data.
    const uint32_t header_width = png_get_uint_32(header + 16);
    const uint32_t header_height = png_get_uint_32(header + 20);
    if (!header_width || !header_height || header_width > 1024 || header_height > 1024)
        return false;
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, bytes, size)) return false;
    if (image.width != header_width || image.height != header_height) {
        png_image_free(&image);
        return false;
    }
    image.format = PNG_FORMAT_RGBA;
    const int width = image.width;
    const int height = image.height;
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> rgba(
        static_cast<uint8_t*>(heap_caps_malloc(PNG_IMAGE_SIZE(image), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    const bool decoded = rgba &&
        png_image_finish_read(&image, nullptr, rgba.get(), 0, nullptr);
    png_image_free(&image);
    if (!decoded) return false;

    int left = width, right = -1, top = height, bottom = -1;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (rgba.get()[(y * width + x) * 4 + 3] < 16) continue;
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
    }
    if (right < left) return false;
    const int object_width = right - left + 1;
    const int object_height = bottom - top + 1;
    constexpr int side = BAMBU_THUMBNAIL_SIZE;
    constexpr int bg = 5;
    constexpr uint16_t bg565 = ((bg >> 3) << 11) | ((bg >> 2) << 5) | (bg >> 3);
    const int longest = std::max(object_width, object_height);
    const int draw_width = std::max(1, object_width * (side - 6) / longest);
    const int draw_height = std::max(1, object_height * (side - 6) / longest);
    const int x0 = (side - draw_width) / 2;
    const int y0 = (side - draw_height) / 2;
    std::fill_n(pixels, side * side, bg565);
    for (int y = 0; y < draw_height; ++y) {
        const int source_y = top + (2 * y + 1) * object_height / (2 * draw_height);
        for (int x = 0; x < draw_width; ++x) {
            const int source_x = left + (2 * x + 1) * object_width / (2 * draw_width);
            const auto* p = rgba.get() + (source_y * width + source_x) * 4;
            const unsigned alpha = p[3];
            const unsigned r = (p[0] * alpha + bg * (255 - alpha) + 127) / 255;
            const unsigned g = (p[1] * alpha + bg * (255 - alpha) + 127) / 255;
            const unsigned b = (p[2] * alpha + bg * (255 - alpha) + 127) / 255;
            pixels[(y + y0) * side + x + x0] = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        }
    }
    return true;
}
