idf_component_register(
    SRCS "st7703_lcd.c"
         "st7701_lcd.c"
         "lcd_panel_select.c"
         "lvgl_demo.c"
         "app_video.c"
         "main.c"
         "boards/sila-p4c5/pmu_axp2101.cpp"
    INCLUDE_DIRS "." "boards/sila-p4c5"
    PRIV_REQUIRES esp_lcd esp_hw_support esp_psram esp_driver_gpio
                  lvgl esp_lvgl_port esp_lcd_touch esp_lcd_touch_gt911 esp_driver_i2c
                  esp_video esp_timer esp_system XPowersLib esp_driver_ppa esp_mm
)
