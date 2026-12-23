#include "camera_app.h"

#include <algorithm>
#include <cinttypes>

#include "display.h"
#include "board_config.h"
#include "driver/gpio.h"
#include "esp_camera.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "jpeg_decoder.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace {
constexpr const char* TAG = "camera";

// Parallel DVP camera wiring used by the installed camera module. These pins
// are deliberately kept separate from the LCD, GPS and button mappings.
constexpr size_t kSensorPreviewWidth = 320;
constexpr size_t kSensorPreviewHeight = 240;
constexpr size_t kPreviewBufferBytes =
    kSensorPreviewWidth * kSensorPreviewHeight * sizeof(uint16_t);
constexpr size_t kJpegWorkingBufferBytes = 4096;
constexpr uint32_t kSensorPowerSettleMs = 1000;
constexpr uint32_t kSensorWarmupMs = 1000;
constexpr uint32_t kSensorRestartDelayMs = 250;
constexpr uint32_t kPreviewStatsIntervalMs = 5000;
constexpr uint32_t kPreviewFrameIntervalMs = 50;
constexpr uint32_t kCameraXclkHz = 20000000;

struct CameraRuntime {
    Settings settings;
    SemaphoreHandle_t settings_mutex = nullptr;
    TaskHandle_t task = nullptr;
    SemaphoreHandle_t stopped = nullptr;
    volatile bool running = false;
    bool initialized = false;
    uint16_t* decoded_pixels = nullptr;
    uint16_t* display_pixels = nullptr;
    uint8_t* jpeg_working_buffer = nullptr;
};

CameraRuntime runtime;

Settings camera_settings_copy() {
    Settings copy;
    xSemaphoreTake(runtime.settings_mutex, portMAX_DELAY);
    copy = runtime.settings;
    xSemaphoreGive(runtime.settings_mutex);
    return copy;
}

void camera_settings_store(const Settings& settings) {
    xSemaphoreTake(runtime.settings_mutex, portMAX_DELAY);
    runtime.settings = settings;
    xSemaphoreGive(runtime.settings_mutex);
}

framesize_t configured_frame_size(const Settings& settings) {
    return settings.camera_resolution == 1 ? FRAMESIZE_QQVGA : FRAMESIZE_QVGA;
}

esp_err_t set_camera_power(bool enabled) {
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << BOARD_CAMERA_POWER,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&config), TAG, "configure power");
    return gpio_set_level(BOARD_CAMERA_POWER, enabled ? 1 : 0);
}

esp_err_t initialize_sensor(const Settings& settings) {
    ESP_RETURN_ON_ERROR(set_camera_power(true), TAG, "power camera");
    vTaskDelay(pdMS_TO_TICKS(kSensorPowerSettleMs));
    const framesize_t requested_frame_size = configured_frame_size(settings);
    camera_config_t config = {};
    config.ledc_channel = LEDC_CHANNEL_1;
    config.ledc_timer = LEDC_TIMER_1;
    config.pin_d0 = BOARD_CAMERA_D0;
    config.pin_d1 = BOARD_CAMERA_D1;
    config.pin_d2 = BOARD_CAMERA_D2;
    config.pin_d3 = BOARD_CAMERA_D3;
    config.pin_d4 = BOARD_CAMERA_D4;
    config.pin_d5 = BOARD_CAMERA_D5;
    config.pin_d6 = BOARD_CAMERA_D6;
    config.pin_d7 = BOARD_CAMERA_D7;
    config.pin_xclk = BOARD_CAMERA_XCLK;
    config.pin_pclk = BOARD_CAMERA_PCLK;
    config.pin_vsync = BOARD_CAMERA_VSYNC;
    config.pin_href = BOARD_CAMERA_HREF;
    config.pin_sccb_sda = BOARD_CAMERA_SIOD;
    config.pin_sccb_scl = BOARD_CAMERA_SIOC;
    config.pin_pwdn = BOARD_CAMERA_PWDN;
    config.pin_reset = BOARD_CAMERA_RESET;
    // OV5640's normal ESP32-S3 operating point. At 5 MHz the sensor produced
    // only a 2.5 MHz PCLK and frequently ended frames without a visible JPEG
    // EOI before the driver's four-second timeout.
    config.xclk_freq_hz = kCameraXclkHz;
    // JPEG keeps the camera capture buffer compact. The frame is decoded into
    // the dedicated PSRAM preview buffer immediately before it is drawn.
    config.pixel_format = PIXFORMAT_JPEG;
    config.frame_size = requested_frame_size;
    // Lower values mean higher JPEG quality. QVGA still fits comfortably in
    // the dedicated 128 KB PSRAM frame slots at this setting.
    config.jpeg_quality = 10;
    config.fb_count = 2;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.grab_mode = CAMERA_GRAB_LATEST;

    const esp_err_t init_result = esp_camera_init(&config);
    if (init_result != ESP_OK) {
        set_camera_power(false);
        return init_result;
    }
    sensor_t* sensor = esp_camera_sensor_get();
    if (sensor) {
        sensor->set_hmirror(sensor, settings.camera_mirror ? 1 : 0);
        sensor->set_vflip(sensor, settings.camera_flip ? 1 : 0);
    }
    // OV5640 powers and starts its image pipeline slowly. The reference
    // firmware waits several seconds before its first capture; use a shorter
    // but still deliberate warm-up before the preview task reads a frame.
    vTaskDelay(pdMS_TO_TICKS(kSensorWarmupMs));
    runtime.initialized = true;
    return ESP_OK;
}

esp_err_t allocate_preview_buffers() {
    // Cache-line alignment lets both the LCD SPI DMA path and the rotation
    // loop operate on PSRAM without internal bounce buffers.
    runtime.decoded_pixels = static_cast<uint16_t*>(heap_caps_aligned_alloc(
        64, kPreviewBufferBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    runtime.display_pixels = static_cast<uint16_t*>(heap_caps_aligned_alloc(
        64, kPreviewBufferBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    runtime.jpeg_working_buffer = static_cast<uint8_t*>(heap_caps_malloc(
        kJpegWorkingBufferBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (runtime.decoded_pixels && runtime.display_pixels &&
        runtime.jpeg_working_buffer) return ESP_OK;

    heap_caps_free(runtime.decoded_pixels);
    heap_caps_free(runtime.display_pixels);
    heap_caps_free(runtime.jpeg_working_buffer);
    runtime.decoded_pixels = nullptr;
    runtime.display_pixels = nullptr;
    runtime.jpeg_working_buffer = nullptr;
    return ESP_ERR_NO_MEM;
}

void free_preview_buffers() {
    heap_caps_free(runtime.decoded_pixels);
    heap_caps_free(runtime.display_pixels);
    heap_caps_free(runtime.jpeg_working_buffer);
    runtime.decoded_pixels = nullptr;
    runtime.display_pixels = nullptr;
    runtime.jpeg_working_buffer = nullptr;
}

void rotate_ccw_and_swap_rgb565(const uint16_t* source, uint16_t* destination,
                                size_t width, size_t height) {
    // 320x240 landscape -> 240x320 portrait. Byte swapping is folded into the
    // same pass so the result can go straight to the big-endian ST7789 bus.
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            const uint16_t value = source[y * width + x];
            destination[(width - 1 - x) * height + y] =
                static_cast<uint16_t>((value << 8) | (value >> 8));
        }
    }
}

esp_err_t draw_jpeg_frame(const camera_fb_t& frame) {
    if (!frame.buf || !runtime.decoded_pixels || !runtime.display_pixels ||
        !runtime.jpeg_working_buffer || frame.format != PIXFORMAT_JPEG) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_jpeg_image_cfg_t jpeg = {};
    jpeg.indata = frame.buf;
    jpeg.indata_size = frame.len;
    jpeg.outbuf = reinterpret_cast<uint8_t*>(runtime.decoded_pixels);
    jpeg.outbuf_size = kPreviewBufferBytes;
    jpeg.out_format = JPEG_IMAGE_FORMAT_RGB565;
    jpeg.out_scale = JPEG_IMAGE_SCALE_0;
    jpeg.flags.swap_color_bytes = false;
    jpeg.advanced.working_buffer = runtime.jpeg_working_buffer;
    jpeg.advanced.working_buffer_size = kJpegWorkingBufferBytes;

    esp_jpeg_image_output_t output = {};
    ESP_RETURN_ON_ERROR(esp_jpeg_decode(&jpeg, &output), TAG, "decode JPEG");
    if (output.width == 0 || output.height == 0 ||
        output.width > kSensorPreviewWidth ||
        output.height > kSensorPreviewHeight) {
        return ESP_ERR_INVALID_SIZE;
    }

    const int screen_width = display_width();
    const int screen_height = display_height();
    const bool landscape = screen_width > screen_height;
    if (landscape) {
        const size_t pixels = static_cast<size_t>(output.width) * output.height;
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t value = runtime.decoded_pixels[i];
            runtime.display_pixels[i] = static_cast<uint16_t>((value << 8) | (value >> 8));
        }
    } else {
        rotate_ccw_and_swap_rgb565(runtime.decoded_pixels, runtime.display_pixels,
                                  output.width, output.height);
    }
    const int width = landscape ? output.width : output.height;
    const int height = landscape ? output.height : output.width;
    return display_draw_rgb565((screen_width - width) / 2, (screen_height - height) / 2,
                               width, height, runtime.display_pixels, false);
}

esp_err_t restart_sensor() {
    if (runtime.initialized) {
        esp_camera_deinit();
        runtime.initialized = false;
    }
    set_camera_power(false);
    vTaskDelay(pdMS_TO_TICKS(kSensorRestartDelayMs));
    if (!runtime.running) return ESP_ERR_INVALID_STATE;
    ESP_LOGW(TAG, "restarting OV5640 after capture timeout");
    return initialize_sensor(camera_settings_copy());
}

void capture_task(void*) {
    uint32_t frame_count = 0;
    uint32_t stats_started_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    while (runtime.running) {
        if (!runtime.initialized) {
            const esp_err_t restart_result = restart_sensor();
            if (restart_result != ESP_OK && runtime.running) {
                ESP_LOGE(TAG, "camera restart failed: %s",
                         esp_err_to_name(restart_result));
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            continue;
        }
        camera_fb_t* frame = esp_camera_fb_get();
        if (!frame) {
            if (!runtime.running) break;
            ESP_LOGW(TAG, "capture timed out; resetting sensor pipeline");
            const esp_err_t restart_result = restart_sensor();
            if (restart_result != ESP_OK && runtime.running) {
                ESP_LOGE(TAG, "camera restart failed: %s",
                         esp_err_to_name(restart_result));
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            continue;
        }
        const esp_err_t result = draw_jpeg_frame(*frame);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "draw JPEG frame: %s", esp_err_to_name(result));
        }
        esp_camera_fb_return(frame);
        ++frame_count;
        const uint32_t current_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        const uint32_t elapsed_ms = current_ms - stats_started_ms;
        if (elapsed_ms >= kPreviewStatsIntervalMs) {
            ESP_LOGI(TAG, "preview rate: %" PRIu32 ".%" PRIu32 " fps",
                     frame_count * 10000U / elapsed_ms / 10U,
                     frame_count * 10000U / elapsed_ms % 10U);
            frame_count = 0;
            stats_started_ms = current_ms;
        }
        // The panel cannot present more than roughly 30 FPS.  Cap capture at
        // 20 FPS so core 0 is not busy-spinning when frames arrive quickly.
        vTaskDelay(pdMS_TO_TICKS(kPreviewFrameIntervalMs));
    }
    xSemaphoreGive(runtime.stopped);
    vTaskDeleteWithCaps(nullptr);
}
}  // namespace

esp_err_t camera_app_init(const Settings& settings) {
    runtime.settings_mutex = xSemaphoreCreateMutex();
    runtime.stopped = xSemaphoreCreateBinary();
    if (!runtime.settings_mutex || !runtime.stopped) return ESP_ERR_NO_MEM;
    camera_settings_store(settings);
    return ESP_OK;
}

void camera_app_set_settings(const Settings& settings) { camera_settings_store(settings); }

esp_err_t camera_app_start(const Settings& settings) {
    if (runtime.running) return ESP_OK;
    camera_settings_store(settings);
    if (!settings.camera_enabled) return ESP_ERR_INVALID_STATE;
    // Drain the completion signal from a previous preview session before a
    // new capture task is created.
    xSemaphoreTake(runtime.stopped, 0);
    ESP_RETURN_ON_ERROR(allocate_preview_buffers(), TAG, "allocate preview buffers");
    const esp_err_t initialize_result = initialize_sensor(settings);
    if (initialize_result != ESP_OK) {
        free_preview_buffers();
        ESP_LOGE(TAG, "camera unavailable: %s", esp_err_to_name(initialize_result));
        return initialize_result;
    }
    display_pause_ui();
    display_clear();
    runtime.running = true;
    // JPEG decode and frame submission are hot paths; keep this small stack
    // internal. Frame buffers and both QVGA workspaces remain in PSRAM.
    const BaseType_t created = xTaskCreatePinnedToCore(
        capture_task, "camera", 4096, nullptr, 5, &runtime.task, 0);
    if (created != pdPASS) {
        runtime.running = false;
        esp_camera_deinit();
        runtime.initialized = false;
        set_camera_power(false);
        free_preview_buffers();
        display_resume_ui();
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "preview started");
    return ESP_OK;
}

void camera_app_stop() {
    if (!runtime.running) return;
    runtime.running = false;
    if (runtime.task && runtime.stopped) {
        // esp_camera_fb_get() has a fixed four-second driver timeout. Never
        // deinitialize the driver underneath a capture task still using it.
        if (xSemaphoreTake(runtime.stopped, pdMS_TO_TICKS(6000)) != pdTRUE) {
            ESP_LOGE(TAG, "camera task stop timed out; force-stopping worker");
            vTaskDeleteWithCaps(runtime.task);
        }
    }
    runtime.task = nullptr;
    if (runtime.initialized) {
        esp_camera_deinit();
        runtime.initialized = false;
    }
    free_preview_buffers();
    set_camera_power(false);
    display_resume_ui();
    ESP_LOGI(TAG, "preview stopped");
}

bool camera_app_active() { return runtime.running; }
