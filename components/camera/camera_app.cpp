#include "camera_app.h"

#include <algorithm>
#include <cinttypes>

#include "display.h"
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
constexpr int kPinPwdn = -1;
constexpr int kPinReset = -1;
constexpr int kPinVsync = 6;
constexpr int kPinHref = 7;
constexpr int kPinPclk = 13;
constexpr int kPinXclk = 15;
constexpr int kPinSiod = 4;
constexpr int kPinSioc = 5;
constexpr int kPinD0 = 11;
constexpr int kPinD1 = 9;
constexpr int kPinD2 = 8;
constexpr int kPinD3 = 10;
constexpr int kPinD4 = 12;
constexpr int kPinD5 = 18;
constexpr int kPinD6 = 17;
constexpr int kPinD7 = 16;
constexpr gpio_num_t kCameraPowerPin = GPIO_NUM_3;
constexpr size_t kSensorPreviewWidth = 320;
constexpr size_t kSensorPreviewHeight = 240;
constexpr size_t kPortraitPreviewWidth = 240;
constexpr size_t kPortraitPreviewHeight = 320;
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
    uint16_t* portrait_pixels = nullptr;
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
        .pin_bit_mask = 1ULL << kCameraPowerPin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&config), TAG, "configure power");
    return gpio_set_level(kCameraPowerPin, enabled ? 1 : 0);
}

esp_err_t initialize_sensor(const Settings& settings) {
    ESP_RETURN_ON_ERROR(set_camera_power(true), TAG, "power camera");
    vTaskDelay(pdMS_TO_TICKS(kSensorPowerSettleMs));
    const framesize_t requested_frame_size = configured_frame_size(settings);
    camera_config_t config = {};
    config.ledc_channel = LEDC_CHANNEL_1;
    config.ledc_timer = LEDC_TIMER_1;
    config.pin_d0 = kPinD0;
    config.pin_d1 = kPinD1;
    config.pin_d2 = kPinD2;
    config.pin_d3 = kPinD3;
    config.pin_d4 = kPinD4;
    config.pin_d5 = kPinD5;
    config.pin_d6 = kPinD6;
    config.pin_d7 = kPinD7;
    config.pin_xclk = kPinXclk;
    config.pin_pclk = kPinPclk;
    config.pin_vsync = kPinVsync;
    config.pin_href = kPinHref;
    config.pin_sccb_sda = kPinSiod;
    config.pin_sccb_scl = kPinSioc;
    config.pin_pwdn = kPinPwdn;
    config.pin_reset = kPinReset;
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
    runtime.portrait_pixels = static_cast<uint16_t*>(heap_caps_aligned_alloc(
        64, kPreviewBufferBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    runtime.jpeg_working_buffer = static_cast<uint8_t*>(heap_caps_malloc(
        kJpegWorkingBufferBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (runtime.decoded_pixels && runtime.portrait_pixels &&
        runtime.jpeg_working_buffer) return ESP_OK;

    heap_caps_free(runtime.decoded_pixels);
    heap_caps_free(runtime.portrait_pixels);
    heap_caps_free(runtime.jpeg_working_buffer);
    runtime.decoded_pixels = nullptr;
    runtime.portrait_pixels = nullptr;
    runtime.jpeg_working_buffer = nullptr;
    return ESP_ERR_NO_MEM;
}

void free_preview_buffers() {
    heap_caps_free(runtime.decoded_pixels);
    heap_caps_free(runtime.portrait_pixels);
    heap_caps_free(runtime.jpeg_working_buffer);
    runtime.decoded_pixels = nullptr;
    runtime.portrait_pixels = nullptr;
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
    if (!frame.buf || !runtime.decoded_pixels || !runtime.portrait_pixels ||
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

    rotate_ccw_and_swap_rgb565(runtime.decoded_pixels,
                               runtime.portrait_pixels,
                               output.width, output.height);
    const int portrait_width = output.height;
    const int portrait_height = output.width;
    const int x = (static_cast<int>(kPortraitPreviewWidth) - portrait_width) / 2;
    const int y = (static_cast<int>(kPortraitPreviewHeight) - portrait_height) / 2;
    return display_draw_rgb565(x, y, portrait_width, portrait_height,
                               runtime.portrait_pixels, false);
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
