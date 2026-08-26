idf_component_register(
    SRCS "display.c"
    INCLUDE_DIRS "include"
    REQUIRES board esp_driver_ledc esp_driver_spi esp_lcd esp_lvgl_port lvgl
)
