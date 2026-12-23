idf_component_register(
    SRCS "web_server.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core storage network bms_history esp_wifi esp_http_server heap bambu_cloud espressif__cjson)
