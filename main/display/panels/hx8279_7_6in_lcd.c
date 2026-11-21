// -*- coding: utf-8 -*-
// GX076F-30MB-A1：1200x1200、HX8279-D01、GT911 触摸。
// 参数来源：用户提供的 1200x1200 otp(1).txt（93 条 0x15 DCS Short Write），
// 以及用户明确指定的 Page 0 / B8H=02（2 Lane 配置）。
// 这里只加载易失寄存器，不执行 OTP 编程。
#include "hx8279_7_6in_lcd.h"

#include <inttypes.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "hal/mipi_dsi_host_ll.h"
#include "soc/mipi_dsi_host_struct.h"
#include "lcd_panel.h"
#include "lcd_touch_gt911.h"

static const char *TAG = "hx8279_7_6in";
static esp_ldo_channel_handle_t s_phy_ldo;
static mipi_dsi_hal_context_t *s_dsi_hal;

// ESP-IDF 6.1 的 DSI 总线私有前缀与主机 LL 接口，已核对 esp_lcd/dsi/mipi_dsi_priv.h 及 hal/mipi_dsi_host_ll.h。
// 双联 HX8279-D01（Multi-Drop）需经 LL 关闭命令 BTA 应答、EoTp 发送并等待命令 FIFO 排空；升级 IDF 时必须复核结构体布局与 LL 签名。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} hx8279_dsi_bus_prefix_t;

// 厂家文本 1200x1200 otp(1).txt 全部为 0x15 (DCS 单参数短写)；
// 默认 0 按厂家原始 DCS 0x15 发送，设为 1 可切换 Generic 0x23 对照。
#ifndef HX8279_GENERIC_PARAM_TEST
#define HX8279_GENERIC_PARAM_TEST 0
#endif
// 截图：H total=1480，V total=1680，149.18MHz≈60Hz。
// HX8279-D01 手册上限为 1Gbps/Lane，2 Lane 无法按此时序输出 RGB888/60Hz。
// 厂家参数 Page 3 中 0xBE=0x03（12 相位 GOA）、0xCA=0x42（CKV_DUMMY=2）且保留默认
// 0xD0=0x05/0xD1=0x06（CKV_BLANK=5+6=11H）：按 HX8279-D01 手册第 88~90 页约束，
// 场前肩必须满足 VFP > CKV_DUMMY * GOA_Phase = 24H（即 VFP >= 25），原 VFP=3 会在每帧末尾截断 GOA 时钟。
// 保持 H=1200+88+44+148=1480 与总场高 V=1200+36+10+434=1680 不变（同时满足 VSA+VBP > STV_LEAD=7H），
// 使用 IDF 6.1 默认 240MHz 源的三分频：80MHz≈32.18Hz，配合 1000Mbps Burst 同步脉冲模式。
#define HX8279_DPI_CLK_MHZ 80
#define HX8279_LANE_MBPS   1000
#define HX8279_HSA 44
#define HX8279_HBP 148
#define HX8279_HFP 88
#define HX8279_VSA 10
#define HX8279_VBP 434
#define HX8279_VFP 36
_Static_assert(HX8279_VFP > 2 * 12, "HX8279 12相位 GOA 要求 VFP > CKV_DUMMY(2)*12");
_Static_assert(HX8279_VSA + HX8279_VBP > 7, "HX8279 GOA 要求 VSA+VBP > STV_LEAD(7)");

typedef struct {
    uint8_t cmd;
    uint8_t value;
} hx8279_init_cmd_t;

static const hx8279_init_cmd_t lcd_init_cmds[] = {
    {0xB0, 0x00},
    {0xC2, 0x0B},
    {0xC4, 0x0D},
    {0xC3, 0x03},
    {0xC5, 0x01},
    {0xBD, 0x4E},
    {0xB0, 0x02},
    {0xC0, 0x00},
    {0xC1, 0x10},
    {0xC2, 0x19},
    {0xC3, 0x26},
    {0xC4, 0x20},
    {0xC5, 0x1F},
    {0xC6, 0x19},
    {0xC7, 0x17},
    {0xC8, 0x10},
    {0xC9, 0x1A},
    {0xCA, 0x18},
    {0xCB, 0x18},
    {0xCC, 0x19},
    {0xCD, 0x1D},
    {0xCE, 0x1E},
    {0xCF, 0x20},
    {0xD0, 0x07},
    {0xD1, 0x00},
    {0xD2, 0x00},
    {0xD3, 0x10},
    {0xD4, 0x19},
    {0xD5, 0x26},
    {0xD6, 0x20},
    {0xD7, 0x1F},
    {0xD8, 0x19},
    {0xD9, 0x17},
    {0xDA, 0x18},
    {0xDB, 0x1A},
    {0xDC, 0x18},
    {0xDD, 0x18},
    {0xDE, 0x19},
    {0xDF, 0x1D},
    {0xE0, 0x1E},
    {0xE1, 0x20},
    {0xE2, 0x07},
    {0xB0, 0x01},
    {0xD3, 0x01},
    {0xE7, 0x02},
    {0xD2, 0x05},
    {0xE6, 0x06},
    {0xD1, 0x07},
    {0xE5, 0x08},
    {0xD0, 0x09},
    {0xE4, 0x0A},
    {0xCF, 0x0B},
    {0xE3, 0x0C},
    {0xCE, 0x1B},
    {0xE2, 0x1C},
    {0xCD, 0x1D},
    {0xE1, 0x1E},
    {0xCA, 0x11},
    {0xC9, 0x12},
    {0xDE, 0x11},
    {0xDD, 0x12},
    {0xC8, 0x0D},
    {0xDC, 0x0E},
    {0xC3, 0x0F},
    {0xD7, 0x10},
    {0xC6, 0x00},
    {0xC7, 0x00},
    {0xC4, 0x00},
    {0xC5, 0x00},
    {0xD8, 0x00},
    {0xD9, 0x00},
    {0xDA, 0x00},
    {0xDB, 0x00},
    {0xB0, 0x03},
    {0xBE, 0x03},
    {0xCC, 0x44},
    {0xC8, 0x07},
    {0xC9, 0x05},
    {0xCA, 0x42},
    {0xE4, 0xF0},
    {0xE5, 0x0A},
    {0xDB, 0x01},
    {0xD9, 0x01},
    {0xD4, 0x01},
    {0xD5, 0x00},
    {0xD6, 0x03},
    {0xD7, 0x04},
    {0xD2, 0x04},
    {0xD3, 0x04},
    {0xCF, 0x60},
    {0xCD, 0x3E},
    {0xB0, 0x00},
    {0xB2, 0x70},
};
_Static_assert(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]) == 93, "HX8279 参数条数必须为 93");

static esp_err_t hx8279_wait_cmd_fifo_empty(uint32_t timeout_us)
{
    ESP_RETURN_ON_FALSE(s_dsi_hal && s_dsi_hal->host, ESP_ERR_INVALID_STATE, TAG,
                        "HX8279 DSI 主机句柄未就绪");
    for (uint32_t waited_us = 0; !mipi_dsi_host_ll_gen_is_cmd_fifo_empty(s_dsi_hal->host); waited_us += 10) {
        if (waited_us >= timeout_us) {
            ESP_LOGE(TAG, "等待 HX8279 DSI 命令 FIFO 排空超时（%luus）", (unsigned long)timeout_us);
            return ESP_ERR_TIMEOUT;
        }
        esp_rom_delay_us(10);
    }
    return ESP_OK;
}

static esp_err_t hx8279_write(esp_lcd_panel_io_handle_t io, uint8_t cmd, uint8_t value)
{
#if HX8279_GENERIC_PARAM_TEST
    (void)io;
    ESP_RETURN_ON_FALSE(s_dsi_hal, ESP_ERR_INVALID_STATE, TAG, "HX8279 Generic 接口未就绪");
    mipi_dsi_hal_host_gen_write_short_packet(s_dsi_hal, 0, MIPI_DSI_DT_GENERIC_SHORT_WRITE_2,
                                            ((uint16_t)value << 8) | cmd);
#else
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, cmd, &value, 1), TAG,
                        "HX8279 命令 0x%02X=0x%02X 发送失败", cmd, value);
#endif
    return ESP_OK;
}

static esp_err_t hx8279_send_init(esp_lcd_panel_io_handle_t io, int64_t reset_released_us)
{
    // 先将主从两颗 HX8279-D01 从默认 4 Lane 切至 2 Lane（Page 0 / 0xB8 = 0x02），再加载厂家 93 条原参数。
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB0, 0x00), TAG, "预切 HX8279 Page 0 失败");
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB8, 0x02), TAG, "预设 HX8279 Page 0 B8=02 失败");

    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); ++i) {
        ESP_RETURN_ON_ERROR(hx8279_write(io, lcd_init_cmds[i].cmd, lcd_init_cmds[i].value),
                            TAG, "加载 HX8279 原始参数失败，序号=%u", (unsigned)i);
    }
    // 复核确认 Page 0 的 0xB8 = 0x02（不写入不属于 HX8279-D01 的 Page 1 / B7）。
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB0, 0x00), TAG, "恢复 HX8279 Page 0 失败");
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB8, 0x02), TAG, "设置 HX8279 Page 0 B8=02 失败");
    ESP_RETURN_ON_ERROR(hx8279_wait_cmd_fifo_empty(10000), TAG, "等待 HX8279 参数命令排空失败");

    // HX8279-D01 手册第 28/30 页要求：复位拉高后 50ms 内完成 Page 1 (GOA MUX) 与 Page 3 (GOA Timing) 写入。
    // 若因任务抢占偶然超出 50ms，仅告警继续开屏，避免直接断电黑屏。
    const int64_t elapsed_us = esp_timer_get_time() - reset_released_us;
    if (elapsed_us >= 50000) {
        ESP_LOGW(TAG, "⚠️ HX8279 参数写入超出复位后 50ms 建议窗口，耗时=%lldus", (long long)elapsed_us);
    } else {
        ESP_LOGI(TAG, "✅ HX8279 93条原始参数与 Page0/B8=02 排空完成：距复位释放 %lldus（小于50ms窗口，寄存器=%s）",
                 (long long)elapsed_us, HX8279_GENERIC_PARAM_TEST ? "Generic 0x23" : "DCS 0x15");
    }

    // HX8279-D01 手册第 82/83 页：TCON Sleep = (DCS 0x10/0x11) AND (0xB2[6])，TCON DISP = (DCS 0x28/0x29) XOR (0xB3[7])；
    // 厂家参数末尾 0xB2=0x70 置位 SLEEP=1，仍需在复位释放满 120ms 后发送 0x11 与 0x29 解锁正常显示。
    const int64_t now_before_slpout_us = esp_timer_get_time() - reset_released_us;
    const int64_t remain_before_slpout_ms = (120000 - now_before_slpout_us + 999) / 1000;
    if (remain_before_slpout_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(remain_before_slpout_ms));
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_SLPOUT, NULL, 0),
                        TAG, "HX8279 退出睡眠失败");
    ESP_RETURN_ON_ERROR(hx8279_wait_cmd_fifo_empty(10000), TAG, "等待 HX8279 退出睡眠排空失败");
    vTaskDelay(pdMS_TO_TICKS(130));
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_DISPON, NULL, 0),
                        TAG, "HX8279 开启显示失败");
    ESP_RETURN_ON_ERROR(hx8279_wait_cmd_fifo_empty(10000), TAG, "等待 HX8279 开启显示排空失败");
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

static void hx8279_log_dsi_errors(const char *stage)
{
    const uint32_t status0 = s_dsi_hal->host->int_st0.val;
    const uint32_t status1 = s_dsi_hal->host->int_st1.val;
    ESP_LOGI(TAG, "📊 DSI 主机采样（%s）：INT_ST0=0x%08lX，INT_ST1=0x%08lX",
             stage, (unsigned long)status0, (unsigned long)status1);
}

static esp_err_t hx8279_lcd_init(gpio_num_t rst, gpio_num_t bl,
                                const lcd_touch_pins_t *touch_pins,
                                esp_lcd_panel_handle_t *out_panel,
                                esp_lcd_panel_handle_t *out_ctrl,
                                esp_lcd_panel_io_handle_t *out_io)
{
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "面板输出参数为空");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "HX8279 已初始化");
    *out_panel = NULL;
    if (out_ctrl) *out_ctrl = NULL;
    if (out_io) *out_io = NULL;
    esp_err_t ret = ESP_OK;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    const bool strap_tp_irq = touch_pins && touch_pins->irq != GPIO_NUM_NC &&
                              touch_pins->irq != rst && touch_pins->irq != bl;
    uint64_t out_mask = (1ULL << rst) | (1ULL << bl);
    if (strap_tp_irq) {
        out_mask |= (1ULL << touch_pins->irq);
    }
    const gpio_config_t gpio_cfg = {
        .pin_bit_mask = out_mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&gpio_cfg), TAG, "配置 HX8279 复位与背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 0), fail, TAG, "关闭 HX8279 背光失败");
    if (strap_tp_irq) {
        // GT911 与 LCD 共享 GPIO26 复位：在 RESETB 上升沿保持 INT 低电平，锁定主 I2C 地址 0x5D。
        ESP_GOTO_ON_ERROR(gpio_set_level(touch_pins->irq, 0), fail, TAG, "拉低 GT911 INT 选址脚失败");
    }
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 0), fail, TAG, "拉低 HX8279 复位失败");
    const esp_ldo_channel_config_t ldo_cfg = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), fail, TAG,
                      "申请 DSI PHY 电源失败");
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = 2,
        // IDF 6.1 用 0 按芯片修订选择 PHY 参考时钟，兼容本仓库 v1.x/v3.x 配置。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = HX8279_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), fail, TAG, "创建 HX8279 DSI 总线失败");
    s_dsi_hal = &((hx8279_dsi_bus_prefix_t *)bus)->hal;
    const esp_lcd_dbi_io_config_t io_cfg = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &io_cfg, &io), fail, TAG, "创建 HX8279 DBI IO 失败");
    // 1200RGB 由主从两颗 HX8279-D01 并联挂在同一 2-Lane MIPI 总线（手册第 20/32/39/114 页 Multi-Drop），
    // 且 Page 5 / 0xB1[3] (R_EoTpEN) 默认为 0：必须关闭主机命令 BTA 请求、总线反向与 EoTp 发送，避免双芯同时抢占 Lane 0。
    mipi_dsi_host_ll_enable_cmd_ack(s_dsi_hal->host, false);
    mipi_dsi_host_ll_enable_bta(s_dsi_hal->host, false);
    mipi_dsi_host_ll_enable_tx_eotp(s_dsi_hal->host, false, false);
    vTaskDelay(pdMS_TO_TICKS(20));
    const int64_t reset_released_us = esp_timer_get_time();
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 1), fail, TAG, "释放 HX8279 复位失败");
    // HX8279-D01 手册要求 RESETB 拉高 >6ms 后发送初始化序列，且 50ms 内完成 GOA 写入；
    // 同时 10ms 后释放 TP_INT 为浮空输入，满足 GT911 上升沿选址窗口（5ms~50ms）。
    vTaskDelay(pdMS_TO_TICKS(10));
    if (strap_tp_irq) {
        const gpio_config_t irq_in_cfg = {
            .pin_bit_mask = 1ULL << touch_pins->irq,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&irq_in_cfg), fail, TAG, "恢复 GT911 INT 输入模式失败");
    }
    ESP_GOTO_ON_ERROR(hx8279_send_init(io, reset_released_us), fail, TAG, "HX8279 初始化命令失败");
    hx8279_log_dsi_errors("开启视频前");
    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = HX8279_DPI_CLK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        // 80MHz(960Mbps像素流) 配 1000Mbps Lane 需采用 Burst 模式填充余量，避免非突发 FIFO 失配。
        .video_burst_type = MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,
        .flags = {
            .disable_lp = true,
            // 禁止每帧末尾发起 BTA 应答请求，防止双芯 Multi-Drop 与全程 HS 模式冲突。
            .disable_frame_ack = true,
        },
        .video_timing = {
            .h_size = HX8279_7_6IN_H_RES,
            .v_size = HX8279_7_6IN_V_RES,
            .hsync_pulse_width = HX8279_HSA,
            .hsync_back_porch = HX8279_HBP,
            .hsync_front_porch = HX8279_HFP,
            .vsync_pulse_width = HX8279_VSA,
            .vsync_back_porch = HX8279_VBP,
            .vsync_front_porch = HX8279_VFP,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi_cfg, &panel), fail, TAG, "创建 HX8279 DPI 面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 HX8279 视频流失败");
    // HX8279-D01 手册第 28/30 页 Figure 5.5/5.7：内部 VCL/VGL/VGH 与黑场插入依赖 HS 视频帧推进，
    // 最大上电完成时间为 7.0VS（32.18Hz 下约 218ms）；等待 250ms（约 8 帧）后再开启背光。
    vTaskDelay(pdMS_TO_TICKS(250));
    hx8279_log_dsi_errors("正常视频250ms");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 1), fail, TAG, "开启 HX8279 背光失败");
    *out_panel = panel;
    // DPI 句柄用于帧缓冲接口；供应商控制命令经 out_io 发送。
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    ESP_LOGI(TAG, "✅ GX076F-30MB-A1 就绪：1200x1200 RGB888，2 Lane/%dMbps，DPI=%dMHz≈%.2fHz，GT911 触摸",
             HX8279_LANE_MBPS, HX8279_DPI_CLK_MHZ,
             HX8279_DPI_CLK_MHZ * 1000000.0 /
                 ((HX8279_7_6IN_H_RES + HX8279_HSA + HX8279_HBP + HX8279_HFP) *
                  (HX8279_7_6IN_V_RES + HX8279_VSA + HX8279_VBP + HX8279_VFP)));
    return ESP_OK;

fail:
    if (strap_tp_irq) {
        const gpio_config_t irq_in_cfg = {
            .pin_bit_mask = 1ULL << touch_pins->irq,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        (void)gpio_config(&irq_in_cfg);
    }
    gpio_set_level(bl, 0);
    gpio_set_level(rst, 0);
    if (panel) esp_lcd_panel_del(panel);
    if (io) esp_lcd_panel_io_del(io);
    if (bus) esp_lcd_del_dsi_bus(bus);
    s_dsi_hal = NULL;
    if (s_phy_ldo) {
        esp_ldo_release_channel(s_phy_ldo);
        s_phy_ldo = NULL;
    }
    return ret;
}

const lcd_panel_desc_t lcd_panel_hx8279_7_6in = {
    .name = "HX8279 7.6in GX076F-30MB-A1",
    .video_id = "hx8279_7_6in",
    .h_res = HX8279_7_6IN_H_RES,
    .v_res = HX8279_7_6IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = hx8279_lcd_init,
    .touch_attach = lcd_touch_gt911_attach,
};
