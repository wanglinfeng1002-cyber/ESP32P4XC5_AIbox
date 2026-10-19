idf_component_register(
    SRCS "gc9503_6_36in_lcd.c" "fl51277_10_2in_lcd.c" "st7701s_4_58in_lcd.c" "fl7707_6_9in_lcd.c" "jd9366tc_10_25in_lcd.c" "jd9365tn_9_3in_lcd.c" "jd9365da_4in_lcd.c" "jd9365da_3_4in_lcd.c" "fl7703_4in_lcd.c" "fl7707n_9_2in_lcd.c" "jd9366_10_1in_lcd.c" "jd9365_10_1in_lcd.c" "st7703_4in_round_lcd.c" "jd9365_5in_lcd.c" "jd9365tx_5_08in_lcd.c" "gx610_12in_lcd.c" "st7703_4in_lcd.c" "axs15260_6_2in_lcd.c" "st7701_2_76in_lcd.c" "st7701_2_1in_lcd.c" "ui_piano.c" "ui_strip.c" "piano_audio.c" "rotate_key.c" "touch_raw_test.c" "lvgl_demo.c" "lcd_display.c" "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_mm esp_lcd esp_lcd_st7703 esp_lcd_axs15260 esp_lcd_st7701 esp_lcd_gx610 esp_lcd_jd9366 esp_lcd_jd9365 esp_lcd_fl7703 esp_hw_support esp_psram esp_driver_gpio hal
                  lvgl esp_lvgl_port esp_lcd_touch esp_lcd_touch_gt911 esp_lcd_touch_cst826
                  esp_lcd_touch_jd9366 esp_lcd_touch_ft6336u esp_driver_i2c
                  esp_driver_i2s esp_driver_ppa esp_timer esp_codec_dev
                  esp_driver_jpeg fatfs sdmmc esp_driver_sdmmc
)
target_sources(${COMPONENT_LIB} PRIVATE "sd_video_player.c")

# 纯驱动多点触摸验证（见 main.c 的 APP_TOUCH_RAW_TEST）：
#   idf.py -DTOUCH_RAW_TEST=1 build   → 只跑触摸驱动，不建 DSI、不启动 LVGL
#   idf.py -DTOUCH_RAW_TEST=0 build   → 恢复正常固件
# 走 CMake 变量而不是改源码，保证被测驱动与生产固件逐字节相同。
if(TOUCH_RAW_TEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE APP_TOUCH_RAW_TEST=1)
    message(STATUS "🧪 已启用纯驱动多点触摸验证固件（无 DSI / 无 LVGL）")
endif()
