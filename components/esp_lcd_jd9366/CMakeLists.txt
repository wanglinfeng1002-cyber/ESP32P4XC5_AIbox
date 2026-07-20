idf_component_register(SRCS "esp_lcd_jd9366.c"
                       INCLUDE_DIRS "include"
                       REQUIRES "esp_lcd")

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP_LCD_JD9366_VER_MAJOR=1
    ESP_LCD_JD9366_VER_MINOR=0
    ESP_LCD_JD9366_VER_PATCH=2)
