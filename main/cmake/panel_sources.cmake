# -*- coding: utf-8 -*-
# 🖥️ 面板层：本工程只用 6.2 寸 AXS15260D（452x1280，横屏旋转 90°）。
# 其余十五块屏的驱动已删除，多屏描述表仍保留（board_display 依赖它），
# 需要再加屏时按 lcd_panel.h 的说明补一份 lcd_panel_desc_t 即可。
set(PANEL_SRCS
    "axs15260_6_2in_lcd.c")

set(PANEL_REQUIRES
    esp_mm esp_lcd esp_hw_support esp_psram esp_driver_gpio hal
    esp_lcd_axs15260)
