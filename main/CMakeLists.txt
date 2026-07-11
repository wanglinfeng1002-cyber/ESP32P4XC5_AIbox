idf_component_register(
    SRCS "st7703_lcd.c" "axs15260_lcd.c" "lvgl_demo.c" "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_lcd esp_lcd_st7703 esp_lcd_axs15260 esp_hw_support esp_psram esp_driver_gpio
                  lvgl esp_lvgl_port esp_lcd_touch esp_lcd_touch_gt911 esp_driver_i2c
)
