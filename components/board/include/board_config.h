#pragma once

#include "driver/gpio.h"
#include "driver/uart.h"

#define BOARD_LCD_WIDTH  240
#define BOARD_LCD_HEIGHT 320

#define BOARD_LCD_MOSI GPIO_NUM_38
#define BOARD_LCD_SCLK GPIO_NUM_39
#define BOARD_LCD_CS   GPIO_NUM_45
#define BOARD_LCD_DC   GPIO_NUM_19
#define BOARD_LCD_BL   GPIO_NUM_20
#define BOARD_LCD_RST  GPIO_NUM_NC
#define BOARD_LCD_PIXEL_CLOCK_HZ (40 * 1000 * 1000)

#define BOARD_BUTTON GPIO_NUM_21

#define BOARD_GPS_UART UART_NUM_1
#define BOARD_GPS_RX   GPIO_NUM_40
#define BOARD_GPS_TX   GPIO_NUM_48  // MCU TX -> GNSS module RXD. ESP-IDF may log a benign "GPIO 48 is not usable" reservation warning; TX still routes and works.
#define BOARD_GPS_EN   GPIO_NUM_41  // DX-GP22 ON/OFF: low shuts down receiver; does not switch external VDD/VBAT.
#define BOARD_GPS_EN_ACTIVE_LEVEL 1

#define BOARD_BUTTON_LONG_MS      800
#define BOARD_BUTTON_VERY_LONG_MS 2500
#define BOARD_BUTTON_DOUBLE_MS    350
