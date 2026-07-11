// -*- coding: utf-8 -*-
// AXS15260 452x1280 MIPI-DSI 屏（6.2 寸）。对外只导出 lcd_panel_axs15260_6_2in
// （见 lcd_panel.h），本头仅提供分辨率宏。初始化/触摸实现全部封在 .c 内部（static）。
#pragma once

// 面板分辨率（与组件 esp_lcd_axs15260.h 一致）
#define AXS15260_LCD_HOR_RES 452
#define AXS15260_LCD_VER_RES 1280
