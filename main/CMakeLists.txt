idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    REQUIRES app_core board display ui storage gps bms_protocol bms_ble bms_history network web weather gallery nas_monitor camera bambu_cloud
)

littlefs_create_partition_image(littlefs ../data FLASH_IN_PROJECT)
