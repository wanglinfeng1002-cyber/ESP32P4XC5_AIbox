/**
 * @file esp_lcd_gx610.c
 * @brief 🖥️ ESP LCD GX610 MIPI-DSI 驱动实现
 *
 * @note 分辨率: 140x1920, 2 Lane MIPI DSI, 50Hz
 * @note 支持 ESP-IDF v5.3 及以上版本
 *
 * SPDX-FileCopyrightText: 2025
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>
#include <sys/cdefs.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_rom_sys.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_mipi_dsi.h"
#include "driver/gpio.h"
#include "hal/mipi_dsi_hal.h"
#include "hal/mipi_dsi_host_ll.h"

#include "esp_lcd_gx610.h"

static const char *TAG = "gx610";

#define GX610_DSI_CMD_IDLE_TIMEOUT_US 100000
#define GX610_DSI_CMD_GAP_US 200

// ============================================================================
// ⚙️ GX610 默认初始化命令序列
// ============================================================================

#define GX610_INIT_MAX_PARAM_BYTES 5
#define GX610_INIT_CMD_COUNT(cmds) (sizeof(cmds) / sizeof((cmds)[0]))

typedef enum {
    GX610_DSI_PACKET_GENERIC,
    GX610_DSI_PACKET_DCS,
    GX610_DSI_PACKET_DELAY,
} gx610_dsi_packet_t;

typedef struct {
    gx610_dsi_packet_t packet;
    uint8_t cmd;
    uint8_t data[GX610_INIT_MAX_PARAM_BYTES];
    uint8_t data_bytes;
    uint16_t delay_ms;
} gx610_init_cmd_t;

#define GX610_GENERIC_CMD(cmd_, ...)                                             \
    {                                                                            \
        .packet = GX610_DSI_PACKET_GENERIC,                                      \
        .cmd = (cmd_),                                                           \
        .data = {__VA_ARGS__},                                                   \
        .data_bytes = sizeof((uint8_t[]){__VA_ARGS__}),                          \
    }

#define GX610_DCS_CMD(cmd_)                                                      \
    {                                                                            \
        .packet = GX610_DSI_PACKET_DCS,                                          \
        .cmd = (cmd_),                                                           \
    }

#define GX610_DELAY_CMD(delay_ms_)                                               \
    {                                                                            \
        .packet = GX610_DSI_PACKET_DELAY,                                        \
        .delay_ms = (delay_ms_),                                                 \
    }

// esp_lcd_dsi_bus_handle_t 是 IDF 的不透明句柄。GX610 初始化需要 Generic 包类型，
// 当前 esp_lcd_panel_io_dbi 只公开 DCS 写入口，因此这里按 ESP-IDF 5.5.5/6.1 的私有布局
// 取出 HAL 上下文，直接发送 Generic Short/Long Write；升级 IDF 后须复核该布局。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} gx610_dsi_bus_compat_t;

static const gx610_init_cmd_t gx610_init_cmds[] = {
    GX610_GENERIC_CMD(0xee, 0x01),
    GX610_GENERIC_CMD(0xea, 0x07),
    GX610_GENERIC_CMD(0xeb, 0x12),
    GX610_GENERIC_CMD(0x0a, 0x95),
    GX610_GENERIC_CMD(0x05, 0x20),
    GX610_GENERIC_CMD(0x13, 0x94),
    GX610_GENERIC_CMD(0x14, 0x48),
    GX610_GENERIC_CMD(0x15, 0x58),
    GX610_GENERIC_CMD(0x16, 0xc0),
    GX610_GENERIC_CMD(0x17, 0x33),
    GX610_GENERIC_CMD(0x21, 0x01),
    GX610_GENERIC_CMD(0x28, 0x28),
    GX610_GENERIC_CMD(0x29, 0x18),
    GX610_GENERIC_CMD(0x2d, 0x44),
    GX610_GENERIC_CMD(0x2f, 0x03),
    GX610_GENERIC_CMD(0x30, 0x1c),
    GX610_GENERIC_CMD(0x31, 0x60),
    GX610_GENERIC_CMD(0xee, 0x04),
    GX610_GENERIC_CMD(0x00, 0x1d),
    GX610_GENERIC_CMD(0x01, 0x03),
    GX610_GENERIC_CMD(0x02, 0xc0),
    GX610_GENERIC_CMD(0x03, 0x00),
    GX610_GENERIC_CMD(0x04, 0xa0),
    GX610_GENERIC_CMD(0x06, 0x16),
    GX610_GENERIC_CMD(0x07, 0x02),
    GX610_GENERIC_CMD(0x08, 0x25),
    GX610_GENERIC_CMD(0x09, 0x00),
    GX610_GENERIC_CMD(0x0a, 0x06),
    GX610_GENERIC_CMD(0x0b, 0x01),
    GX610_GENERIC_CMD(0x10, 0x0f),
    GX610_GENERIC_CMD(0x11, 0x0c),
    GX610_GENERIC_CMD(0x12, 0x80),
    GX610_GENERIC_CMD(0x20, 0x40),
    GX610_GENERIC_CMD(0x21, 0x05),
    GX610_GENERIC_CMD(0x2a, 0x00),
    GX610_GENERIC_CMD(0xee, 0x02),
    GX610_GENERIC_CMD(0x39, 0x4a),
    GX610_GENERIC_CMD(0x00, 0x00),
    GX610_GENERIC_CMD(0x01, 0x05),
    GX610_GENERIC_CMD(0x02, 0x0e),
    GX610_GENERIC_CMD(0x03, 0x08),
    GX610_GENERIC_CMD(0x04, 0x13),
    GX610_GENERIC_CMD(0x05, 0x2a),
    GX610_GENERIC_CMD(0x06, 0x0a),
    GX610_GENERIC_CMD(0x07, 0x0c),
    GX610_GENERIC_CMD(0x08, 0x0d),
    GX610_GENERIC_CMD(0x09, 0x0c),
    GX610_GENERIC_CMD(0x0a, 0x10),
    GX610_GENERIC_CMD(0x0b, 0x40),
    GX610_GENERIC_CMD(0x0c, 0x12),
    GX610_GENERIC_CMD(0x0d, 0x19),
    GX610_GENERIC_CMD(0x0e, 0x24),
    GX610_GENERIC_CMD(0x0f, 0x29),
    GX610_GENERIC_CMD(0x10, 0x3f),
    GX610_GENERIC_CMD(0x20, 0x00),
    GX610_GENERIC_CMD(0x21, 0x07),
    GX610_GENERIC_CMD(0x22, 0x0f),
    GX610_GENERIC_CMD(0x23, 0x0b),
    GX610_GENERIC_CMD(0x24, 0x15),
    GX610_GENERIC_CMD(0x25, 0x2b),
    GX610_GENERIC_CMD(0x26, 0x0d),
    GX610_GENERIC_CMD(0x27, 0x0f),
    GX610_GENERIC_CMD(0x28, 0x0d),
    GX610_GENERIC_CMD(0x29, 0x0c),
    GX610_GENERIC_CMD(0x2a, 0x11),
    GX610_GENERIC_CMD(0x2b, 0x43),
    GX610_GENERIC_CMD(0x2c, 0x12),
    GX610_GENERIC_CMD(0x2d, 0x19),
    GX610_GENERIC_CMD(0x2e, 0x24),
    GX610_GENERIC_CMD(0x2f, 0x29),
    GX610_GENERIC_CMD(0x30, 0x3f),
    GX610_GENERIC_CMD(0xee, 0x05),
    GX610_GENERIC_CMD(0x00, 0x00, 0x04, 0x15, 0x05, 0x93),
    GX610_GENERIC_CMD(0x05, 0x97, 0x77),
    GX610_GENERIC_CMD(0x07, 0x04, 0x08, 0x00),
    GX610_GENERIC_CMD(0x0d, 0x10),
    GX610_GENERIC_CMD(0x10, 0x08, 0x0c, 0x35, 0x05),
    GX610_GENERIC_CMD(0x19, 0x90, 0x77, 0x02),
    GX610_GENERIC_CMD(0x30, 0x03, 0x02, 0x00, 0x04, 0x05),
    GX610_GENERIC_CMD(0x35, 0xb4, 0x03, 0x02, 0x00, 0x05),
    GX610_GENERIC_CMD(0x3a, 0x05),
    GX610_GENERIC_CMD(0x43, 0x11),
    GX610_GENERIC_CMD(0xee, 0x07),
    GX610_GENERIC_CMD(0x00, 0x3C, 0x07, 0x05, 0x20, 0x20),
    GX610_GENERIC_CMD(0x05, 0xa0, 0xa0, 0x3c, 0x3c, 0x13),
    GX610_GENERIC_CMD(0x0a, 0x13, 0x11, 0x11, 0x17, 0x17),
    GX610_GENERIC_CMD(0x0f, 0x15, 0x15, 0x00, 0x3f, 0x3c),
    GX610_GENERIC_CMD(0x14, 0x3c, 0x3c),
    GX610_GENERIC_CMD(0x20, 0x3C, 0x06, 0x04, 0x20, 0x20),
    GX610_GENERIC_CMD(0x25, 0xa0, 0xa0, 0x3c, 0x3c, 0x12),
    GX610_GENERIC_CMD(0x2a, 0x12, 0x10, 0x10, 0x16, 0x16),
    GX610_GENERIC_CMD(0x2f, 0x14, 0x14, 0x00, 0x3f, 0x3c),
    GX610_GENERIC_CMD(0x34, 0x3c, 0x3c),
    GX610_GENERIC_CMD(0xee, 0x08),
    GX610_GENERIC_CMD(0x12, 0xdc),
    GX610_GENERIC_CMD(0x13, 0xeb),
    GX610_GENERIC_CMD(0x17, 0x20),
    GX610_GENERIC_CMD(0x18, 0x10),
    GX610_GENERIC_CMD(0x20, 0x00),
    GX610_GENERIC_CMD(0x42, 0xEC),
    GX610_GENERIC_CMD(0x21, 0x2C),
    GX610_GENERIC_CMD(0xee, 0x0f),
    GX610_GENERIC_CMD(0x00, 0x00),
    GX610_GENERIC_CMD(0xea, 0x00, 0x00),
    GX610_GENERIC_CMD(0xee, 0x00),
    GX610_GENERIC_CMD(0x36, 0x01),
    GX610_DCS_CMD(0x11),
    GX610_DELAY_CMD(600),
    GX610_DCS_CMD(0x29),
};

// ============================================================================
// 📦 内部数据结构
// ============================================================================

/**
 * @brief 🔧 GX610 面板上下文
 */
typedef struct {
    esp_lcd_panel_t base;                   // 📦 基础面板结构
    esp_lcd_panel_io_handle_t io;           // 📡 IO 句柄
    esp_lcd_panel_handle_t dpi_panel;       // 🖥️ DPI 面板句柄
    int reset_gpio_num;                     // 🔌 复位 GPIO
    uint8_t madctl_val;                     // 📝 MADCTL 寄存器值
    uint8_t colmod_val;                     // 🎨 颜色模式值
    const gx610_lcd_init_cmd_t *init_cmds; // 📋 初始化命令
    uint16_t init_cmds_size;                // 📋 命令数量
    struct {
        unsigned int reset_level: 1;        // 🔧 复位电平
        unsigned int mirror_by_cmd: 1;      // 🔧 命令镜像
    } flags;
} gx610_panel_t;

// ============================================================================
// 🔧 内部函数声明
// ============================================================================
static esp_err_t panel_gx610_del(esp_lcd_panel_t *panel);
static esp_err_t panel_gx610_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_gx610_init(esp_lcd_panel_t *panel);
static esp_err_t panel_gx610_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end, const void *color_data);
static esp_err_t panel_gx610_invert_color(esp_lcd_panel_t *panel, bool invert_color_data);
static esp_err_t panel_gx610_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_gx610_swap_xy(esp_lcd_panel_t *panel, bool swap_axes);
static esp_err_t panel_gx610_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_gx610_disp_on_off(esp_lcd_panel_t *panel, bool on_off);
static esp_err_t panel_gx610_sleep(esp_lcd_panel_t *panel, bool sleep);
static esp_err_t gx610_dsi_wait_cmd_idle(mipi_dsi_hal_context_t *hal);
static void gx610_dsi_disable_cmd_ack(esp_lcd_dsi_bus_handle_t dsi_bus);
static void gx610_dsi_disable_frame_ack(esp_lcd_dsi_bus_handle_t dsi_bus);


// ============================================================================
// 🚀 公共 API 实现
// ============================================================================

static esp_err_t gx610_dsi_write_cmd(esp_lcd_dsi_bus_handle_t dsi_bus, const gx610_init_cmd_t *cmd)
{
    ESP_RETURN_ON_FALSE(dsi_bus && cmd, ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");

    if (cmd->packet == GX610_DSI_PACKET_DELAY) {
        vTaskDelay(pdMS_TO_TICKS(cmd->delay_ms));
        return ESP_OK;
    }

    gx610_dsi_bus_compat_t *bus = (gx610_dsi_bus_compat_t *)dsi_bus;
    mipi_dsi_hal_context_t *hal = &bus->hal;
    uint16_t header_data = cmd->cmd;

    if (cmd->data_bytes == 1) {
        header_data |= ((uint16_t)cmd->data[0] << 8);
    }

    if (cmd->packet == GX610_DSI_PACKET_DCS) {
        if (cmd->data_bytes == 0) {
            mipi_dsi_hal_host_gen_write_short_packet(hal, 0, MIPI_DSI_DT_DCS_SHORT_WRITE_0, header_data);
        } else if (cmd->data_bytes == 1) {
            mipi_dsi_hal_host_gen_write_short_packet(hal, 0, MIPI_DSI_DT_DCS_SHORT_WRITE_1, header_data);
        } else {
            uint8_t payload[1 + GX610_INIT_MAX_PARAM_BYTES] = {cmd->cmd};
            memcpy(&payload[1], cmd->data, cmd->data_bytes);
            mipi_dsi_hal_host_gen_write_long_packet(hal, 0, MIPI_DSI_DT_DCS_LONG_WRITE,
                                                    payload, 1 + cmd->data_bytes);
        }
        return gx610_dsi_wait_cmd_idle(hal);
    }

    if (cmd->data_bytes == 0) {
        mipi_dsi_hal_host_gen_write_short_packet(hal, 0, MIPI_DSI_DT_GENERIC_SHORT_WRITE_0, header_data);
    } else if (cmd->data_bytes == 1) {
        // 厂家 Generic_Short_Write_1P(addr, val) 在 DSI 层是 2 字节短包:
        // Data0 = addr, Data1 = val，因此必须使用 Generic Short Write 2。
        mipi_dsi_hal_host_gen_write_short_packet(hal, 0, MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, header_data);
    } else {
        uint8_t payload[1 + GX610_INIT_MAX_PARAM_BYTES] = {cmd->cmd};
        memcpy(&payload[1], cmd->data, cmd->data_bytes);
        mipi_dsi_hal_host_gen_write_long_packet(hal, 0, MIPI_DSI_DT_GENERIC_LONG_WRITE,
                                                payload, 1 + cmd->data_bytes);
    }

    return gx610_dsi_wait_cmd_idle(hal);
}

static esp_err_t gx610_dsi_wait_cmd_idle(mipi_dsi_hal_context_t *hal)
{
    uint32_t timeout_us = GX610_DSI_CMD_IDLE_TIMEOUT_US;
    while ((!mipi_dsi_host_ll_gen_is_cmd_fifo_empty(hal->host) ||
            !mipi_dsi_host_ll_gen_is_write_fifo_empty(hal->host)) &&
           timeout_us > 0) {
        esp_rom_delay_us(1);
        timeout_us--;
    }

    ESP_RETURN_ON_FALSE(timeout_us > 0, ESP_ERR_TIMEOUT, TAG,
                        "❌ 等待 DSI 命令 FIFO 空闲超时");
    esp_rom_delay_us(GX610_DSI_CMD_GAP_US);
    return ESP_OK;
}

static void gx610_dsi_disable_cmd_ack(esp_lcd_dsi_bus_handle_t dsi_bus)
{
    gx610_dsi_bus_compat_t *bus = (gx610_dsi_bus_compat_t *)dsi_bus;
    mipi_dsi_host_ll_enable_cmd_ack(bus->hal.host, false);
}

static void gx610_dsi_disable_frame_ack(esp_lcd_dsi_bus_handle_t dsi_bus)
{
    gx610_dsi_bus_compat_t *bus = (gx610_dsi_bus_compat_t *)dsi_bus;
    mipi_dsi_host_ll_dpi_enable_frame_ack(bus->hal.host, false);
}

/**
 * @brief 📡 发送 GX610 默认初始化命令序列
 * @note 必须在 DPI 面板创建之前调用
 */
static esp_err_t gx610_send_init_cmds(esp_lcd_dsi_bus_handle_t dsi_bus)
{
    ESP_LOGI(TAG, "📡 发送 GX610 初始化命令序列...");
    gx610_dsi_disable_cmd_ack(dsi_bus);
    ESP_LOGI(TAG, "📡 已关闭 DSI 命令 ACK，按厂家初始化序列直接写入");

    for (size_t i = 0; i < GX610_INIT_CMD_COUNT(gx610_init_cmds); i++) {
        ESP_RETURN_ON_ERROR(gx610_dsi_write_cmd(dsi_bus, &gx610_init_cmds[i]),
                            TAG, "❌ 发送 GX610 初始化命令失败");
    }

    ESP_LOGI(TAG, "✅ GX610 初始化命令发送完成");
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_gx610(const esp_lcd_panel_io_handle_t io,
                                      const esp_lcd_panel_dev_config_t *panel_dev_config,
                                      esp_lcd_panel_handle_t *ret_panel)
{
    ESP_RETURN_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");

    *ret_panel = NULL;
    esp_err_t ret = ESP_OK;
    gx610_panel_t *gx610 = calloc(1, sizeof(gx610_panel_t));
    ESP_RETURN_ON_FALSE(gx610, ESP_ERR_NO_MEM, TAG, "❌ 内存分配失败");

    // 🔧 获取厂商配置
    gx610_vendor_config_t *vendor_config = (gx610_vendor_config_t *)panel_dev_config->vendor_config;

    // 📋 设置初始化命令
    if (vendor_config && vendor_config->init_cmds && vendor_config->init_cmds_size > 0) {
        gx610->init_cmds = vendor_config->init_cmds;
        gx610->init_cmds_size = vendor_config->init_cmds_size;
    } else {
        gx610->init_cmds = NULL;
        gx610->init_cmds_size = 0;
    }

    // 🔧 基础配置
    gx610->io = io;
    gx610->reset_gpio_num = panel_dev_config->reset_gpio_num;
    gx610->flags.reset_level = panel_dev_config->flags.reset_active_high;

    if (vendor_config) {
        gx610->flags.mirror_by_cmd = vendor_config->flags.mirror_by_cmd;
    }

    // 🎨 设置颜色模式
    switch (panel_dev_config->bits_per_pixel) {
    case 16:
        gx610->colmod_val = 0x55;  // RGB565
        break;
    case 18:
        gx610->colmod_val = 0x66;  // RGB666
        break;
    case 24:
    default:
        gx610->colmod_val = 0x77;  // RGB888
        break;
    }

    // 🔧 设置 MADCTL
    gx610->madctl_val = 0;
    switch (panel_dev_config->rgb_ele_order) {
    case LCD_RGB_ELEMENT_ORDER_RGB:
        gx610->madctl_val &= ~(1 << 3);
        break;
    case LCD_RGB_ELEMENT_ORDER_BGR:
        gx610->madctl_val |= (1 << 3);
        break;
    default:
        break;
    }

    // 📦 设置面板操作函数
    gx610->base.del = panel_gx610_del;
    gx610->base.reset = panel_gx610_reset;
    gx610->base.init = panel_gx610_init;
    gx610->base.draw_bitmap = panel_gx610_draw_bitmap;
    gx610->base.invert_color = panel_gx610_invert_color;
    gx610->base.set_gap = panel_gx610_set_gap;
    gx610->base.mirror = panel_gx610_mirror;
    gx610->base.swap_xy = panel_gx610_swap_xy;
    gx610->base.disp_on_off = panel_gx610_disp_on_off;
    gx610->base.disp_sleep = panel_gx610_sleep;

    // 🖥️ 创建 DPI 面板 (如果使用 MIPI 接口)
    // ⚠️ 重要: 必须在创建 DPI 面板之前发送初始化命令！
    // 因为创建 DPI 面板后，MIPI DSI 会进入 Video Mode，无法再发送 DBI 命令
    if (vendor_config && vendor_config->flags.use_mipi_interface) {
        ESP_GOTO_ON_FALSE(vendor_config->mipi_config.dsi_bus, ESP_ERR_INVALID_ARG, err, TAG, "❌ DSI 总线句柄为空");
        ESP_GOTO_ON_FALSE(vendor_config->mipi_config.dpi_config, ESP_ERR_INVALID_ARG, err, TAG, "❌ DPI 配置为空");

        // 📋 在创建 DPI 面板之前发送初始化命令
        if (gx610->init_cmds && gx610->init_cmds_size > 0) {
            // 🔧 使用自定义命令
            ESP_LOGI(TAG, "📋 发送自定义初始化命令 (%d 条)...", gx610->init_cmds_size);
            for (uint16_t i = 0; i < gx610->init_cmds_size; i++) {
                const gx610_lcd_init_cmd_t *cmd = &gx610->init_cmds[i];
                ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, cmd->cmd, cmd->data, cmd->data_bytes),
                                  err, TAG, "GX610 初始化命令 0x%02X 发送失败", cmd->cmd);
                if (cmd->delay_ms > 0) {
                    vTaskDelay(pdMS_TO_TICKS(cmd->delay_ms));
                }
            }
            ESP_LOGI(TAG, "✅ 自定义初始化命令发送完成");
        } else {
            // 📋 使用默认初始化序列
            ESP_GOTO_ON_ERROR(gx610_send_init_cmds(vendor_config->mipi_config.dsi_bus), err, TAG, "❌ 发送初始化命令失败");
        }

        // 🖥️ 现在创建 DPI 面板 (会进入 Video Mode)
        ESP_GOTO_ON_ERROR(
            esp_lcd_new_panel_dpi(vendor_config->mipi_config.dsi_bus,
                                  vendor_config->mipi_config.dpi_config,
                                  &gx610->dpi_panel), err, TAG, "❌ DPI 面板创建失败"
        );
        gx610_dsi_disable_frame_ack(vendor_config->mipi_config.dsi_bus);
        ESP_LOGI(TAG, "📡 已关闭 DSI Video Frame ACK，保持连续视频流");
        ESP_LOGI(TAG, "🖥️ DPI 面板创建成功");
    }

    *ret_panel = &(gx610->base);
    ESP_LOGI(TAG, "✅ GX610 面板创建成功 (%dx%d)", GX610_LCD_H_RES, GX610_LCD_V_RES);

    return ESP_OK;

err:
    if (gx610->dpi_panel) {
        esp_lcd_panel_del(gx610->dpi_panel);
    }
    free(gx610);
    return ret;
}

esp_lcd_panel_handle_t esp_lcd_gx610_get_dpi_panel(esp_lcd_panel_handle_t panel)
{
    if (panel == NULL) {
        return NULL;
    }
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);
    return gx610->dpi_panel;
}

// ============================================================================
// 🔧 内部函数实现
// ============================================================================

static esp_err_t panel_gx610_del(esp_lcd_panel_t *panel)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);

    // 🗑️ 删除 DPI 面板
    if (gx610->dpi_panel) {
        esp_lcd_panel_del(gx610->dpi_panel);
    }

    // 🔌 释放复位 GPIO
    if (gx610->reset_gpio_num >= 0) {
        gpio_reset_pin(gx610->reset_gpio_num);
    }

    free(gx610);
    ESP_LOGI(TAG, "✅ GX610 面板已删除");
    return ESP_OK;
}

static esp_err_t panel_gx610_reset(esp_lcd_panel_t *panel)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);

    // 🔄 硬件复位
    if (gx610->reset_gpio_num >= 0) {
        ESP_LOGI(TAG, "🔄 执行硬件复位...");
        gpio_set_level(gx610->reset_gpio_num, gx610->flags.reset_level);
        vTaskDelay(pdMS_TO_TICKS(50));
        gpio_set_level(gx610->reset_gpio_num, !gx610->flags.reset_level);
        vTaskDelay(pdMS_TO_TICKS(200));
        gpio_set_level(gx610->reset_gpio_num, gx610->flags.reset_level);
        vTaskDelay(pdMS_TO_TICKS(50));
        gpio_set_level(gx610->reset_gpio_num, !gx610->flags.reset_level);
        vTaskDelay(pdMS_TO_TICKS(120));
    } else {
        // 🔄 软件复位
        ESP_LOGI(TAG, "🔄 执行软件复位...");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(gx610->io, LCD_CMD_SWRESET, NULL, 0),
                            TAG, "GX610 软件复位失败");
        vTaskDelay(pdMS_TO_TICKS(170));
    }

    return ESP_OK;
}

static esp_err_t panel_gx610_init(esp_lcd_panel_t *panel)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);

    // 🖥️ 初始化 DPI 面板
    // ⚠️ 注意: 初始化命令已经在 esp_lcd_new_panel_gx610() 中发送了
    // 因为必须在创建 DPI 面板之前发送（MIPI DSI 进入 Video Mode 后无法发送 DBI 命令）
    if (gx610->dpi_panel) {
        ESP_LOGI(TAG, "🖥️ 初始化 DPI 面板...");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_init(gx610->dpi_panel), TAG, "❌ DPI 面板初始化失败");
    }

    ESP_LOGI(TAG, "✅ GX610 初始化完成");
    return ESP_OK;
}

static esp_err_t panel_gx610_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end, const void *color_data)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);

    // 🖥️ 使用 DPI 面板绘制
    if (gx610->dpi_panel) {
        return esp_lcd_panel_draw_bitmap(gx610->dpi_panel, x_start, y_start, x_end, y_end, color_data);
    }

    return ESP_OK;
}

static esp_err_t panel_gx610_invert_color(esp_lcd_panel_t *panel, bool invert_color_data)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);
    int cmd = invert_color_data ? LCD_CMD_INVON : LCD_CMD_INVOFF;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(gx610->io, cmd, NULL, 0), TAG, "❌ 发送命令失败");
    return ESP_OK;
}

static esp_err_t panel_gx610_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    // ⚠️ MIPI DSI DPI 面板不支持硬件镜像，但返回 ESP_OK 避免 LVGL 报错
    // 如需镜像，请使用 LVGL 软件旋转
    if (mirror_x || mirror_y) {
        ESP_LOGW(TAG, "⚠️ mirror 不支持硬件实现，请使用软件旋转");
    }
    return ESP_OK;
}

static esp_err_t panel_gx610_swap_xy(esp_lcd_panel_t *panel, bool swap_axes)
{
    // ⚠️ MIPI DSI DPI 面板不支持硬件 swap_xy，但返回 ESP_OK 避免 LVGL 报错
    // 如需旋转，请使用 LVGL 软件旋转
    if (swap_axes) {
        ESP_LOGW(TAG, "⚠️ swap_xy 不支持硬件实现，请使用软件旋转");
    }
    return ESP_OK;
}

static esp_err_t panel_gx610_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);

    if (gx610->dpi_panel) {
        return esp_lcd_panel_set_gap(gx610->dpi_panel, x_gap, y_gap);
    }

    ESP_LOGW(TAG, "⚠️ set_gap 不支持");
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t panel_gx610_disp_on_off(esp_lcd_panel_t *panel, bool on_off)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);
    int cmd = on_off ? LCD_CMD_DISPON : LCD_CMD_DISPOFF;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(gx610->io, cmd, NULL, 0), TAG, "❌ 发送命令失败");
    ESP_LOGI(TAG, "🖥️ 显示 %s", on_off ? "开启" : "关闭");
    return ESP_OK;
}

static esp_err_t panel_gx610_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    gx610_panel_t *gx610 = __containerof(panel, gx610_panel_t, base);
    int cmd = sleep ? LCD_CMD_SLPIN : LCD_CMD_SLPOUT;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(gx610->io, cmd, NULL, 0), TAG, "❌ 发送命令失败");
    vTaskDelay(pdMS_TO_TICKS(sleep ? 5 : 120));
    ESP_LOGI(TAG, "😴 睡眠模式 %s", sleep ? "进入" : "退出");
    return ESP_OK;
}
