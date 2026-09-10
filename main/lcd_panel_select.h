// -*- coding: utf-8 -*-
// 🖥️ 当前屏幕选择。
//   本工程只用 6.2 寸 AXS15260D（452x1280 RGB888，内置触摸，横屏旋转 90°）。
//   其余屏的驱动已删除；要加屏就按 lcd_panel.h 的三步说明补一份描述再改这里。
#pragma once

#include "lcd_panel.h"

#define LCD_PANEL_ACTIVE   lcd_panel_axs15260_6_2in
