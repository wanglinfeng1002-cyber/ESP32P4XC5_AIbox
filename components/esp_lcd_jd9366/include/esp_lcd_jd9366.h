/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "soc/soc_caps.h"

#if SOC_MIPI_DSI_SUPPORTED
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_mipi_dsi.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief LCD 面板初始化命令。
 *
 */
typedef struct {
    int cmd;                /*<! LCD 命令 */
    const void *data;       /*<! 命令参数缓冲区 */
    size_t data_bytes;      /*<! 参数字节数 */
    unsigned int delay_ms;  /*<! 命令发送后的延时，单位毫秒 */
} jd9366_lcd_init_cmd_t;

/**
 * @brief LCD 面板供应商配置。
 *
 * @note 该结构体需要通过 `esp_lcd_panel_dev_config_t::vendor_config` 传入。
 *
 */
typedef struct {
    const jd9366_lcd_init_cmd_t *init_cmds;         /*!< 初始化命令数组；使用默认序列时设为 NULL。
                                                     *   数组应在函数外声明为 `static const`。
                                                     *   参考源文件中的 `vendor_specific_init_default`。
                                                     */
    uint16_t init_cmds_size;                        /*<! 初始化命令数量 */
    struct {
        esp_lcd_dsi_bus_handle_t dsi_bus;               /*!< MIPI-DSI 总线句柄 */
        const esp_lcd_dpi_panel_config_t *dpi_config;   /*!< MIPI-DPI 面板配置 */
    } mipi_config;
} jd9366_vendor_config_t;

/**
 * @brief 创建 JD9366 LCD 面板。
 *
 * @note 不同模组厂商的初始化序列可能不同，必须以 LCD 供应商资料为准。
 *
 * @param[in]  io LCD 面板 IO 句柄
 * @param[in]  panel_dev_config 通用面板配置
 * @param[out] ret_panel 返回的 LCD 面板句柄
 * @return
 *      - ESP_ERR_INVALID_ARG 参数无效
 *      - ESP_OK 创建成功
 *      - 其他值表示创建失败
 */
esp_err_t esp_lcd_new_panel_jd9366(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *panel_dev_config,
                                   esp_lcd_panel_handle_t *ret_panel);

/**
 * @brief MIPI-DSI 总线配置宏。
 *
 */
#define JD9366_PANEL_BUS_DSI_2CH_CONFIG()                \
    {                                                    \
        .bus_id = 0,                                     \
        .num_data_lanes = 2,                             \
        /* 0 = 按芯片版本选 PHY PLL 参考时钟（v1.x PLL_F20M / P4X v3.x XTAL）； */ \
        /* 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定 PLL_F20M，在 P4X 上会 abort() */ \
        .phy_clk_src = 0, \
        .lane_bit_rate_mbps = 1000,                       \
    }

/**
 * @brief MIPI-DBI 面板 IO 配置宏。
 *
 */
#define JD9366_PANEL_IO_DBI_CONFIG()  \
    {                                 \
        .virtual_channel = 0,         \
        .lcd_cmd_bits = 8,            \
        .lcd_param_bits = 8,          \
    }

/**
 * @brief MIPI DPI 配置宏。
 *
 * @note  refresh_rate = (dpi_clock_freq_mhz * 1000000) / (h_res + hsync_pulse_width + hsync_back_porch + hsync_front_porch)
 *                                                      / (v_res + vsync_pulse_width + vsync_back_porch + vsync_front_porch)
 *
 * @param[in] px_format 面板像素格式
 *
 */
#define JD9366_800_1280_PANEL_60HZ_DPI_CONFIG(px_format) \
    {                                                    \
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,     \
        .dpi_clock_freq_mhz = 80,                        \
        .virtual_channel = 0,                            \
        .pixel_format = px_format,                       \
        .num_fbs = 1,                                    \
        .video_timing = {                                \
            .h_size = 800,                              \
            .v_size = 1280,                               \
            .hsync_back_porch = 28,                     \
            .hsync_pulse_width = 8,                     \
            .hsync_front_porch = 40,                    \
            .vsync_back_porch = 20,                      \
            .vsync_pulse_width = 8,                      \
            .vsync_front_porch = 140,                     \
        },                                               \
        .flags.use_dma2d = true,                         \
    }

#ifdef __cplusplus
}
#endif

#endif
