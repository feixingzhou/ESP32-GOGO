idf_component_register(
    SRCS "weather.cpp"
    INCLUDE_DIRS "include"
    EMBED_TXTFILES "weather_roots.pem"
    REQUIRES app_core network esp_http_client mbedtls cjson)
