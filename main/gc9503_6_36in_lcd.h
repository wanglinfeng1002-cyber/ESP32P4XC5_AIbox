// -*- coding: utf-8 -*-
// GC9503 360x960 MIPI-DSI 长条屏（6.36 寸，JBS636VAN01-P2，无触摸）。
// 对外只导出 lcd_panel_gc9503_6_36in（见 lcd_panel.h）；本头仅提供分辨率宏。
#pragma once

#define GC9503_6_36IN_H_RES 360
#define GC9503_6_36IN_V_RES 960

// GC9503 源极按 480 列排布，本面板 360 列接在中间（实测：每行只发 360 像素时一侧被裁约
// 60 列、另一侧约 60 列为杂色）。DPI 每行发 480 像素，画面由显示层放在第 60～419 列。
#define GC9503_6_36IN_DPI_H_RES    480
#define GC9503_6_36IN_DPI_X_OFFSET 60
