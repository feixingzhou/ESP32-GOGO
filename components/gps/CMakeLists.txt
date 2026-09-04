idf_component_register(
    SRCS "gps.cpp" "gps_navigation.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core board esp_driver_gpio esp_driver_uart esp_timer)
