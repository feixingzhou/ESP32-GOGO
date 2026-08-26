idf_component_register(
    SRCS "weather.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core network esp_http_client mbedtls cjson)
