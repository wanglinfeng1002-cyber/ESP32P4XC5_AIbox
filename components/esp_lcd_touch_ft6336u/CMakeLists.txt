idf_component_register(
    SRCS "esp_lcd_touch_ft6336u.c"
    INCLUDE_DIRS "include"
    REQUIRES "esp_driver_gpio" "esp_driver_i2c" "log"
) 