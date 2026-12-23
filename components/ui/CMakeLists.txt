idf_component_register(
    SRCS
         "app_ui.cpp"
         "lvgl_dashboard_assets.c"
         "fonts/lv_font_jkbms_12.c"
         "fonts/lv_font_jkbms_16.c"
         "fonts/lv_font_launcher_16.c"
         "fonts/lv_font_manrope_numeric.c"
         "fonts/lv_font_dashboard.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core display esp_lvgl_port lvgl esp_timer bambu_cloud
    PRIV_REQUIRES espressif__zlib)

if(CONFIG_ESPTOOLPY_FLASHSIZE_16MB)
    target_add_binary_data(${COMPONENT_LIB} "weather_refresh.pack" BINARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE GOGO_EMBED_WEATHER_REFRESH=1)
endif()

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    LV_FONT_JKBMS_12=1
    LV_FONT_JKBMS_16=1)
