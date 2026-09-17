idf_component_register(
    SRCS "bms_history.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core bms_ble network esp_partition spi_flash nvs_flash esp_http_client mbedtls)
