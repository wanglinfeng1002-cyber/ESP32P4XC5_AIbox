// -*- coding: utf-8 -*-
// GX070R-40MT-A1：使用 FL5893 厂家初始化表，适配 P4 双通道 DSI。

#include "lcd_panel.h"

#include "driver/gpio.h"
#include "lcd_touch_gt911.h"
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

static const char *TAG = "fl5893";
static esp_ldo_channel_handle_t s_phy_ldo;
static gpio_num_t s_tp_irq = GPIO_NUM_NC;

#define FL5893_H_RES 1080
#define FL5893_V_RES 1080
#define FL5893_DPI_MHZ 60
#define FL5893_LANE_MBPS 720
#define FL5893_ESC_CLK_DIV 6 // 720 Mbps 的 Lane 字节时钟 90 MHz / 6 = 15 MHz（标称）
#define FL5893_HSA 6
#define FL5893_HBP 18
#define FL5893_HFP 24
#define FL5893_VSA 4
#define FL5893_VBP 16
#define FL5893_VFP 255
#define FL5893_2LANE_REG 0x33 // 页 8 寄存器 0x20：双通道、EoTp 开启

// 默认仅在视频启动前回读一次，分阶段彩条诊断按需启用。
#ifndef FL5893_BRINGUP_DIAG
#define FL5893_BRINGUP_DIAG 0
#endif

typedef struct {
    uint8_t address;
    uint8_t value;
} fl5893_register_t;

// 厂家 TM_7inch_1080x1080_DG+ZG_FL5893 20250729 表，原始通道值 0x13 为四通道。
static const fl5893_register_t s_init_registers[] = {
    // 禁止重载
    {0x00, 0x68}, {0x0F, 0xAA},
    // 寄存器页 0
    {0x00, 0x08}, {0x01, 0x00}, {0x02, 0x00}, {0x03, 0x67}, {0x04, 0x10}, {0x05, 0x40},
    {0x06, 0x38}, {0x07, 0x40}, {0x08, 0x0E}, {0x09, 0x14}, {0x0A, 0xFF}, {0x0B, 0x18},
    {0x0C, 0x18}, {0x0D, 0xAA}, {0x0E, 0x00}, {0x0F, 0x00}, {0x10, 0x4E}, {0x11, 0xFF},
    {0x12, 0x00}, {0x13, 0x00}, {0x14, 0x60}, {0x15, 0x46}, {0x16, 0x80}, {0x17, 0x00},
    {0x18, 0x80}, {0x19, 0x00}, {0x1A, 0x80}, {0x1B, 0x00}, {0x1C, 0x24}, {0x1D, 0x09},
    {0x1E, 0x18}, {0x1F, 0x00}, {0x20, 0x47}, {0x21, 0x00}, {0x22, 0x00}, {0x23, 0x00},
    // 寄存器页 1
    {0x00, 0x18}, {0x01, 0x66}, {0x02, 0x02}, {0x03, 0x45}, {0x04, 0xCA}, {0x05, 0x24},
    {0x06, 0x18}, {0x07, 0x79}, {0x08, 0xB6}, {0x09, 0x00}, {0x0A, 0x7D}, {0x0B, 0x40},
    {0x0C, 0x91}, {0x0D, 0x24}, {0x0E, 0x50}, {0x0F, 0x00}, {0x10, 0x0A}, {0x11, 0x00},
    {0x12, 0x00}, {0x13, 0x00}, {0x14, 0x00}, {0x15, 0x00}, {0x16, 0x00}, {0x17, 0x04},
    {0x18, 0x10}, {0x19, 0x40}, {0x1A, 0xC1}, {0x1B, 0x00}, {0x1C, 0x00}, {0x1D, 0x4F},
    {0x1E, 0x07}, {0x1F, 0x63}, {0x20, 0xFF}, {0x21, 0x20}, {0x22, 0x2D}, {0x23, 0x2F},
    {0x24, 0x01}, {0x25, 0x04}, {0x26, 0x00}, {0x27, 0x63}, {0x28, 0xFF}, {0x29, 0x00},
    {0x2A, 0x00}, {0x2B, 0x3C}, {0x2C, 0x00}, {0x2D, 0x0E}, {0x2E, 0x00}, {0x2F, 0x37},
    {0x30, 0x00}, {0x31, 0x1E}, {0x32, 0x10}, {0x33, 0x0F},
    // 寄存器页 1
    {0x46, 0xC0}, {0x47, 0x00}, {0x48, 0x05}, {0x49, 0x42}, {0x4A, 0x02}, {0x4B, 0x20},
    {0x4C, 0x82}, {0x4D, 0x02}, {0x4E, 0x02}, {0x4F, 0x5A}, {0x50, 0x15}, {0x51, 0xC1},
    {0x52, 0x05},
    // 寄存器页 2
    {0x00, 0x28}, {0x01, 0x00}, {0x02, 0x00}, {0x03, 0x00}, {0x04, 0x40}, {0x05, 0x00},
    {0x06, 0x6A}, {0x07, 0x00}, {0x08, 0x8B}, {0x09, 0x00}, {0x0A, 0xA7}, {0x0B, 0x00},
    {0x0C, 0xF9}, {0x0D, 0x01}, {0x0E, 0x34}, {0x0F, 0x01}, {0x10, 0x62}, {0x11, 0x01},
    {0x12, 0xAB}, {0x13, 0x01}, {0x14, 0xE9}, {0x15, 0x02}, {0x16, 0x24}, {0x17, 0x02},
    {0x18, 0x6A}, {0x19, 0x02}, {0x1A, 0x97}, {0x1B, 0x02}, {0x1C, 0xD5}, {0x1D, 0x03},
    {0x1E, 0x34}, {0x1F, 0x03}, {0x20, 0x58}, {0x21, 0x03}, {0x22, 0x88}, {0x23, 0x03},
    {0x24, 0xCB}, {0x25, 0x03}, {0x26, 0xFC},
    // 寄存器页 3
    {0x00, 0x38}, {0x01, 0x00}, {0x02, 0x00}, {0x03, 0x00}, {0x04, 0x40}, {0x05, 0x00},
    {0x06, 0x6A}, {0x07, 0x00}, {0x08, 0x8B}, {0x09, 0x00}, {0x0A, 0xA7}, {0x0B, 0x00},
    {0x0C, 0xF9}, {0x0D, 0x01}, {0x0E, 0x34}, {0x0F, 0x01}, {0x10, 0x62}, {0x11, 0x01},
    {0x12, 0xAB}, {0x13, 0x01}, {0x14, 0xE9}, {0x15, 0x02}, {0x16, 0x24}, {0x17, 0x02},
    {0x18, 0x6A}, {0x19, 0x02}, {0x1A, 0x97}, {0x1B, 0x02}, {0x1C, 0xD5}, {0x1D, 0x03},
    {0x1E, 0x34}, {0x1F, 0x03}, {0x20, 0x58}, {0x21, 0x03}, {0x22, 0x88}, {0x23, 0x03},
    {0x24, 0xCB}, {0x25, 0x03}, {0x26, 0xFC},
    // 寄存器页 4
    {0x00, 0x48}, {0x01, 0x00}, {0x02, 0x00}, {0x03, 0x00}, {0x04, 0x40}, {0x05, 0x00},
    {0x06, 0x6A}, {0x07, 0x00}, {0x08, 0x8B}, {0x09, 0x00}, {0x0A, 0xA7}, {0x0B, 0x00},
    {0x0C, 0xF9}, {0x0D, 0x01}, {0x0E, 0x34}, {0x0F, 0x01}, {0x10, 0x62}, {0x11, 0x01},
    {0x12, 0xAB}, {0x13, 0x01}, {0x14, 0xE9}, {0x15, 0x02}, {0x16, 0x24}, {0x17, 0x02},
    {0x18, 0x6A}, {0x19, 0x02}, {0x1A, 0x97}, {0x1B, 0x02}, {0x1C, 0xD5}, {0x1D, 0x03},
    {0x1E, 0x34}, {0x1F, 0x03}, {0x20, 0x58}, {0x21, 0x03}, {0x22, 0x88}, {0x23, 0x03},
    {0x24, 0xCB}, {0x25, 0x03}, {0x26, 0xFC},
    // 寄存器页 5
    {0x00, 0x58}, {0x01, 0x00}, {0x02, 0xD9}, {0x03, 0xD6}, {0x04, 0x5F}, {0x05, 0xD1},
    {0x06, 0x54}, {0x07, 0x57}, {0x08, 0x41}, {0x09, 0x81}, {0x0A, 0x36}, {0x0B, 0xB6},
    {0x0C, 0xDD}, {0x0D, 0xAC}, {0x0E, 0xFF}, {0x0F, 0xFF}, {0x10, 0xFF}, {0x11, 0x68},
    {0x12, 0x00}, {0x13, 0x0A}, {0x14, 0x0A}, {0x15, 0x18}, {0x16, 0x06}, {0x17, 0x00},
    {0x18, 0x03}, {0x19, 0x05}, {0x1A, 0x69}, {0x1B, 0xD8}, {0x1C, 0x3C}, {0x1D, 0x00},
    {0x1E, 0x1E}, {0x1F, 0x10}, {0x20, 0x00}, {0x21, 0x00}, {0x22, 0x00}, {0x23, 0x00},
    {0x24, 0x00}, {0x25, 0x00}, {0x26, 0x00}, {0x27, 0x00}, {0x28, 0x00}, {0x29, 0x0A},
    {0x2A, 0x0A}, {0x2B, 0xAA}, {0x2C, 0x01}, {0x2D, 0x22}, {0x2E, 0x00}, {0x30, 0xCA},
    {0x31, 0x00}, {0x32, 0x00},
    // 寄存器页 7
    {0x00, 0x78}, {0x01, 0x00}, {0x02, 0x98}, {0x03, 0xC6}, {0x04, 0x5E}, {0x05, 0x90},
    {0x06, 0x44}, {0x07, 0x56}, {0x08, 0x00}, {0x09, 0x81}, {0x0A, 0x36}, {0x0B, 0xB6},
    {0x0C, 0xDD}, {0x0D, 0xAC}, {0x0E, 0xFF}, {0x0F, 0xFF}, {0x10, 0xFF}, {0x11, 0x68},
    {0x12, 0x00}, {0x13, 0xDD}, {0x14, 0x00}, {0x15, 0xDD}, {0x16, 0x11}, {0x17, 0x2D},
    {0x18, 0x2E}, {0x19, 0xAD}, {0x1A, 0x4C}, {0x1B, 0x43}, {0x1C, 0x04}, {0x1D, 0x10},
    {0x1E, 0x33}, {0x1F, 0x33}, {0x20, 0x00}, {0x21, 0x00}, {0x22, 0x00}, {0x23, 0x03},
    {0x24, 0x03}, {0x25, 0xB4}, {0x26, 0x44}, {0x27, 0xD2}, {0x28, 0x0F}, {0x29, 0x84},
    // 寄存器页 8
    {0x00, 0x88}, {0x09, 0xFF}, {0x0D, 0x18}, {0x20, 0x13}, {0x21, 0x28}, {0x22, 0x02},
    {0x23, 0x82}, {0x24, 0x33}, {0x25, 0x03}, {0x26, 0x14}, {0x27, 0x86}, {0x28, 0xFF},
    // AC7922AF 实测写 0x2B=0xA0 会在退睡后失去回读；P4 首轮亦保留复位值 0x21。
    {0x29, 0x00}, {0x2A, 0x00}, {0x2C, 0x30}, {0x2D, 0xAA},
    // 寄存器页 9
    {0x00, 0x98}, {0x01, 0x89}, {0x02, 0x04}, {0x03, 0x09}, {0x04, 0x0B}, {0x05, 0x60},
    {0x06, 0xF1}, {0x07, 0x89}, {0x08, 0x05}, {0x09, 0x80}, {0x0A, 0x00}, {0x0B, 0x00},
    {0x0C, 0x0F}, {0x0D, 0x0F},
    // 寄存器页 A
    {0x00, 0xA8}, {0x01, 0x00}, {0x02, 0x02}, {0x03, 0x04}, {0x04, 0x08}, {0x05, 0x10},
    {0x06, 0x18}, {0x07, 0x00}, {0x08, 0x10}, {0x09, 0x10}, {0x0A, 0x40}, {0x0B, 0x70},
    {0x0C, 0x70}, {0x0D, 0x70}, {0x0E, 0x68}, {0x0F, 0x70}, {0x10, 0x78}, {0x11, 0x7C},
    {0x12, 0x7E}, {0x13, 0x7F}, {0x14, 0x00}, {0x15, 0x02}, {0x16, 0x04}, {0x17, 0x08},
    {0x18, 0x10}, {0x19, 0x18}, {0x1A, 0x00}, {0x1B, 0x10}, {0x1C, 0x10}, {0x1D, 0x40},
    {0x1E, 0x70}, {0x1F, 0x70}, {0x20, 0x70}, {0x21, 0x68}, {0x22, 0x70}, {0x23, 0x78},
    {0x24, 0x7C}, {0x25, 0x7E}, {0x26, 0x7F},
};

// ESP-IDF 6.1 的 DBI API 固定发送 DCS，Generic Short Write 需通过 HAL。
// 句柄前缀按本版 esp_lcd/dsi/mipi_dsi_priv.h，升级 IDF 时须复核。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} fl5893_dsi_bus_prefix_t;

_Static_assert(sizeof(s_init_registers) / sizeof(s_init_registers[0]) == 381, "FL5893 厂家表跳过页 8 待机控制后应有 381 条");

static void fl5893_log_host(mipi_dsi_hal_context_t *hal, const char *stage)
{
    ESP_LOGI(TAG, "%s：PHY_STATUS=0x%08lX INT_ST0=0x%08lX INT_ST1=0x%08lX CMD_PKT_STATUS=0x%08lX",
             stage, (unsigned long)hal->host->phy_status.val,
             (unsigned long)hal->host->int_st0.val, (unsigned long)hal->host->int_st1.val,
             (unsigned long)hal->host->cmd_pkt_status.val);
}

static void fl5893_apply_host_lp_defaults(mipi_dsi_hal_context_t *hal)
{
    dsi_host_dev_t *host = hal->host;
    mipi_dsi_host_ll_set_escape_clock_division(host, FL5893_ESC_CLK_DIV);
    mipi_dsi_host_ll_enable_cmd_ack(host, false);
    mipi_dsi_host_ll_enable_bta(host, false);
    mipi_dsi_host_ll_enable_tx_eotp(host, false, false);
    mipi_dsi_host_ll_enable_rx_eotp(host, false);
    mipi_dsi_host_ll_enable_video_mode(host, false);
    mipi_dsi_host_ll_set_clock_lane_state(host, MIPI_DSI_LL_CLOCK_LANE_STATE_LP);
    mipi_dsi_host_ll_set_gen_short_wr_speed_mode(host, 2, MIPI_DSI_LL_TRANS_SPEED_LP);
    mipi_dsi_host_ll_set_gen_long_wr_speed_mode(host, MIPI_DSI_LL_TRANS_SPEED_LP);
    mipi_dsi_host_ll_set_dcs_short_wr_speed_mode(host, 0, MIPI_DSI_LL_TRANS_SPEED_LP);
    mipi_dsi_host_ll_set_dcs_short_wr_speed_mode(host, 1, MIPI_DSI_LL_TRANS_SPEED_LP);
    mipi_dsi_host_ll_set_gen_short_rd_speed_mode(host, 1, MIPI_DSI_LL_TRANS_SPEED_LP);
    mipi_dsi_host_ll_set_dcs_short_rd_speed_mode(host, 0, MIPI_DSI_LL_TRANS_SPEED_LP);
    mipi_dsi_host_ll_set_mrps_speed_mode(host, MIPI_DSI_LL_TRANS_SPEED_LP);
}

static esp_err_t fl5893_hw_reset(mipi_dsi_hal_context_t *hal, gpio_num_t reset)
{
    mipi_dsi_host_ll_dpi_set_pattern_type(hal->host, MIPI_DSI_PATTERN_NONE);
    fl5893_apply_host_lp_defaults(hal);
    ESP_RETURN_ON_ERROR(gpio_set_level(reset, 0), TAG, "拉低 FL5893 复位失败");
    vTaskDelay(pdMS_TO_TICKS(2));
    if (s_tp_irq != GPIO_NUM_NC) {
        // 共享 RESET 已拉低；Goodix 在释放复位时由 INT 低电平选择 0x5D。
        ESP_RETURN_ON_ERROR(gpio_set_pull_mode(s_tp_irq, GPIO_FLOATING), TAG, "设置触摸 INT 无上下拉失败");
        ESP_RETURN_ON_ERROR(gpio_set_level(s_tp_irq, 0), TAG, "设置触摸选址电平失败");
        ESP_RETURN_ON_ERROR(gpio_set_direction(s_tp_irq, GPIO_MODE_OUTPUT), TAG, "设置触摸选址输出失败");
    }
    vTaskDelay(pdMS_TO_TICKS(18));
    fl5893_log_host(hal, "释放复位前的主机状态（期望 PHY 锁定、Lane 停止）");
    ESP_RETURN_ON_ERROR(gpio_set_level(reset, 1), TAG, "释放 FL5893 复位失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    if (s_tp_irq != GPIO_NUM_NC) {
        ESP_RETURN_ON_ERROR(gpio_set_direction(s_tp_irq, GPIO_MODE_INPUT), TAG, "释放触摸 INT 失败");
    }
    // 复位释放到退睡的等待仍为 150 ms，不依赖写表耗时。
    vTaskDelay(pdMS_TO_TICKS(140));
    return ESP_OK;
}

static esp_err_t fl5893_wait_cmd_fifo_empty(mipi_dsi_hal_context_t *hal, uint32_t timeout_us)
{
    const int64_t deadline = esp_timer_get_time() + timeout_us;
    while (!mipi_dsi_host_ll_gen_is_cmd_fifo_empty(hal->host)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        esp_rom_delay_us(10);
    }
    return ESP_OK;
}

static esp_err_t fl5893_wait_tx_room(mipi_dsi_hal_context_t *hal, bool needs_payload)
{
    const int64_t deadline = esp_timer_get_time() + 20000;
    while (mipi_dsi_host_ll_gen_is_cmd_fifo_full(hal->host) ||
           (needs_payload && mipi_dsi_host_ll_gen_is_write_fifo_full(hal->host))) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        esp_rom_delay_us(10);
    }
    return ESP_OK;
}

static esp_err_t fl5893_write_reg(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t packet,
                                  uint8_t address, uint8_t value)
{
    const bool long_write = packet == MIPI_DSI_DT_GENERIC_LONG_WRITE;
    ESP_RETURN_ON_ERROR(fl5893_wait_tx_room(hal, long_write), TAG,
                        "FL5893 写入 0x%02X=0x%02X 等待 FIFO 超时", address, value);
    if (long_write) {
        const uint8_t payload[] = {address, value};
        mipi_dsi_hal_host_gen_write_long_packet(hal, 0, packet, payload, sizeof(payload));
    } else {
        mipi_dsi_hal_host_gen_write_short_packet(hal, 0, packet, ((uint16_t)value << 8) | address);
    }
    return ESP_OK;
}

static esp_err_t fl5893_write_table(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t packet)
{
    for (size_t i = 0; i < sizeof(s_init_registers) / sizeof(s_init_registers[0]); ++i) {
        ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, s_init_registers[i].address, s_init_registers[i].value),
                            TAG, "发送 FL5893 厂家表失败，序号 %u", (unsigned)i);
    }
    ESP_RETURN_ON_ERROR(fl5893_wait_cmd_fifo_empty(hal, 100000), TAG, "等待 FL5893 厂家表排空超时");
    ESP_LOGI(TAG, "已从主机发出 FL5893 初始化表（%u 条，包类型 0x%02X）",
             (unsigned)(sizeof(s_init_registers) / sizeof(s_init_registers[0])), packet);
    return ESP_OK;
}

static esp_err_t fl5893_send_short(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t packet, uint16_t data)
{
    esp_err_t ret = fl5893_wait_tx_room(hal, false);
    if (ret == ESP_OK) {
        mipi_dsi_hal_host_gen_write_short_packet(hal, 0, packet, data);
    }
    return ret;
}

static esp_err_t fl5893_send_dcs0(mipi_dsi_hal_context_t *hal, uint8_t cmd)
{
    ESP_RETURN_ON_ERROR(fl5893_send_short(hal, MIPI_DSI_DT_DCS_SHORT_WRITE_0, cmd),
                        TAG, "发送 FL5893 DCS 0x%02X 超时", cmd);
    ESP_RETURN_ON_ERROR(fl5893_wait_cmd_fifo_empty(hal, 50000), TAG, "等待 DCS 0x%02X 排空超时", cmd);
    return ESP_OK;
}

#if FL5893_BRINGUP_DIAG
static void fl5893_configure_video(mipi_dsi_hal_context_t *hal, mipi_dsi_video_burst_type_t burst_type,
                                   bool disable_lp, bool force_clk_hs, bool tx_eotp)
{
    dsi_host_dev_t *host = hal->host;
    const bool lp = !disable_lp;
    mipi_dsi_host_ll_enable_tx_eotp(host, tx_eotp, false);
    mipi_dsi_host_ll_dpi_set_video_burst_type(host, burst_type);
    mipi_dsi_host_ll_dpi_enable_lp_horizontal_timing(host, lp, lp);
    mipi_dsi_host_ll_dpi_enable_lp_vertical_timing(host, lp, lp, lp, lp);
    mipi_dsi_host_ll_dpi_enable_lp_command(host, lp);
    mipi_dsi_host_ll_set_lp_largest_cmd_packet_size(host, 4, 16);
    mipi_dsi_host_ll_set_clock_lane_state(host, force_clk_hs ? MIPI_DSI_LL_CLOCK_LANE_STATE_HS
                                                          : MIPI_DSI_LL_CLOCK_LANE_STATE_AUTO);
}
#endif

static esp_err_t fl5893_select_page(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t packet, uint8_t page)
{
    ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, 0x00, page), TAG, "发送页选择 0x%02X 失败", page);
    ESP_RETURN_ON_ERROR(fl5893_wait_cmd_fifo_empty(hal, 50000), TAG, "等待页选择 0x%02X 排空超时", page);
    return ESP_OK;
}

static esp_err_t fl5893_write_page_reg(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t packet,
                                       uint8_t page, uint8_t reg, uint8_t val)
{
    ESP_RETURN_ON_ERROR(fl5893_select_page(hal, packet, page), TAG, "写入 FL5893 寄存器前切页失败");
    ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, reg, val), TAG, "写入 FL5893 页 0x%02X 失败", page);
    ESP_RETURN_ON_ERROR(fl5893_wait_cmd_fifo_empty(hal, 50000), TAG, "等待 FL5893 页 0x%02X 写入排空超时", page);
    return ESP_OK;
}

static bool fl5893_read_response(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t req_type,
                                  uint8_t reg, uint16_t size, uint32_t *out)
{
    dsi_host_dev_t *host = hal->host;
    (void)host->int_st0.val;
    (void)host->int_st1.val;
    fl5893_apply_host_lp_defaults(hal);
    mipi_dsi_host_ll_gen_set_rx_vcid(host, 0);
    mipi_dsi_host_ll_enable_bta(host, true);
    esp_err_t ret = fl5893_send_short(hal, MIPI_DSI_DT_SET_MAXIMUM_RETURN_PKT, size);
    if (ret == ESP_OK) {
        ret = fl5893_send_short(hal, req_type, reg);
    }
    if (ret == ESP_OK) {
        const int64_t deadline = esp_timer_get_time() + 30000;
        while (mipi_dsi_host_ll_gen_is_read_cmd_busy(host) || mipi_dsi_host_ll_gen_is_read_fifo_empty(host)) {
            if (mipi_dsi_host_ll_is_lp_rx_timeout(host) || esp_timer_get_time() >= deadline) {
                ret = ESP_ERR_TIMEOUT;
                break;
            }
            esp_rom_delay_us(10);
        }
    }
    if (ret == ESP_OK) {
        *out = mipi_dsi_host_ll_gen_read_payload_fifo(host);
    } else {
        // ESP-IDF 6.1 HAL 读路径依赖硬件超时；软件超时后复位主机状态机，避免残留 BTA。
        mipi_dsi_host_ll_power_on_off(host, false);
        esp_rom_delay_us(100);
        mipi_dsi_host_ll_power_on_off(host, true);
        vTaskDelay(pdMS_TO_TICKS(2));
        fl5893_apply_host_lp_defaults(hal);
    }
    mipi_dsi_host_ll_enable_bta(host, false);
    // 给相邻的 LP 读事务留出总线换向恢复时间。
    esp_rom_delay_us(100);
    return ret == ESP_OK;
}

static int fl5893_read_u8(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t req_type, uint8_t reg)
{
    uint32_t value;
    return fl5893_read_response(hal, req_type, reg, 1, &value) ? (uint8_t)value : -1;
}

static int fl5893_read_byte(mipi_dsi_hal_context_t *hal, uint8_t reg)
{
    return fl5893_read_u8(hal, MIPI_DSI_DT_GENERIC_READ_REQUEST_1, reg);
}

static int fl5893_read_dcs_byte(mipi_dsi_hal_context_t *hal, uint8_t cmd)
{
    return fl5893_read_u8(hal, MIPI_DSI_DT_DCS_READ_0, cmd);
}

static const char *fl5893_format_byte(int value, char text[3])
{
    if (value < 0) {
        text[0] = '-';
        text[1] = '-';
        text[2] = '\0';
    } else {
        snprintf(text, 3, "%02X", (unsigned)(uint8_t)value);
    }
    return text;
}

static esp_err_t fl5893_verify_lp_state(mipi_dsi_hal_context_t *hal, mipi_dsi_data_type_t packet)
{
    // 按页抽检初始化；不要因诊断读失败而跳过后续视频输出。
    static const struct {
        uint8_t page;
        uint8_t reg;
        uint8_t expected;
    } checks[] = {
        {0x68, 0x0F, 0xAA},
        {0x08, 0x04, 0x10}, {0x08, 0x05, 0x40}, {0x08, 0x06, 0x38},
        {0x08, 0x07, 0x40}, {0x08, 0x08, 0x0E}, {0x08, 0x09, 0x14},
        {0x08, 0x0A, 0xFF}, {0x08, 0x0B, 0x18}, {0x08, 0x0C, 0x18},
        {0x18, 0x01, 0x66}, {0x18, 0x46, 0xC0},
        {0x28, 0x04, 0x40}, {0x28, 0x26, 0xFC},
        {0x38, 0x26, 0xFC}, {0x48, 0x26, 0xFC},
        {0x58, 0x02, 0xD9}, {0x58, 0x11, 0x68},
        {0x78, 0x18, 0x2E}, {0x78, 0x25, 0xB4},
        {0x88, 0x20, FL5893_2LANE_REG}, {0x88, 0x21, 0x28}, {0x88, 0x2B, 0x21},
        {0x98, 0x01, 0x89}, {0xA8, 0x26, 0x7F},
    };
    unsigned mismatch = 0, unread = 0;
    uint8_t current_page = 0;
    bool page_selected = false;
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        if (current_page != checks[i].page) {
            current_page = checks[i].page;
            page_selected = fl5893_select_page(hal, packet, current_page) == ESP_OK;
        }
        const int value = page_selected ? fl5893_read_byte(hal, checks[i].reg) : -1;
        char text[3];
        if (value != checks[i].expected) {
            if (value < 0) {
                ++unread;
            } else {
                ++mismatch;
            }
            ESP_LOGW(TAG, "视频前 LP 抽检：页 %X，%02X=%s（预期 %02X）",
                     current_page >> 4, checks[i].reg, fl5893_format_byte(value, text), checks[i].expected);
        } else if (current_page == 0x88) {
            ESP_LOGI(TAG, "视频前 LP 抽检：页 8，%02X=%02X", checks[i].reg, value);
        }
    }
    const unsigned count = sizeof(checks) / sizeof(checks[0]);
    if (mismatch || unread) {
        ESP_LOGW(TAG, "视频前 LP 抽检：%u 项中 %u 项不符、%u 项未读到；继续尝试视频输出",
                 count, mismatch, unread);
    } else {
        ESP_LOGI(TAG, "视频前 LP 抽检：%u 项均符合预期", count);
    }

    // 即使其它页未读到响应，也在开始视频前恢复页 0。
    ESP_RETURN_ON_ERROR(fl5893_select_page(hal, packet, 0x08), TAG, "LP 回读后恢复页 0 失败");
    const int page = fl5893_read_byte(hal, 0x00);
    const int sig = fl5893_read_byte(hal, 0x29);
    const int low = fl5893_read_byte(hal, 0x2E);
    const int power_state = fl5893_read_byte(hal, 0x2F);
    const int rails = fl5893_read_byte(hal, 0x31);
    const int power = fl5893_read_dcs_byte(hal, 0x0A);
    uint32_t id = 0;
    const bool have_id = fl5893_read_response(hal, MIPI_DSI_DT_DCS_READ_0, 0xA1, 2, &id);
    char p0[8][3];
    ESP_LOGI(TAG, "视频前 LP 回读：页 0：00=%s 29=%s 2E=%s 2F=%s 31=%s；DCS 0A=%s A1=%s %s",
             fl5893_format_byte(page, p0[0]), fl5893_format_byte(sig, p0[1]),
             fl5893_format_byte(low, p0[2]), fl5893_format_byte(power_state, p0[3]),
             fl5893_format_byte(rails, p0[4]), fl5893_format_byte(power, p0[5]),
             fl5893_format_byte(have_id ? (uint8_t)id : -1, p0[6]),
             fl5893_format_byte(have_id ? (uint8_t)(id >> 8) : -1, p0[7]));
    if (power < 0 || !have_id) {
        ESP_LOGW(TAG, "DCS 回读不完整，继续尝试视频输出");
    }
    return ESP_OK;
}

#if FL5893_BRINGUP_DIAG
static bool fl5893_probe_snapshot(mipi_dsi_hal_context_t *hal, const char *label, int64_t t0_us)
{
    const int64_t start = esp_timer_get_time();
    const int page = fl5893_read_byte(hal, 0x00);
    const long read_us = (long)(esp_timer_get_time() - start);
    int sig = -1, low = -1, standby = -1, rails = -1;
    if (page == 0x08) {
        sig = fl5893_read_byte(hal, 0x29);
        low = fl5893_read_byte(hal, 0x2E);
        standby = fl5893_read_byte(hal, 0x2F);
        rails = fl5893_read_byte(hal, 0x31);
    }
    const int power = fl5893_read_dcs_byte(hal, 0x0A);
    char text[6][3];
    ESP_LOGI(TAG, "[%s @+%ldus] R00=%s（耗时 %ldus） R29=%s R2E=%s R2F=%s R31=%s DCS0A=%s",
             label, t0_us > 0 ? (long)(start - t0_us) : 0L, fl5893_format_byte(page, text[0]), read_us,
             fl5893_format_byte(sig, text[1]), fl5893_format_byte(low, text[2]),
             fl5893_format_byte(standby, text[3]), fl5893_format_byte(rails, text[4]),
             fl5893_format_byte(power, text[5]));
    return page >= 0;
}

static void fl5893_wait_until(int64_t deadline)
{
    for (int64_t left; (left = deadline - esp_timer_get_time()) > 0;) {
        if (left > 2000LL * portTICK_PERIOD_MS) {
            vTaskDelay(1);
        } else {
            esp_rom_delay_us((uint32_t)left);
        }
    }
}

static esp_err_t fl5893_run_probes(mipi_dsi_hal_context_t *hal, gpio_num_t reset,
                                   mipi_dsi_data_type_t *normal_packet)
{
    const mipi_dsi_data_type_t gen = MIPI_DSI_DT_GENERIC_SHORT_WRITE_2;
    *normal_packet = gen;
    const struct {
        const char *name;
        const char *description;
        uint16_t ms[5];
        size_t samples;
    } probes[] = {
        {"A1", "厂家升压配置", {0, 2, 10, 50, 150}, 5},
        {"A2", "仅关闭 PFM 升压输出，背光保持关闭", {0, 5, 30, 150}, 4},
        {"A3", "复位默认待机控制", {150}, 1},
    };
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        char label[32];
        ESP_LOGI(TAG, "探针 %s：%s", probes[i].name, probes[i].description);
        ESP_RETURN_ON_ERROR(fl5893_hw_reset(hal, reset), TAG, "唤醒探针复位失败");
        ESP_RETURN_ON_ERROR(fl5893_write_table(hal, gen), TAG, "唤醒探针写表失败");
        ESP_RETURN_ON_ERROR(fl5893_write_page_reg(hal, gen, 0x88, 0x20, 0x23), TAG, "配置双通道失败");
        if (i < 2) {
            ESP_RETURN_ON_ERROR(fl5893_write_page_reg(hal, gen, 0x88, 0x2B, 0xA0),
                                TAG, "写入厂家待机控制对照值失败");
        }
        if (i == 1) {
            // 仅清厂家原值 0x2E 中的 PFM_VSP/VSN_EN；保留电源及保护其余位。
            ESP_RETURN_ON_ERROR(fl5893_write_page_reg(hal, gen, 0x78, 0x18, 0x2E & ~0x0C),
                                TAG, "关闭 PFM 升压对照失败");

        }
        ESP_RETURN_ON_ERROR(fl5893_select_page(hal, gen, 0x08), TAG, "唤醒探针切页失败");
        vTaskDelay(pdMS_TO_TICKS(50));
        snprintf(label, sizeof(label), "%s 退睡前", probes[i].name);
        fl5893_probe_snapshot(hal, label, 0);
        ESP_RETURN_ON_ERROR(fl5893_send_dcs0(hal, LCD_CMD_SLPOUT), TAG, "唤醒探针退睡失败");
        const int64_t t0 = esp_timer_get_time();
        snprintf(label, sizeof(label), "%s 0x11后", probes[i].name);
        for (size_t n = 0; n < probes[i].samples; ++n) {
            fl5893_wait_until(t0 + 1000LL * probes[i].ms[n]);
            if (!fl5893_probe_snapshot(hal, label, t0)) {
                break;
            }
        }
        if (i < 2) {
            ESP_RETURN_ON_ERROR(fl5893_send_dcs0(hal, LCD_CMD_SLPIN), TAG, "唤醒探针恢复睡眠失败");
            const int64_t t1 = esp_timer_get_time();
            vTaskDelay(pdMS_TO_TICKS(200));
            snprintf(label, sizeof(label), "%s 0x10后", probes[i].name);
            fl5893_probe_snapshot(hal, label, t1);
        }
    }
    return ESP_OK;
}

static void fl5893_start_vpg_mode(mipi_dsi_hal_context_t *hal, mipi_dsi_video_burst_type_t burst_type,
                                  bool disable_lp, bool force_clk_hs, bool tx_eotp)
{
    fl5893_configure_video(hal, burst_type, disable_lp, force_clk_hs, tx_eotp);
    mipi_dsi_host_ll_dpi_set_pattern_type(hal->host, MIPI_DSI_PATTERN_BAR_VERTICAL);
    mipi_dsi_host_ll_enable_video_mode(hal->host, true);
}
#endif

static esp_err_t fl5893_send_display_on(mipi_dsi_hal_context_t *hal, uint32_t wake_delay_ms)
{
    ESP_RETURN_ON_ERROR(fl5893_send_dcs0(hal, LCD_CMD_SLPOUT), TAG, "FL5893 退出睡眠失败");
    vTaskDelay(pdMS_TO_TICKS(wake_delay_ms));
    ESP_RETURN_ON_ERROR(fl5893_send_dcs0(hal, LCD_CMD_DISPON), TAG, "开启 FL5893 显示失败");
    return ESP_OK;
}

static esp_err_t fl5893_prepare_stage(mipi_dsi_hal_context_t *hal, gpio_num_t reset, gpio_num_t backlight,
                                      mipi_dsi_data_type_t packet, int page)
{
    ESP_RETURN_ON_ERROR(gpio_set_level(backlight, 0), TAG, "关闭 FL5893 背光失败");
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_RETURN_ON_ERROR(fl5893_hw_reset(hal, reset), TAG, "复位 FL5893 失败");
    ESP_RETURN_ON_ERROR(fl5893_write_table(hal, packet), TAG, "发送 FL5893 厂家表失败");
    if (page >= 0) {
        ESP_RETURN_ON_ERROR(fl5893_select_page(hal, packet, (uint8_t)page), TAG, "设置 FL5893 末页失败");
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    return ESP_OK;
}

#if FL5893_BRINGUP_DIAG
static esp_err_t fl5893_run_stages(mipi_dsi_hal_context_t *hal, gpio_num_t reset, gpio_num_t backlight,
                                   mipi_dsi_data_type_t packet)
{
    const struct {
        uint8_t lane;
        uint8_t bist;
        bool video_first;
        bool video;
        bool disable_lp;
        bool eotp;
        mipi_dsi_video_burst_type_t mode;
        const char *description;
    } stages[] = {
        {0x23, 0x01, false, false, false, false, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES, "静态红色自检，HW_CTRL_XOR=0"},
        {0x23, 0x03, false, true,  false, false, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES, "静态红色自检，HW_CTRL_XOR=1，开视频"},
        {0x23, 0x00, true,  true,  false, false, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES, "先开彩条，退睡后补写双通道"},
        {0x23, 0x00, false, true,  false, false, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES, "双通道，非突发同步脉冲，EoTp 关"},
        {0x33, 0x00, false, true,  true,  true,  MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,     "双通道，突发彩条，EoTp 开"},
        {0x13, 0x00, false, true,  false, true,  MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_EVENTS, "厂家通道值，非突发同步事件，EoTp 开"},
    };
    for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); ++i) {
        const unsigned stage = (unsigned)i + 1;
        ESP_LOGI(TAG, "阶段 %u/6：%s", stage, stages[i].description);
        ESP_RETURN_ON_ERROR(fl5893_prepare_stage(hal, reset, backlight, packet, -1), TAG, "初始化诊断阶段失败");
        if (stages[i].lane != 0x13) {
            ESP_RETURN_ON_ERROR(fl5893_write_page_reg(hal, packet, 0x88, 0x20, stages[i].lane), TAG, "设置通道失败");
        }
        ESP_RETURN_ON_ERROR(fl5893_select_page(hal, packet, 0x08), TAG, "切回页 0 失败");
        if (stages[i].bist) {
            ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, 0x03, 0x07), TAG, "设置白色上电图案失败");
            ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, 0x01, stages[i].bist), TAG, "设置自检失败");
            ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, 0x10, 0x52), TAG, "设置红色自检图案失败");
            ESP_RETURN_ON_ERROR(fl5893_write_reg(hal, packet, 0x11, 0xFF), TAG, "设置自检灰度失败");
            ESP_RETURN_ON_ERROR(fl5893_wait_cmd_fifo_empty(hal, 50000), TAG, "自检写入排空超时");
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        if (stages[i].video_first) {
            fl5893_start_vpg_mode(hal, stages[i].mode, false, true, false);
            vTaskDelay(pdMS_TO_TICKS(50));
            esp_err_t ret = fl5893_send_dcs0(hal, LCD_CMD_SLPOUT);
            if (ret == ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(150));
                ret = fl5893_write_page_reg(hal, packet, 0x88, 0x20, 0x23);
            }
            if (ret == ESP_OK) {
                ret = fl5893_select_page(hal, packet, 0x08);
            }
            if (ret == ESP_OK) {
                ret = fl5893_send_dcs0(hal, LCD_CMD_DISPON);
            }
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "阶段 %u/6：视频消隐期发命令失败：%s；继续下一组", stage, esp_err_to_name(ret));
                continue;
            }
        } else {
            ESP_RETURN_ON_ERROR(fl5893_send_display_on(hal, 150), TAG, "开屏失败");
            if (stages[i].video) {
                if (!stages[i].bist) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
                fl5893_start_vpg_mode(hal, stages[i].mode, stages[i].disable_lp, true, stages[i].eotp);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(stages[i].video ? 200 : 150));
        ESP_RETURN_ON_ERROR(gpio_set_level(backlight, 1), TAG, "开启背光失败");
        fl5893_log_host(hal, "开背光时的主机状态");
        ESP_LOGI(TAG, "阶段 %u/6：观察画面 5 秒", stage);
        vTaskDelay(pdMS_TO_TICKS(5000));
        fl5893_log_host(hal, "本阶段结束时的主机状态");
        if (stages[i].video) {
            fl5893_apply_host_lp_defaults(hal);
        }
        char label[32];
        snprintf(label, sizeof(label), "阶段 %u/6 结束", stage);
        fl5893_probe_snapshot(hal, label, 0);
    }
    return ESP_OK;
}
#endif

static esp_err_t fl5893_lcd_init(gpio_num_t reset, gpio_num_t backlight,
                                 const lcd_touch_pins_t *touch_pins,
                                 esp_lcd_panel_handle_t *out_panel,
                                 esp_lcd_panel_handle_t *out_ctrl,
                                 esp_lcd_panel_io_handle_t *out_io)
{
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "FL5893 面板输出为空");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "FL5893 已初始化");
    esp_err_t ret;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << reset) | (1ULL << backlight),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&pins), TAG, "配置 FL5893 复位和背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(backlight, 0), fail, TAG, "关闭 FL5893 背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(reset, 0), fail, TAG, "拉低 FL5893 复位失败");
    if (touch_pins && touch_pins->rst == reset && GPIO_IS_VALID_OUTPUT_GPIO(touch_pins->irq) &&
            touch_pins->irq != reset && touch_pins->irq != backlight) {
        s_tp_irq = touch_pins->irq;
    }

    const esp_ldo_channel_config_t ldo = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo, &s_phy_ldo), fail, TAG, "启用 DSI PHY 电源失败");
    const esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .phy_clk_src = 0,
        .num_data_lanes = 2,
        .lane_bit_rate_mbps = FL5893_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &bus), fail, TAG, "创建 FL5893 DSI 总线失败");
    const esp_lcd_dbi_io_config_t io_config = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &io_config, &io), fail, TAG, "创建 FL5893 DBI 失败");
    mipi_dsi_hal_context_t *hal = &((fl5893_dsi_bus_prefix_t *)bus)->hal;
    fl5893_apply_host_lp_defaults(hal);

    const esp_lcd_dpi_panel_config_t dpi = {
        // ESP32-P4 默认 PLL_F240M，整数分频 4 得到 60 MHz，标称约 39.3 Hz。
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = FL5893_DPI_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_burst_type = MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES,
        .flags = {.disable_lp = true, .disable_frame_ack = true},
        .video_timing = {
            .h_size = FL5893_H_RES,
            .v_size = FL5893_V_RES,
            .hsync_pulse_width = FL5893_HSA,
            .hsync_back_porch = FL5893_HBP,
            .hsync_front_porch = FL5893_HFP,
            .vsync_pulse_width = FL5893_VSA,
            .vsync_back_porch = FL5893_VBP,
            .vsync_front_porch = FL5893_VFP,
        },
    };
    mipi_dsi_data_type_t normal_packet = MIPI_DSI_DT_GENERIC_SHORT_WRITE_2;
#if FL5893_BRINGUP_DIAG
    ESP_GOTO_ON_ERROR(fl5893_run_probes(hal, reset, &normal_packet), fail, TAG, "FL5893 回读诊断失败");
    // 彩条诊断需要先配置 DPI 时序，但不启动 DMA 帧传输。
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi, &panel), fail, TAG, "创建 FL5893 诊断用 DPI 失败");
    ESP_GOTO_ON_ERROR(fl5893_run_stages(hal, reset, backlight, normal_packet), fail, TAG, "FL5893 自检和彩条诊断失败");
#endif
    ESP_LOGI(TAG, "进入正常显示流程，寄存器写包类型 0x%02X", normal_packet);
    ESP_GOTO_ON_ERROR(fl5893_prepare_stage(hal, reset, backlight, normal_packet, -1),
                      fail, TAG, "FL5893 正常显示初始化失败");
    // FL5893DD v1.0a 第 170 页：覆盖原表的四通道配置，随后回到页 0 发 DCS。
    ESP_GOTO_ON_ERROR(fl5893_write_page_reg(hal, normal_packet, 0x88, 0x20, FL5893_2LANE_REG),
                      fail, TAG, "FL5893 设置双通道失败");
    ESP_GOTO_ON_ERROR(fl5893_select_page(hal, normal_packet, 0x08), fail, TAG, "FL5893 切回页 0 失败");
    ESP_GOTO_ON_ERROR(fl5893_send_display_on(hal, 150), fail, TAG, "FL5893 正常显示开屏失败");
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_GOTO_ON_ERROR(fl5893_verify_lp_state(hal, normal_packet), fail, TAG, "FL5893 视频前切页失败");
#if FL5893_BRINGUP_DIAG
    // 恢复诊断阶段覆盖过的突发模式和消隐设置。
    fl5893_configure_video(hal, dpi.video_burst_type, dpi.flags.disable_lp, true, true);
#else
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi, &panel), fail, TAG, "创建 FL5893 DPI 失败");
#endif
    // IDF 6.1 的 panel_init 会立即启用视频，先设置连续 HS 时钟与 HS TX EoTp。
    mipi_dsi_host_ll_enable_tx_eotp(hal->host, true, false);
    mipi_dsi_host_ll_set_clock_lane_state(hal->host, MIPI_DSI_LL_CLOCK_LANE_STATE_HS);
    // 启动视频前读取命令阶段的中断状态，避免把先前的 LP 回读标志混入视频日志。
    (void)hal->host->int_st0.val;
    (void)hal->host->int_st1.val;
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 FL5893 视频流失败");
    vTaskDelay(pdMS_TO_TICKS(250));
    ESP_GOTO_ON_ERROR(gpio_set_level(backlight, 1), fail, TAG, "开启 FL5893 背光失败");
    fl5893_log_host(hal, "正常显示视频流启动后");
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "GX070R-40MT-A1 初始化完成：1080x1080 RGB888，2 Lane，每 Lane %d Mbps，DPI %d MHz，标称 %.1f Hz",
             FL5893_LANE_MBPS, FL5893_DPI_MHZ,
             (double)FL5893_DPI_MHZ * 1000000.0 /
             ((FL5893_H_RES + FL5893_HSA + FL5893_HBP + FL5893_HFP) *
              (FL5893_V_RES + FL5893_VSA + FL5893_VBP + FL5893_VFP)));
    return ESP_OK;

fail:
    gpio_set_level(backlight, 0);
    gpio_set_level(reset, 0);
    if (s_tp_irq != GPIO_NUM_NC) {
        gpio_set_direction(s_tp_irq, GPIO_MODE_INPUT);
        gpio_set_pull_mode(s_tp_irq, GPIO_FLOATING);
        s_tp_irq = GPIO_NUM_NC;
    }
    if (panel) {
        esp_lcd_panel_del(panel);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (bus) {
        esp_lcd_del_dsi_bus(bus);
    }
    if (s_phy_ldo) {
        esp_ldo_release_channel(s_phy_ldo);
        s_phy_ldo = NULL;
    }
    return ret;
}

static void fl5893_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                uint32_t h_res, uint32_t v_res)
{
    lcd_touch_gt911_attach_ex(disp, pins, h_res, v_res, true, true);
}

const lcd_panel_desc_t lcd_panel_fl5893_7in = {
    .name = "FL5893 GX070R-40MT-A1 7in",
    .video_id = "fl5893_7in",
    .h_res = FL5893_H_RES,
    .v_res = FL5893_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = fl5893_lcd_init,
    .touch_attach = fl5893_touch_attach,
};
