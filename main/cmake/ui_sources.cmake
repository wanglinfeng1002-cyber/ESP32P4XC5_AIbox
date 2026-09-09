# -*- coding: utf-8 -*-
# 🎨 UI 源码：小智形态是一块常驻主屏 + 待机翻页时钟层，没有页面切换框架
set(UI_SRCS
    "ui/shell/xz_shell.c"
    "ui/flip_clock/lv_flip_clock.c"
    "ui/flip_clock/fonts/lv_font_segoeui_260.c"
    "ui/flip_clock/fonts/lv_font_alimama_20.c"
    "ui/flip_clock/fonts/lv_font_bebas_320.c")

list(APPEND APP_INCLUDE_DIRS
    "ui/shell"
    "ui/flip_clock")
