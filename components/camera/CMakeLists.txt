if(CONFIG_BOARD_VARIANT_GOGO)
    set(camera_srcs "camera_app.cpp")
else()
    set(camera_srcs "")
endif()

idf_component_register(
    SRCS ${camera_srcs}
    INCLUDE_DIRS "include"
    REQUIRES app_core display esp32-camera esp_jpeg)
