// -*- coding: utf-8 -*-
// FL7707-G5 6.9 寸 280x1424 MIPI-DSI 长条屏（海量视界 HL070BFW8639ANT，无触摸）。
#pragma once

#define FL7707_6_9IN_H_RES  280

// 裁切屏：IC 每行按 600 像素扫描（厂家 .txt 的 Width），面板只保留第 0～279 列。
// 实测依据（2026-10-12 DSI 硬件彩条）：竖彩条 8 段×75 像素只显示白/黄/青 + 约 2/3 段绿，
// 横彩条 8 段全部可见，无旋转。
#define FL7707_6_9IN_DPI_H_RES    600
#define FL7707_6_9IN_DPI_X_OFFSET 0
#define FL7707_6_9IN_V_RES  1424
