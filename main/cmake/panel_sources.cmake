# -*- coding: utf-8 -*-
# 🖥️ 面板描述表源码（本工程原有的多屏架构，换屏只改 lcd_panel_select.h）
#
# ⚠️ 本分支是 6.2 寸桌搭产品固件，不编译多屏 demo 相关文件：
#      lvgl_demo.c / ui_piano.c / piano_audio.c / rotate_key.c / touch_raw_test.c
#    这些文件由 main.c 的 demo 流程驱动，桌搭的入口是 app/board_display.c，
#    两者都会做 lvgl_port_init 和显示注册，同时编译会冲突。文件保留在树里，
#    需要临时跑屏幕 demo 时把它们加回来即可。
set(PANEL_SRCS
    "jd9366tc_10_25in_lcd.c"
    "jd9365tn_9_3in_lcd.c"
    "jd9365da_4in_lcd.c"
    "jd9365da_3_4in_lcd.c"
    "fl7703_4in_lcd.c"
    "fl7707n_9_2in_lcd.c"
    "jd9366_10_1in_lcd.c"
    "jd9365_10_1in_lcd.c"
    "st7703_4in_round_lcd.c"
    "jd9365_5in_lcd.c"
    "jd9365tx_5_08in_lcd.c"
    "gx610_12in_lcd.c"
    "st7703_4in_lcd.c"
    "axs15260_6_2in_lcd.c"
    "st7701_2_76in_lcd.c"
    "st7701_2_1in_lcd.c")

set(PANEL_REQUIRES
    esp_mm esp_lcd esp_hw_support esp_psram esp_driver_gpio hal
    esp_lcd_st7703 esp_lcd_axs15260 esp_lcd_st7701 esp_lcd_gx610
    esp_lcd_jd9366 esp_lcd_jd9365 esp_lcd_fl7703
    esp_lcd_touch esp_lcd_touch_gt911 esp_lcd_touch_cst826
    esp_lcd_touch_jd9366 esp_lcd_touch_ft6336u)
