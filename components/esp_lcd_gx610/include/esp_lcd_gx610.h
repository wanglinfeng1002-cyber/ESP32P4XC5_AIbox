/**
 * @file esp_lcd_gx610.h
 * @brief 🖥️ ESP LCD GX610 MIPI-DSI 驱动头文件
 *
 * @note 分辨率: 140x1920, 2 Lane MIPI DSI, 50Hz
 * @note 支持 ESP-IDF v5.3 及以上版本
 *
 * SPDX-FileCopyrightText: 2025
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_mipi_dsi.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 📐 LCD 分辨率配置
// ============================================================================
#define GX610_LCD_H_RES      140     // 🔧 水平分辨率
#define GX610_LCD_V_RES      1920    // 🔧 垂直分辨率

// ============================================================================
// ⏱️ 时序参数配置 (来自厂家初始化文件)
// 📄 参考: doc/9159_140x1920_MIPI_V0.8_5.c
// ============================================================================
#define GX610_HBP            40      // 🔧 Horizontal Back Porch
#define GX610_HFP            40      // 🔧 Horizontal Front Porch
#define GX610_HSW            40      // 🔧 Horizontal Sync Width
#define GX610_VBP            8       // 🔧 Vertical Back Porch
#define GX610_VFP            16      // 🔧 Vertical Front Porch
#define GX610_VSW            8       // 🔧 Vertical Sync Width

// ============================================================================
// 📡 MIPI DSI 配置
// ============================================================================
#define GX610_MIPI_LANES     2       // 🔧 MIPI 数据通道数
#define GX610_DCLK_MHZ       25.38   // 🔧 像素时钟 (DPI Clock) MHz
#define GX610_HSCLK_MBPS     500     // 🔧 高速时钟 (HS Clock) Mbps

// ============================================================================
// 🎨 预定义配置宏
// ============================================================================

/**
 * @brief 🔧 GX610 MIPI DSI 总线配置 (2 Lane)
 */
#define GX610_PANEL_BUS_DSI_2CH_CONFIG()         \
    {                                               \
        .bus_id = 0,                                \
        .num_data_lanes = GX610_MIPI_LANES,      \
        /* 0 = 按芯片版本选 PHY PLL 参考时钟（v1.x PLL_F20M / P4X v3.x XTAL）； */ \
        /* 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定 PLL_F20M，在 P4X 上会 abort() */ \
        .phy_clk_src = 0, \
        .lane_bit_rate_mbps = GX610_HSCLK_MBPS,  \
    }

/**
 * @brief 🔧 GX610 MIPI DBI IO 配置
 */
#define GX610_PANEL_IO_DBI_CONFIG()              \
    {                                               \
        .virtual_channel = 0,                       \
        .lcd_cmd_bits = 8,                          \
        .lcd_param_bits = 8,                        \
    }

/**
 * @brief 🔧 GX610 140x1920 50Hz DPI 面板配置
 * @param px_format 像素格式 (如 LCD_COLOR_PIXEL_FORMAT_RGB888)
 */
#define GX610_140_1920_PANEL_50HZ_DPI_CONFIG(px_format)  \
    {                                                       \
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,        \
        .dpi_clock_freq_mhz = GX610_DCLK_MHZ,            \
        .virtual_channel = 0,                               \
        .pixel_format = px_format,                          \
        .num_fbs = 1,                                       \
        .video_timing = {                                   \
            .h_size = GX610_LCD_H_RES,                   \
            .v_size = GX610_LCD_V_RES,                   \
            .hsync_back_porch = GX610_HBP,               \
            .hsync_pulse_width = GX610_HSW,              \
            .hsync_front_porch = GX610_HFP,              \
            .vsync_back_porch = GX610_VBP,               \
            .vsync_pulse_width = GX610_VSW,              \
            .vsync_front_porch = GX610_VFP,              \
        },                                                  \
        .flags = {                                          \
            .use_dma2d = true,                              \
        },                                                  \
    }

// 兼容旧工程调用名，实际配置已切换到 GX610 140x1920 @ 50Hz。
#define GX610_452_1280_PANEL_60HZ_DPI_CONFIG(px_format)  \
    GX610_140_1920_PANEL_50HZ_DPI_CONFIG(px_format)

// 兼容上一版误用 160 宽度时的临时宏名。
#define GX610_160_1920_PANEL_50HZ_DPI_CONFIG(px_format)  \
    GX610_140_1920_PANEL_50HZ_DPI_CONFIG(px_format)

// ============================================================================
// 📋 初始化命令结构体
// ============================================================================

/**
 * @brief 🔧 GX610 LCD 初始化命令结构体
 */
typedef struct {
    uint8_t cmd;            // 📝 命令字节
    uint8_t data[64];       // 📝 数据字节数组
    uint8_t data_bytes;     // 📝 数据字节数
    uint16_t delay_ms;      // ⏱️ 命令后延时 (毫秒)
} gx610_lcd_init_cmd_t;

// ============================================================================
// 🔧 厂商配置结构体
// ============================================================================

/**
 * @brief 🔧 GX610 MIPI 配置
 */
typedef struct {
    esp_lcd_dsi_bus_handle_t dsi_bus;           // 📡 MIPI DSI 总线句柄
    const esp_lcd_dpi_panel_config_t *dpi_config; // 🖥️ DPI 面板配置
    uint8_t lane_num;                           // 📡 数据通道数 (默认 2)
} gx610_mipi_config_t;

/**
 * @brief 🔧 GX610 厂商配置
 */
typedef struct {
    gx610_mipi_config_t mipi_config;         // 📡 MIPI 配置
    const gx610_lcd_init_cmd_t *init_cmds;   // 📋 自定义初始化命令 (可选)
    uint16_t init_cmds_size;                    // 📋 初始化命令数量
    struct {
        unsigned int use_mipi_interface: 1;     // 🔧 使用 MIPI 接口
        unsigned int mirror_by_cmd: 1;          // 🔧 通过命令镜像 (而非 LCD 控制器)
    } flags;
} gx610_vendor_config_t;

// ============================================================================
// 🚀 API 函数
// ============================================================================

/**
 * @brief 🔧 创建 GX610 LCD 面板
 *
 * @param[in] io LCD 面板 IO 句柄
 * @param[in] panel_dev_config 面板设备配置
 * @param[out] ret_panel 返回的面板句柄
 * @return
 *      - ESP_OK: ✅ 成功
 *      - ESP_ERR_INVALID_ARG: ❌ 参数无效
 *      - ESP_ERR_NO_MEM: ❌ 内存不足
 *      - ESP_FAIL: ❌ 其他错误
 */
esp_err_t esp_lcd_new_panel_gx610(const esp_lcd_panel_io_handle_t io,
                                      const esp_lcd_panel_dev_config_t *panel_dev_config,
                                      esp_lcd_panel_handle_t *ret_panel);

/**
 * @brief 🔧 获取 GX610 内部的 DPI 面板句柄
 * @note 用于 LVGL 等需要直接访问 DPI 面板的场景
 *
 * @param[in] panel GX610 面板句柄
 * @return DPI 面板句柄，如果不存在则返回 NULL
 */
esp_lcd_panel_handle_t esp_lcd_gx610_get_dpi_panel(esp_lcd_panel_handle_t panel);

#ifdef __cplusplus
}
#endif
