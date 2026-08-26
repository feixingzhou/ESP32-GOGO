idf_component_register(
    SRCS "app_storage.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core nvs_flash littlefs)
