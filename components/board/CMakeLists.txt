idf_component_register(
    SRCS "board_power.c" "button.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_uart esp_timer esp_pm
)
