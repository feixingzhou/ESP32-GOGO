idf_component_register(
    SRCS
         "app_ui.cpp"
         "lvgl_dashboard_assets.c"
         "fonts/lv_font_jkbms_12.c"
         "fonts/lv_font_jkbms_16.c"
         "fonts/lv_font_manrope_numeric.c"
         "fonts/lv_font_dashboard.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core display esp_lvgl_port lvgl esp_timer)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    LV_FONT_JKBMS_12=1
    LV_FONT_JKBMS_16=1)
