idf_component_register(
    SRCS
        "main.c"
        "lvgl_demo.c"
        "gx610_dock.c"
        "rotate_key.c"
        "sd_video_player.c"
        "display/lcd_display.c"
        "display/lcd_touch_gt911.c"
        "display/panels/jd9365da_common.c"
        "display/panels/axs15260_6_2in_lcd.c"
        "display/panels/fl51277_10_2in_lcd.c"
        "display/panels/fl5893_7in_lcd.c"
        "display/panels/fl7703_4in_lcd.c"
        "display/panels/fl7707_6_9in_lcd.c"
        "display/panels/fl7707n_9_2in_lcd.c"
        "display/panels/gc9503_6_36in_lcd.c"
        "display/panels/gh7002_4_5in_lcd.c"
        "display/panels/gx610_12in_lcd.c"
        "display/panels/hd69005_6_9in_lcd.c"
        "display/panels/hx8279_7_6in_lcd.c"
        "display/panels/ili9881c_7_6in_lcd.c"
        "display/panels/jd9365_10_1in_lcd.c"
        "display/panels/jd9365_5in_lcd.c"
        "display/panels/jd9365da_3_4in_lcd.c"
        "display/panels/jd9365da_3_49in_lcd.c"
        "display/panels/jd9365da_4in_lcd.c"
        "display/panels/jd9365tn_9_3in_lcd.c"
        "display/panels/jd9365tx_5_08in_lcd.c"
        "display/panels/jd9366_10_1in_lcd.c"
        "display/panels/jd9366tc_10_25in_lcd.c"
        "display/panels/st7701_2_1in_lcd.c"
        "display/panels/st7701_2_76in_lcd.c"
        "display/panels/st7701s_4_58in_lcd.c"
        "display/panels/st7703_4in_lcd.c"
        "display/panels/st7703_4in_round_lcd.c"
    INCLUDE_DIRS "." "display"
    EMBED_FILES "gx610_dock_icons.rgb565"
    PRIV_REQUIRES esp_mm esp_lcd esp_lcd_st7703 esp_lcd_axs15260 esp_lcd_st7701 esp_lcd_gx610 esp_lcd_jd9366 esp_lcd_jd9365 esp_lcd_fl7703 esp_hw_support esp_psram esp_driver_gpio hal
                  lvgl esp_lvgl_port esp_lcd_touch esp_lcd_touch_gt911 esp_lcd_touch_cst826
                  esp_lcd_touch_jd9366 esp_lcd_touch_ft6336u esp_driver_i2c
                  esp_driver_ppa esp_driver_ledc esp_timer
                  esp_driver_jpeg fatfs sdmmc esp_driver_sdmmc
)
