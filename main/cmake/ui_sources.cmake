# -*- coding: utf-8 -*-
# 🎨 UI 源码：小智形态是一块常驻主屏 + 待机翻页时钟层，没有页面切换框架
set(UI_SRCS
    "ui/shell/xz_shell.c"
    "ui/clock_home/flip_clock.c"
    "ui/clock_home/flip_clock_weather_icons.c"
    "ui/provision/xz_provision.c"
    "ui/emoji/xz_emoji.c"
    "ui/flip_clock/fonts/lv_font_segoeui_260.c"
    "ui/flip_clock/fonts/lv_font_alimama_20.c"
    "ui/flip_clock/fonts/lv_font_bebas_320.c")

list(APPEND APP_INCLUDE_DIRS
    "ui/shell"
    "ui/clock_home"
    "ui/provision"
    "ui/emoji")

file(GLOB XZ_EMOJI_SRCS "${CMAKE_CURRENT_LIST_DIR}/../ui/emoji/emoji_*_64.c")
list(APPEND UI_SRCS ${XZ_EMOJI_SRCS})
