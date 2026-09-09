# -*- coding: utf-8 -*-
# 🚀 应用框架源码
set(APP_SRCS
    "main.c"
    "app/board_display.c"
    "app/app_init.c"
    "app/app_assets.c"
    "app/generated_assets/app_static_images.c"
    "app/generated_assets/app_font_dingtalk_20.c"
    "app/generated_assets/app_font_dingtalk_40.c"
    "app/app_page_runtime.c")

set(APP_INCLUDE_DIRS
    "."
    "app"
    "app/generated_assets")
