# -*- coding: utf-8 -*-
# 🎨 页面 UI 源码
set(UI_SRCS
    "ui/home/app_ui.c"
    "ui/home/app_ui_events.c"
    "ui/home/home_icon_nav.c"
    "ui/home/home_weather.c"
    "ui/provision/provision_page.c"
    "ui/flip_clock/lv_flip_clock.c"
    "ui/flip_clock/fonts/lv_font_segoeui_260.c"
    "ui/flip_clock/fonts/lv_font_alimama_20.c"
    "ui/flip_clock/fonts/lv_font_bebas_320.c"
    "ui/stock/ui_stock_viewer.c"
    "ui/stock/stock_api.c"
    "ui/stock/stock_store.c"
    "ui/stock/kline_cache.c"
    "ui/game_menu/lv_main_menu.c")

list(APPEND APP_INCLUDE_DIRS
    "ui/home"
    "ui/provision"
    "ui/flip_clock"
    "ui/stock"
    "ui/game_menu")
