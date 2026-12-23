idf_component_register(SRCS "bambu_cloud.cpp" "bambu_thumbnail.cpp"
    INCLUDE_DIRS "include"
    REQUIRES network espressif__mqtt esp_http_client mbedtls espressif__cjson nvs_flash heap)
