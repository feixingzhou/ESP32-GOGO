#include "display.h"

#include <stdlib.h>

#include "board_config.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "display";
static esp_lcd_panel_io_handle_t io_handle;
static esp_lcd_panel_handle_t panel_handle;
static lv_display_t* lvgl_display;
static uint8_t brightness = 100;

static bool ready;
static bool sleeping;
static bool ui_paused;
static bool resume_anim_timer;

static esp_err_t apply_backlight(uint8_t percent) {
    const uint32_t duty = percent * 1023U / 100U;
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty),
                        TAG, "set duty");
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static esp_err_t backlight_init(void) {
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer");
    const ledc_channel_config_t channel = {
        .gpio_num = BOARD_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
        .flags = {.output_invert = 0},
    };
    return ledc_channel_config(&channel);
}

esp_err_t display_init(void) {
    if (ready) return ESP_OK;
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight init");

    const spi_bus_config_t bus_config = {
        .mosi_io_num = BOARD_LCD_MOSI,
        .miso_io_num = GPIO_NUM_NC,
        .sclk_io_num = BOARD_LCD_SCLK,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .data4_io_num = GPIO_NUM_NC,
        .data5_io_num = GPIO_NUM_NC,
        .data6_io_num = GPIO_NUM_NC,
        .data7_io_num = GPIO_NUM_NC,
        .max_transfer_sz = BOARD_LCD_HEIGHT * 32 * sizeof(uint16_t),
        .flags = SPICOMMON_BUSFLAG_MASTER,
        .isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO,
        .intr_flags = 0,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO),
                        TAG, "SPI bus");

    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = BOARD_LCD_CS,
        .dc_gpio_num = BOARD_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = BOARD_LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = NULL,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
        .flags = {
            .dc_high_on_cmd = 0,
            .dc_low_on_data = 0,
            .dc_low_on_param = 0,
            .octal_mode = 0,
            .quad_mode = 0,
            .sio_mode = 0,
            .lsb_first = 0,
            .cs_high_active = 0,
            // ESP32-S3 can feed SPI2 DMA directly from aligned OPI PSRAM.
            // Direct PSRAM DMA avoids allocating a bounce buffer per transfer.
            .psram_dma_direct = 1,
        },
    };
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,
                                 &io_config, &io_handle),
        TAG, "panel IO");

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BOARD_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
        .bits_per_pixel = 16,
        .flags = {.reset_active_high = 0},
        .vendor_config = NULL,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io_handle, &panel_config,
                                                  &panel_handle),
                        TAG, "ST7789 panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel_handle), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel_handle), TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(panel_handle, false), TAG,
                        "panel inversion");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel_handle, false, false), TAG,
                        "panel mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel_handle, false), TAG,
                        "panel orientation");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel_handle, true), TAG,
                        "panel on");

    lvgl_port_cfg_t port_config = ESP_LVGL_PORT_INIT_CONFIG();
    port_config.task_priority = 6;
    port_config.task_affinity = 1;
    port_config.task_max_sleep_ms = 50;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_config), TAG, "LVGL port");

    const lvgl_port_display_cfg_t display_config = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .control_handle = NULL,
        // Size the partial buffers for up to 32 rows in either orientation.
        .buffer_size = BOARD_LCD_HEIGHT * 32,
        .trans_size = 0,
        .double_buffer = true,
        .hres = BOARD_LCD_WIDTH,
        .vres = BOARD_LCD_HEIGHT,
        .monochrome = false,
        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        .rounder_cb = NULL,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = true,
            // ESP32-S3 can DMA directly from OPI PSRAM. Keep both 32-line
            // draw buffers out of scarce internal SRAM without a bounce copy.
            .buff_spiram = true,
            .sw_rotate = false,
            .swap_bytes = true,
            .full_refresh = false,
            .direct_mode = false,
        },
    };
    lvgl_display = lvgl_port_add_disp(&display_config);
    if (lvgl_display == NULL) return ESP_ERR_NO_MEM;
    lv_display_set_default(lvgl_display);
    ready = true;
    ESP_RETURN_ON_ERROR(display_set_brightness(brightness), TAG, "backlight on");
    ESP_LOGI(TAG, "ST7789 ready: %dx%d at %d MHz", BOARD_LCD_WIDTH,
             BOARD_LCD_HEIGHT, BOARD_LCD_PIXEL_CLOCK_HZ / 1000000);
    return ESP_OK;
}

lv_display_t* display_lvgl_handle(void) {
    return lvgl_display;
}

esp_err_t display_set_brightness(uint8_t percent) {
    if (percent > 100) percent = 100;
    brightness = percent;
    return sleeping ? ESP_OK : apply_backlight(percent);
}

esp_err_t display_set_rotation(lv_display_rotation_t rotation) {
    if (!ready) return ESP_ERR_INVALID_STATE;
    if (rotation == display_get_rotation()) return ESP_OK;
    if (!lvgl_port_lock(250)) return ESP_ERR_TIMEOUT;
    // Wait for queued SPI transfers before the LVGL port changes MADCTL.
    const esp_err_t result = esp_lcd_panel_io_tx_param(io_handle, -1, NULL, 0);
    if (result == ESP_OK) lv_display_set_rotation(lvgl_display, rotation);
    lvgl_port_unlock();
    return result;
}

lv_display_rotation_t display_get_rotation(void) {
    return lvgl_display ? lv_display_get_rotation(lvgl_display) : LV_DISPLAY_ROTATION_0;
}

int display_width(void) {
    return lvgl_display ? lv_display_get_horizontal_resolution(lvgl_display) : BOARD_LCD_WIDTH;
}

int display_height(void) {
    return lvgl_display ? lv_display_get_vertical_resolution(lvgl_display) : BOARD_LCD_HEIGHT;
}
esp_err_t display_draw_rgb565(int x, int y, int width, int height,
                              const uint16_t* pixels, bool swap_bytes) {
    if (!ready || pixels == NULL || width <= 0 || height <= 0 || x < 0 || y < 0 ||
        width > display_width() - x || height > display_height() - y) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!swap_bytes) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(
                                panel_handle, x, y, x + width, y + height,
                                pixels),
                            TAG, "draw bitmap");
        // SPI color transfers are asynchronous. A parameter transaction with
        // no payload drains the queue before the caller reuses its frame.
        return esp_lcd_panel_io_tx_param(io_handle, -1, NULL, 0);
    }

    uint16_t* row = heap_caps_malloc(width * sizeof(uint16_t),
                                     MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (row == NULL) return ESP_ERR_NO_MEM;
    esp_err_t result = ESP_OK;
    for (int line = 0; line < height && result == ESP_OK; ++line) {
        for (int column = 0; column < width; ++column) {
            const uint16_t value = pixels[line * width + column];
            row[column] = (uint16_t)((value << 8) | (value >> 8));
        }
        result = esp_lcd_panel_draw_bitmap(panel_handle, x, y + line,
                                           x + width, y + line + 1, row);
    }
    if (result == ESP_OK) {
        result = esp_lcd_panel_io_tx_param(io_handle, -1, NULL, 0);
    }
    free(row);
    return result;
}

static void pause_ui_locked(void) {
    if (ui_paused) return;
    lv_timer_pause(lv_display_get_refr_timer(lvgl_display));
    lv_timer_t* const animations = lv_anim_get_timer();
    resume_anim_timer = !lv_timer_get_paused(animations);
    lv_timer_pause(animations);
    lvgl_port_stop();
    // A disabled LVGL handler returns 1 ms on every pass. With rendering
    // and animations paused, it can report idle to the port instead.
    lv_timer_enable(true);
    ui_paused = true;
}

esp_err_t display_sleep(void) {
    if (sleeping) return ESP_OK;
    if (!lvgl_port_lock(250)) return ESP_ERR_TIMEOUT;
    esp_err_t result = apply_backlight(0);
    if (result == ESP_OK) {
        // The SPI driver drains pending pixel transfers before sending DISPOFF.
        result = esp_lcd_panel_disp_on_off(panel_handle, false);
        if (result == ESP_OK) {
            // The gallery already stops LVGL while drawing directly to SPI.
            pause_ui_locked();
            sleeping = true;
        } else {
            apply_backlight(brightness);
        }
    }
    lvgl_port_unlock();
    return result;
}

esp_err_t display_wake(void) {
    if (!sleeping) return ESP_OK;
    if (!lvgl_port_lock(250)) return ESP_ERR_TIMEOUT;
    esp_err_t result = esp_lcd_panel_disp_on_off(panel_handle, true);
    if (result == ESP_OK) {
        result = apply_backlight(brightness);
        if (result == ESP_OK) sleeping = false;
    }
    lvgl_port_unlock();
    return result;
}

esp_err_t display_clear(void) {
    if (!ready) return ESP_ERR_INVALID_STATE;
    // A fixed-size black-fill buffer lives in internal (DMA-capable) RAM for the
    // whole firmware lifetime, so clearing never races the heap for a transient
    // allocation that can fail with ESP_ERR_NO_MEM under memory pressure.
    // Clearing is infrequent; four rows save 13 KiB of always-resident SRAM.
    // The normal LVGL double buffers remain 32 lines in PSRAM.
    constexpr int kClearRowsPerChunk = 4;
    static uint16_t s_clear_chunk[BOARD_LCD_HEIGHT * kClearRowsPerChunk] = {0};
    const int width = display_width();
    const int height = display_height();
    esp_err_t result = ESP_OK;
    for (int y = 0; y < height && result == ESP_OK;
         y += kClearRowsPerChunk) {
        const int remaining = height - y;
        const int rows = remaining < kClearRowsPerChunk ? remaining : kClearRowsPerChunk;
        result = esp_lcd_panel_draw_bitmap(panel_handle, 0, y, width,
                                           y + rows, s_clear_chunk);
    }
    if (result == ESP_OK) result = esp_lcd_panel_io_tx_param(io_handle, -1, NULL, 0);
    return result;
}

esp_err_t display_prepare_deep_sleep(void) {
    if (!ready) return ESP_OK;
    ESP_RETURN_ON_ERROR(apply_backlight(0), TAG, "backlight off");
    if (lvgl_port_lock(1000)) {
        esp_lcd_panel_disp_on_off(panel_handle, false);
        const uint8_t command = 0x10;
        esp_lcd_panel_io_tx_param(io_handle, command, NULL, 0);
        lvgl_port_unlock();
    }
    lvgl_port_stop();
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_LOGI(TAG, "panel entered Sleep-In");
    return ESP_OK;
}

void display_pause_ui(void) {
    if (!ready || !lvgl_port_lock(0)) return;
    pause_ui_locked();
    lvgl_port_unlock();
}

void display_resume_ui(void) {
    if (!ready || !lvgl_port_lock(0)) return;
    if (ui_paused) {
        lvgl_port_resume();
        lv_timer_resume(lv_display_get_refr_timer(lvgl_display));
        if (resume_anim_timer) lv_timer_resume(lv_anim_get_timer());
        ui_paused = false;
    }
    lv_obj_invalidate(lv_screen_active());
    lvgl_port_unlock();
    lvgl_port_task_wake(LVGL_PORT_EVENT_USER, NULL);
}
