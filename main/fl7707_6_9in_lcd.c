// -*- coding: utf-8 -*-
// FL7707-G5 6.9 寸 280x1424 MIPI-DSI 长条屏（海量视界 HL070BFW8639ANT，a-Si，无触摸）。
// 初始化序列来自厂家 "6.9 N80-2000_code_.txt"，规格来自 "HL070BFW8639ANT_Spec V1.0"。
// FL7707-G5 与 FL7707N/FL7703 同族（0xB9 F1 12 87 解锁后走 DCS 长写），用 esp_lcd_st7703 组件下发。
//
// 2026-10-12 实物点亮，三个关键点：
//   1. 2 Lane：模组为 4 Lane，P4 只有 2 Lane，0xBA 首字节写 0x31（厂家确认）。
//      ⚠️ 实测执行 0x11 退出睡眠后 0xBA 首字节会被重新载入为 OTP 默认 0x33（4 Lane），
//      面板按 4 Lane 解析视频导致全黑（连 DCS 0x23 全像素点亮都不亮，但 ID/0x0A 回读正常）。
//      因此在 0x11 之后重新解锁并补写 0xBA，再 0x29。
//   2. 裁切屏：IC 每行按 600 像素扫描（厂家 Width 600），面板只保留第 0～279 列（DSI 硬件彩条实测），
//      DPI 每行发 600 像素，LVGL 按 280×1424 绘制，由 lcd_display 写到帧缓冲第 0 列起。
//   3. 时序取厂家 HSA/HBP/HFP=30/60/40、VSA/VBP/VFP=3/15/15；DPI 60MHz 约 56Hz，RGB565，2 Lane 750Mbps。
//
// 诊断开关见下方 FL7707_6_9IN_DSI_READBACK（厂家寄存器回读与 0xBA 写法探测）与
// FL7707_6_9IN_TEST_PATTERN（DSI 硬件彩条），默认关闭。

#include "fl7707_6_9in_lcd.h"

#include <inttypes.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_st7703.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "lvgl.h"
#include "soc/mipi_dsi_host_reg.h"
#include "soc/soc.h"

#include "lcd_panel.h"

// 🧪 点屏诊断开关：
//   DSI_READBACK=1 → 复位后读 ID、初始化后读电源/显示状态，确认命令通道与厂家序列是否生效
//   TEST_PATTERN=1 → DSI Host 硬件彩条，绕过 framebuffer 与 LVGL，只验证视频链路与时序
#ifndef FL7707_6_9IN_DSI_READBACK
#define FL7707_6_9IN_DSI_READBACK  0
#endif
#ifndef FL7707_6_9IN_TEST_PATTERN
#define FL7707_6_9IN_TEST_PATTERN  0   // 1 = 竖彩条，2 = 竖/横彩条每 10 秒交替
#endif
//   ALL_PIXEL_ON=1 → DCS 0x23 让面板内部全白，区分"面板没驱动起来"和"视频没进来"
#ifndef FL7707_6_9IN_ALL_PIXEL_ON
#define FL7707_6_9IN_ALL_PIXEL_ON  0
#endif

static const char *TAG = "fl7707_6_9in";

// ============ MIPI DSI PHY 供电（内部 LDO，与其他屏一致）============
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

#define LCD_BIT_PER_PIXEL               16
#define FL7707_6_9IN_DPI_CLK_MHZ        60
#define FL7707_6_9IN_LANE_RATE_MBPS     750

// 厂家 .txt 的前后肩定义（Width 600 / Height 1424）
#define FL7707_6_9IN_HSA                30
#define FL7707_6_9IN_HBP                60
#define FL7707_6_9IN_HFP                40
#define FL7707_6_9IN_VSA                3
#define FL7707_6_9IN_VBP                15
#define FL7707_6_9IN_VFP                15
#define FL7707_6_9IN_H_TOTAL (FL7707_6_9IN_DPI_H_RES + FL7707_6_9IN_HSA + FL7707_6_9IN_HBP + FL7707_6_9IN_HFP)
#define FL7707_6_9IN_V_TOTAL (FL7707_6_9IN_V_RES + FL7707_6_9IN_VSA + FL7707_6_9IN_VBP + FL7707_6_9IN_VFP)

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

#if FL7707_6_9IN_DSI_READBACK
// 与 jd9365tn_9_3in_lcd.c 相同：IDF 未公开 Generic Long Write，按私有 DSI 总线对象前缀取 HAL。
// 依赖 ESP-IDF 私有布局（6.1 验证），升级 IDF 时需复核 components/esp_lcd/dsi/mipi_dsi_priv.h。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} fl7707_dsi_bus_prefix_t;

static void fl7707_generic_long_write(esp_lcd_dsi_bus_handle_t dsi_bus, uint8_t cmd,
                                      const uint8_t *data, size_t data_bytes)
{
    uint8_t payload[64] = {cmd};
    memcpy(payload + 1, data, data_bytes);
    mipi_dsi_hal_host_gen_write_long_packet(&((fl7707_dsi_bus_prefix_t *)dsi_bus)->hal, 0,
                                            MIPI_DSI_DT_GENERIC_LONG_WRITE, payload, data_bytes + 1);
}

#if FL7707_6_9IN_TEST_PATTERN == 2
static void fl7707_pattern_cycle_task(void *arg)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)arg;
    while (true) {
        esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL);
        ESP_LOGW(TAG, "🧪 当前：竖彩条（沿每行 600 像素分 8 段）");
        vTaskDelay(pdMS_TO_TICKS(10000));
        esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_HORIZONTAL);
        ESP_LOGW(TAG, "🧪 当前：横彩条（沿 1424 行分 8 段）");
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
#endif

static void fl7707_log_ba(esp_lcd_panel_io_handle_t io, const char *step)
{
    uint8_t v[4] = {0};
    esp_err_t rr = esp_lcd_panel_io_rx_param(io, 0xBA, v, sizeof(v));
    ESP_LOGW(TAG, "🧪 BA 探测[%s]：读回 %02X %02X %02X %02X（%s）%s", step, v[0], v[1], v[2], v[3],
             esp_err_to_name(rr), v[0] == 0x31 ? "✅ 已是 2 Lane" : "❌ 仍非 0x31");
}
#endif

// ------------------------------------------------------------------
// 初始化序列：厂家 "6.9 N80-2000_code_.txt" 逐条移植，0xBA 首字节按厂家确认改 0x31（2 Lane），
// 并在 0x11 退出睡眠后补写 0xBA（见文件头说明）。
// ------------------------------------------------------------------
static const st7703_lcd_init_cmd_t fl7707_6_9in_init_cmds[] = {
    {0xB9, (uint8_t[]){0xF1, 0x12, 0x87}, 3, 0},
    {0xB2, (uint8_t[]){0x64, 0x05, 0x78}, 3, 0},
    // SET RGB
    {0xB3, (uint8_t[]){0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00}, 10, 0},
    {0xB4, (uint8_t[]){0x80}, 1, 0},                    // Panel Inversion
    {0xB5, (uint8_t[]){0x0D, 0x0D}, 2, 0},              // BGP: vref / nvref
    {0xB6, (uint8_t[]){0x6B, 0x6B}, 2, 0},              // VCOM: F_VCOM / B_VCOM
    {0xB8, (uint8_t[]){0x26, 0x22, 0xF0, 0x13}, 4, 0},  // ECP
    // SET DSI：首字节 0x31 = 2 lane（厂家原文 0x33 是 4 lane，P4 只有 2 lane）
    {0xBA, (uint8_t[]){0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x44, 0x25, 0x00, 0x91, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37}, 27, 0},
    {0xBC, (uint8_t[]){0x47}, 1, 0},                    // VDC
    {0xBF, (uint8_t[]){0x02, 0x10, 0x00, 0x80, 0x04}, 5, 0},   // PCR
    {0xC0, (uint8_t[]){0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x73, 0x00}, 9, 0},   // SCR
    // POWER VGH/VGL
    {0xC1, (uint8_t[]){0x75, 0x00, 0x32, 0x32, 0x99, 0xF4, 0x77, 0x77, 0xCC, 0xCC, 0xFF, 0xFF, 0x11, 0x11,
                       0x00, 0x00, 0x32}, 17, 0},
    // VOUT 3.3V 输出与 TE 屏蔽条件
    {0xC7, (uint8_t[]){0xB8, 0x00, 0x0A, 0x10, 0x01, 0x09, 0x00, 0x00, 0xED, 0xC5, 0x00, 0xA5}, 12, 0},
    {0xC8, (uint8_t[]){0x10, 0x40, 0x1E, 0x03}, 4, 0},
    // Set Panel 扫描方向：0x0B 正扫（厂家原文值），0x07 为反扫；需与 0xE9/0xEA 的 GIP 表成套更换。
    {0xCC, (uint8_t[]){0x0B}, 1, 0},
    // Gamma 2.2（正负极性各 17 段）
    {0xE0, (uint8_t[]){0x00, 0x05, 0x09, 0x2D, 0x3D, 0x3F, 0x3E, 0x38, 0x05, 0x0A, 0x0E, 0x12, 0x14, 0x12,
                       0x13, 0x11, 0x1A, 0x00, 0x05, 0x09, 0x2D, 0x3D, 0x3F, 0x3E, 0x38, 0x05, 0x0A, 0x0E,
                       0x12, 0x14, 0x12, 0x13, 0x11, 0x1A}, 34, 0},
    {0xE1, (uint8_t[]){0x11, 0x11, 0x91, 0x00, 0x00, 0x00, 0x00}, 7, 0},
    // Set EQ
    {0xE3, (uint8_t[]){0x07, 0x07, 0x0B, 0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x04, 0xC0, 0x10}, 14, 0},
    // Set GIP
    {0xE9, (uint8_t[]){0xC8, 0x10, 0x07, 0x05, 0x96, 0xB0, 0x81, 0x12, 0x31, 0x23, 0x6F, 0x86, 0xB0, 0x81,
                       0x47, 0x08, 0x00, 0x06, 0x81, 0x00, 0x06, 0x00, 0x00, 0x06, 0x81, 0x00, 0x06, 0x00,
                       0x11, 0x35, 0x7A, 0xB9, 0x84, 0xF8, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x00, 0x24, 0x6A, 0xB9, 0x84, 0xF8, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 63, 0},
    // Set GIP2
    {0xEA, (uint8_t[]){0x96, 0x12, 0x01, 0x01, 0x00, 0x96, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x06, 0x42, 0x0A, 0xB9, 0x8F, 0x48, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x17, 0x53, 0x1A, 0xB9, 0x8F, 0x48, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x23, 0x10, 0x00, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x05, 0xAA, 0x00, 0x00, 0x40, 0xD0, 0x81, 0x40, 0xD0, 0x81,
                       0x00}, 61, 0},
    {0xEF, (uint8_t[]){0xFF, 0xFF, 0x01}, 3, 0},
    {0x11, (uint8_t[]){0x00}, 0, 250},                  // Sleep Out
    // 实测：退出睡眠后 0xBA 首字节被重新载入为 0x33（OTP 默认 4 Lane），此前写的 0x31 失效，
    // 面板按 4 Lane 解析视频导致全黑。退出睡眠后重新解锁并补写 2 Lane 配置。
    {0xB9, (uint8_t[]){0xF1, 0x12, 0x87}, 3, 0},
    {0xBA, (uint8_t[]){0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x44, 0x25, 0x00, 0x91, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37}, 27, 10},
    {0x29, (uint8_t[]){0x00}, 0, 50},                   // Display On
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t fl7707_6_9in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                  const lcd_touch_pins_t *touch_pins,
                                  esp_lcd_panel_handle_t *out_panel,
                                  esp_lcd_panel_handle_t *out_ctrl,
                                  esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本屏无触摸
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光先关，等面板初始化完再开，避免上电花屏
    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "背光脚配置失败");
    gpio_set_level(pin_bl, 0);

    // 1. 启用 DSI PHY 电源（内部 LDO）
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), TAG, "申请 DSI PHY LDO 失败");
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    // 2. DSI 总线
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = ST7703_PANEL_BUS_DSI_2CH_CONFIG();
    bus_config.lane_bit_rate_mbps = FL7707_6_9IN_LANE_RATE_MBPS;
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps",
             bus_config.num_data_lanes, FL7707_6_9IN_LANE_RATE_MBPS);

    // 3. DBI 命令接口（下发厂家序列用）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = ST7703_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（来自厂家 .txt 的 Width/Height 与前后肩定义）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = FL7707_6_9IN_DPI_CLK_MHZ,
        .virtual_channel = 0,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        // 视频循环使用三缓冲，避免复用旧缓冲的两个刷新周期占满 30 FPS 帧间隔。
        .num_fbs = 3,
        .video_timing = {
            .h_size = FL7707_6_9IN_DPI_H_RES,
            .v_size = FL7707_6_9IN_V_RES,
            .hsync_pulse_width = FL7707_6_9IN_HSA,
            .hsync_back_porch  = FL7707_6_9IN_HBP,
            .hsync_front_porch = FL7707_6_9IN_HFP,
            .vsync_pulse_width = FL7707_6_9IN_VSA,
            .vsync_back_porch  = FL7707_6_9IN_VBP,
            .vsync_front_porch = FL7707_6_9IN_VFP,
        },
    };

    // 5. 创建面板（与点亮过的驱动一致，用 ST7703 组件喂本屏命令表）
    st7703_vendor_config_t vendor_config = {
        .init_cmds = fl7707_6_9in_init_cmds,
        .init_cmds_size = sizeof(fl7707_6_9in_init_cmds) / sizeof(fl7707_6_9in_init_cmds[0]),
        .flags = { .use_mipi_interface = 1 },
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
        },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7703(io, &lcd_dev_config, &panel), TAG, "新建 FL7707 6.9 寸面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");

#if FL7707_6_9IN_DSI_READBACK
    // ID 回读成功只说明 LP 命令通道通，不代表 HS 视频或面板模拟电源正常。
    {
        uint8_t id[3] = {0};
        esp_err_t rd = esp_lcd_panel_io_rx_param(io, 0x04, id, sizeof(id));   // RDDID
        if (rd == ESP_OK) {
            ESP_LOGW(TAG, "🔍 面板 ID(0x04) = %02X %02X %02X", id[0], id[1], id[2]);
        } else {
            ESP_LOGW(TAG, "🔍 面板 ID 读取失败：%s（DSI LP 链路可能不通）", esp_err_to_name(rd));
        }
    }
#endif

#if FL7707_6_9IN_DSI_READBACK
    // 🧪 厂家寄存器回读发现：DCS 长写的 0xBA(0x31…) 不生效（读回 0x33，面板仍是 4 Lane），
    //    其余厂家寄存器均生效。这里换几种写法逐个试，并读回确认。
    {
        static const uint8_t ba_2lane[] = {0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00,
                                           0x00, 0x00, 0x00, 0x44, 0x25, 0x00, 0x91, 0x0A, 0x00, 0x00, 0x01,
                                           0x4F, 0x01, 0x00, 0x00, 0x37};
        static const uint8_t unlock[] = {0xF1, 0x12, 0x87};
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0xB9, unlock, sizeof(unlock)), TAG, "B9 解锁失败");
        fl7707_log_ba(io, "复位后");
        const uint8_t one = 0x31;
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0xBA, &one, 1), TAG, "BA 单参数写失败");
        fl7707_log_ba(io, "DCS 单参数");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0xBA, ba_2lane, sizeof(ba_2lane)), TAG, "BA 长写失败");
        fl7707_log_ba(io, "DCS 长写 27 字节");
        fl7707_generic_long_write(dsi_bus, 0xBA, ba_2lane, sizeof(ba_2lane));
        fl7707_log_ba(io, "Generic 长写 27 字节");
        fl7707_generic_long_write(dsi_bus, 0xB9, unlock, sizeof(unlock));
        fl7707_generic_long_write(dsi_bus, 0xBA, ba_2lane, sizeof(ba_2lane));
        fl7707_log_ba(io, "Generic 解锁 + Generic 长写");
    }
#endif

    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");

#if FL7707_6_9IN_DSI_READBACK
    {
        // IDF 的 DSI 短包读会把 Host 切到命令模式且不恢复，读完必须还原，否则视频流停止。
        // 依赖 P4 私有寄存器 MODE_CFG（ESP-IDF 6.1 验证），升级 IDF 后需复核。
        const uint32_t saved_mode = REG_GET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE);
        uint8_t pm = 0, dm = 0, pf = 0;
        esp_err_t r1 = esp_lcd_panel_io_rx_param(io, 0x0A, &pm, 1);   // RDDPM
        esp_err_t r2 = esp_lcd_panel_io_rx_param(io, 0x0D, &dm, 1);   // RDDIM
        esp_err_t r3 = esp_lcd_panel_io_rx_param(io, 0x0C, &pf, 1);   // RDDCOLMOD
        // 标准寄存器正常不能证明厂家长包已生效：逐条读回关键厂家寄存器与写入值对比。
        // 若读回全是复位值，说明 DCS 长写被丢弃，需改用 Generic 长写。
        static const struct { uint8_t cmd; uint8_t len; uint8_t expect[4]; } vregs[] = {
            {0xB2, 3, {0x64, 0x05, 0x78}},
            {0xB6, 2, {0x6B, 0x6B}},
            {0xB8, 4, {0x26, 0x22, 0xF0, 0x13}},
            {0xBA, 4, {0x31, 0x81, 0x05, 0xF9}},
            {0xC1, 4, {0x75, 0x00, 0x32, 0x32}},
            {0xCC, 1, {0x0B}},
        };
        for (size_t i = 0; i < sizeof(vregs) / sizeof(vregs[0]); i++) {
            uint8_t v[4] = {0};
            esp_err_t rr = esp_lcd_panel_io_rx_param(io, vregs[i].cmd, v, vregs[i].len);
            bool match = (rr == ESP_OK);
            for (int k = 0; k < vregs[i].len; k++) {
                match = match && (v[k] == vregs[i].expect[k]);
            }
            ESP_LOGW(TAG, "🔍 厂家寄存器 0x%02X 读回 %02X %02X %02X %02X（%s，期望前 %d 字节 %02X %02X %02X %02X）%s",
                     vregs[i].cmd, v[0], v[1], v[2], v[3], esp_err_to_name(rr), vregs[i].len,
                     vregs[i].expect[0], vregs[i].expect[1], vregs[i].expect[2], vregs[i].expect[3],
                     match ? "✅ 一致" : "❌ 不一致");
        }
        REG_SET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE, saved_mode);
        ESP_LOGW(TAG, "🔍 电源模式(0x0A)=0x%02X(%s，bit4=睡眠退出 bit2=显示开) 显示模式(0x0D)=0x%02X(%s) 像素格式(0x0C)=0x%02X(%s)",
                 pm, esp_err_to_name(r1), dm, esp_err_to_name(r2), pf, esp_err_to_name(r3));
    }
#endif

    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

#if FL7707_6_9IN_TEST_PATTERN == 1
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL), TAG,
                        "开启硬件彩条失败");
    ESP_LOGW(TAG, "🧪 已启用 DSI 硬件竖彩条（FL7707_6_9IN_TEST_PATTERN=1），LVGL 画面不会显示");
#elif FL7707_6_9IN_TEST_PATTERN == 2
    // 竖彩条：沿每行 600 像素分 8 段（每段 75 像素）；横彩条：沿 1424 行分 8 段（每段 178 行）。
    // 两张照片即可确定面板对 DSI 行/列的映射方向与可见区位置。
    xTaskCreate(fl7707_pattern_cycle_task, "fl7707_pat", 3072, panel, 3, NULL);
#endif

#if FL7707_6_9IN_ALL_PIXEL_ON
    // DCS 0x23 全像素点亮：面板内部直接驱动全白，与 DSI 视频流无关。
    // 白屏 → 面板源/栅驱动正常，问题在视频输入；仍黑 → 面板初始化（电源/GIP）本身没驱动起来。
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x23, NULL, 0), TAG, "发送全像素点亮失败");
    ESP_LOGW(TAG, "🧪 已发送 DCS 0x23 全像素点亮（FL7707_6_9IN_ALL_PIXEL_ON=1），正常应为全白");
#endif

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // ST7703 驱动直接返回底层 DPI 面板句柄（仅覆写其操作函数），绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ FL7707 6.9 寸 MIPI LCD 初始化完成（%dx%d, RGB565, DPI %dMHz≈%dHz）",
             FL7707_6_9IN_H_RES, FL7707_6_9IN_V_RES, FL7707_6_9IN_DPI_CLK_MHZ,
             (FL7707_6_9IN_DPI_CLK_MHZ * 1000000) / (FL7707_6_9IN_H_TOTAL * FL7707_6_9IN_V_TOTAL));
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_fl7707_6_9in = {
    .video_id = "fl7707_6_9in",
    .name = "FL7707 6.9in",
    .h_res = FL7707_6_9IN_H_RES,
    .v_res = FL7707_6_9IN_V_RES,
    .dpi_h_res = FL7707_6_9IN_DPI_H_RES,
    .dpi_x_offset = FL7707_6_9IN_DPI_X_OFFSET,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = fl7707_6_9in_lcd_init,
    .touch_attach = NULL,
};
