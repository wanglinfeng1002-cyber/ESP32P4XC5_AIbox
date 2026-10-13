// -*- coding: utf-8 -*-
#pragma once
#include "lcd_panel.h"

// videos 根目录存在匹配分辨率的 MJPEG AVI 时循环播放；失败则返回并启动 LVGL。
esp_err_t sd_video_play_if_available(const lcd_panel_desc_t *pd, esp_lcd_panel_handle_t panel);
