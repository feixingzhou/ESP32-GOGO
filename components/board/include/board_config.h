#pragma once

#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/uart.h"

#define BOARD_LCD_WIDTH  240
#define BOARD_LCD_HEIGHT 320
#define BOARD_LCD_RST    GPIO_NUM_NC
#define BOARD_LCD_PIXEL_CLOCK_HZ (40 * 1000 * 1000)

#define BOARD_GPS_UART UART_NUM_1
#define BOARD_GPS_EN_ACTIVE_LEVEL 1

#define BOARD_BUTTON_LONG_MS      800
#define BOARD_BUTTON_VERY_LONG_MS 2500
#define BOARD_BUTTON_DOUBLE_MS    350

#if CONFIG_BOARD_VARIANT_GOGO2
// ESP32-GOGO2（二代）：屏幕与 GPS 使用新引脚，无相机，EXT0 使用 RTC GPIO14。
#define BOARD_LCD_MOSI GPIO_NUM_7
#define BOARD_LCD_SCLK GPIO_NUM_15
#define BOARD_LCD_CS   GPIO_NUM_5
#define BOARD_LCD_DC   GPIO_NUM_6
#define BOARD_LCD_BL   GPIO_NUM_4

#define BOARD_BUTTON GPIO_NUM_14  // External normally-open button to GND, RTC EXT0 wake.

#define BOARD_GPS_RX   GPIO_NUM_1   // DX-GP22 TXD -> MCU RX.
#define BOARD_GPS_TX   GPIO_NUM_2   // MCU TX -> DX-GP22 RXD for PCAS configuration.
#define BOARD_GPS_EN   GPIO_NUM_42  // DX-GP22 ON/OFF: low shuts down receiver; does not switch external VDD/VBAT.
#else
// ESP32-GOGO（一代）：旧屏幕按键接线，带 OV5640 相机。
#define BOARD_LCD_MOSI GPIO_NUM_38
#define BOARD_LCD_SCLK GPIO_NUM_39
#define BOARD_LCD_CS   GPIO_NUM_45
#define BOARD_LCD_DC   GPIO_NUM_19
#define BOARD_LCD_BL   GPIO_NUM_20

#define BOARD_BUTTON GPIO_NUM_21

#define BOARD_GPS_RX   GPIO_NUM_40
#define BOARD_GPS_TX   GPIO_NUM_48  // MCU TX -> GNSS module RXD. ESP-IDF may log a benign "GPIO 48 is not usable" reservation warning; TX still routes and works.
#define BOARD_GPS_EN   GPIO_NUM_41  // DX-GP22 ON/OFF: low shuts down receiver; does not switch external VDD/VBAT.

#define BOARD_CAMERA_PWDN -1
#define BOARD_CAMERA_RESET -1
#define BOARD_CAMERA_VSYNC 6
#define BOARD_CAMERA_HREF 7
#define BOARD_CAMERA_PCLK 13
#define BOARD_CAMERA_XCLK 15
#define BOARD_CAMERA_SIOD 4
#define BOARD_CAMERA_SIOC 5
#define BOARD_CAMERA_D0 11
#define BOARD_CAMERA_D1 9
#define BOARD_CAMERA_D2 8
#define BOARD_CAMERA_D3 10
#define BOARD_CAMERA_D4 12
#define BOARD_CAMERA_D5 18
#define BOARD_CAMERA_D6 17
#define BOARD_CAMERA_D7 16
#define BOARD_CAMERA_POWER GPIO_NUM_3
#endif
