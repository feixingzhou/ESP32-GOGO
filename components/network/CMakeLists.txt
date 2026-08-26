idf_component_register(
    SRCS "network.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core esp_wifi esp_event esp_netif esp_timer heap lwip)
