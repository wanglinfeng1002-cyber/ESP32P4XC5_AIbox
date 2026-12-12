// 海量视界 HL034BHD8893ANT，3.4 寸圆屏，JD9365DA-H3，无触摸。
#include "hl034bhd8893ant_lcd.h"

#include "esp_clk_tree.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "hal/mipi_dsi_host_ll.h"

static const char *TAG = "HL034";
static esp_ldo_channel_handle_t s_phy_ldo;
static volatile uint32_t s_frames;
static volatile uint32_t s_first_us, s_last_us;

// 《3.4-JD9365DA  4lane.txt》共 194 条有效 Generic 写入。P4 仅接 D0/D1，
// 按同芯片双通道配置将第 0 页 0x80 从 0x03 改为 0x01。
// 第 1 页 0x80 是 Gamma 数据，保留 0x31。第 2 页重复选页也按原顺序发送。
static const uint8_t init_regs[][2] = {
    // 第 0 页
    {0xE0, 0x00}, {0xE1, 0x93}, {0xE2, 0x65}, {0xE3, 0xF8}, {0x80, 0x01},
    // 第 1 页
    {0xE0, 0x01}, {0x00, 0x00}, {0x01, 0x41}, {0x03, 0x10}, {0x04, 0x44},
    {0x17, 0x00}, {0x18, 0xD0}, {0x19, 0x00}, {0x1A, 0x00}, {0x1B, 0xD0},
    {0x1C, 0x00}, {0x24, 0xFE}, {0x35, 0x26}, {0x37, 0x09}, {0x38, 0x04},
    {0x39, 0x08}, {0x3A, 0x0A}, {0x3C, 0x78}, {0x3D, 0xFF}, {0x3E, 0xFF},
    {0x3F, 0xFF}, {0x40, 0x00}, {0x41, 0x64}, {0x42, 0xC7}, {0x43, 0x18},
    {0x44, 0x0B}, {0x45, 0x14}, {0x55, 0x02}, {0x57, 0x49}, {0x59, 0x0A},
    {0x5A, 0x1B}, {0x5B, 0x19}, {0x5D, 0x7F}, {0x5E, 0x56}, {0x5F, 0x43},
    {0x60, 0x37}, {0x61, 0x33}, {0x62, 0x25}, {0x63, 0x2A}, {0x64, 0x16},
    {0x65, 0x30}, {0x66, 0x2F}, {0x67, 0x32}, {0x68, 0x53}, {0x69, 0x43},
    {0x6A, 0x4C}, {0x6B, 0x40}, {0x6C, 0x3D}, {0x6D, 0x31}, {0x6E, 0x20},
    {0x6F, 0x0F}, {0x70, 0x7F}, {0x71, 0x56}, {0x72, 0x43}, {0x73, 0x37},
    {0x74, 0x33}, {0x75, 0x25}, {0x76, 0x2A}, {0x77, 0x16}, {0x78, 0x30},
    {0x79, 0x2F}, {0x7A, 0x32}, {0x7B, 0x53}, {0x7C, 0x43}, {0x7D, 0x4C},
    {0x7E, 0x40}, {0x7F, 0x3D}, {0x80, 0x31}, {0x81, 0x20}, {0x82, 0x0F},
    // 第 2 页
    {0xE0, 0x02}, {0x00, 0x5F}, {0x01, 0x5F}, {0x02, 0x5E}, {0x03, 0x5E},
    {0x04, 0x50}, {0x05, 0x48}, {0x06, 0x48}, {0x07, 0x4A}, {0x08, 0x4A},
    {0x09, 0x44}, {0x0A, 0x44}, {0x0B, 0x46}, {0x0C, 0x46}, {0x0D, 0x5F},
    {0x0E, 0x5F}, {0x0F, 0x57}, {0x10, 0x57}, {0x11, 0x77}, {0x12, 0x77},
    {0x13, 0x40}, {0x14, 0x42}, {0x15, 0x5F}, {0x16, 0x5F}, {0x17, 0x5F},
    {0x18, 0x5E}, {0x19, 0x5E}, {0x1A, 0x50}, {0x1B, 0x49}, {0x1C, 0x49},
    {0x1D, 0x4B}, {0x1E, 0x4B}, {0x1F, 0x45}, {0x20, 0x45}, {0x21, 0x47},
    {0x22, 0x47}, {0x23, 0x5F}, {0x24, 0x5F}, {0x25, 0x57}, {0x26, 0x57},
    {0x27, 0x77}, {0x28, 0x77}, {0x29, 0x41}, {0x2A, 0x43}, {0x2B, 0x5F},
    {0x2C, 0x1E}, {0x2D, 0x1E}, {0x2E, 0x1F}, {0x2F, 0x1F}, {0x30, 0x10},
    {0x31, 0x07}, {0x32, 0x07}, {0x33, 0x05}, {0x34, 0x05}, {0x35, 0x0B},
    {0x36, 0x0B}, {0x37, 0x09}, {0x38, 0x09}, {0x39, 0x1F}, {0x3A, 0x1F},
    {0x3B, 0x17}, {0x3C, 0x17}, {0x3D, 0x17}, {0x3E, 0x17}, {0x3F, 0x03},
    {0x40, 0x01}, {0x41, 0x1F}, {0x42, 0x1E}, {0x43, 0x1E}, {0x44, 0x1F},
    {0x45, 0x1F}, {0x46, 0x10}, {0x47, 0x06}, {0x48, 0x06}, {0x49, 0x04},
    {0x4A, 0x04}, {0x4B, 0x0A}, {0x4C, 0x0A}, {0x4D, 0x08}, {0x4E, 0x08},
    {0x4F, 0x1F}, {0x50, 0x1F}, {0x51, 0x17}, {0x52, 0x17}, {0x53, 0x17},
    {0x54, 0x17}, {0x55, 0x02}, {0x56, 0x00}, {0x57, 0x1F},
    // 第 2 页
    {0xE0, 0x02}, {0x58, 0x40}, {0x59, 0x00}, {0x5A, 0x00}, {0x5B, 0x30},
    {0x5C, 0x01}, {0x5D, 0x30}, {0x5E, 0x01}, {0x5F, 0x02}, {0x60, 0x30},
    {0x61, 0x03}, {0x62, 0x04}, {0x63, 0x04}, {0x64, 0xA6}, {0x65, 0x43},
    {0x66, 0x30}, {0x67, 0x73}, {0x68, 0x05}, {0x69, 0x04}, {0x6A, 0x7F},
    {0x6B, 0x08}, {0x6C, 0x00}, {0x6D, 0x04}, {0x6E, 0x04}, {0x6F, 0x88},
    {0x75, 0xD9}, {0x76, 0x00}, {0x77, 0x33}, {0x78, 0x43},
    // 第 0 页
    {0xE0, 0x00},
};

static bool IRAM_ATTR frame_done(esp_lcd_panel_handle_t panel,
                                 esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    const uint32_t now = (uint32_t)esp_timer_get_time();
    if (s_frames == 0) s_first_us = now;
    s_last_us = now;
    s_frames++;
    return false;
}

static void read_status(esp_lcd_panel_io_handle_t io, uint8_t cmd)
{
    uint8_t value = 0;
    esp_err_t ret = esp_lcd_panel_io_rx_param(io, cmd, &value, 1);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "面板回读 0x%02X = 0x%02X", cmd, value);
    } else {
        ESP_LOGW(TAG, "面板 0x%02X 回读失败，继续启动视频流（%s）", cmd, esp_err_to_name(ret));
    }
}

static esp_err_t hl034_init(gpio_num_t rst, gpio_num_t bl, const lcd_touch_pins_t *pins,
                            esp_lcd_panel_handle_t *out_panel, esp_lcd_panel_handle_t *out_ctrl,
                            esp_lcd_panel_io_handle_t *out_io)
{
    (void)pins;
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "面板输出参数为空");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "面板已初始化");
    esp_err_t ret;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;

    const gpio_config_t gpio_cfg = {
        .pin_bit_mask = (1ULL << rst) | (1ULL << bl),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&gpio_cfg), TAG, "配置复位与背光失败");
    ESP_RETURN_ON_ERROR(gpio_set_level(bl, 0), TAG, "关闭背光失败");
    ESP_RETURN_ON_ERROR(gpio_set_level(rst, 0), TAG, "拉低复位失败");

    const esp_ldo_channel_config_t ldo = {.chan_id = 3, .voltage_mv = 2500};
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &s_phy_ldo), TAG, "申请 DSI PHY 电源失败");
    const esp_lcd_dsi_bus_config_t dsi = {
        .bus_id = 0, .num_data_lanes = 2, .phy_clk_src = 0, .lane_bit_rate_mbps = 750,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&dsi, &bus), fail, TAG, "创建 DSI 总线失败");
    const esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), fail, TAG, "创建 DCS 命令口失败");

    // 规格书第 9～10 页：在 LP-11 下复位，释放后等待 120 ms。
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 1), fail, TAG, "释放复位失败");
    vTaskDelay(pdMS_TO_TICKS(120));

    // ESP-IDF 6.1 的 DBI 接口只发 DCS。按厂家 Generic_Short_Write_1P
    // 使用 0x23，低字节是寄存器，高字节是数据。短写仅使用已初始化的
    // host，升级 IDF 须复核 HAL/LL 接口，不能再次初始化并复位 PHY。
    mipi_dsi_hal_context_t hal = {.host = MIPI_DSI_LL_GET_HOST(dsi.bus_id)};
    const size_t count = sizeof(init_regs) / sizeof(init_regs[0]);
    for (size_t i = 0; i < count; ++i) {
        const uint16_t data = init_regs[i][0] | ((uint16_t)init_regs[i][1] << 8);
        mipi_dsi_hal_host_gen_write_short_packet(&hal, 0, MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, data);
    }
    ESP_LOGI(TAG, "厂家寄存器表已发送，共 %u 条，页 0 的 0x80 按双通道写入 0x01", (unsigned)count);

    // JD9365DA-H3 第 157 页规定 DPI RGB888 为 0x70。按厂家代码的退睡和开屏间隔等待。
    const uint8_t rgb888 = 0x70;
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x3A, &rgb888, 1), fail, TAG, "设置 RGB888 失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x11, NULL, 0), fail, TAG, "退出休眠失败");
    vTaskDelay(pdMS_TO_TICKS(800));
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x29, NULL, 0), fail, TAG, "开启显示失败");
    vTaskDelay(pdMS_TO_TICKS(40));
    read_status(io, 0x80);
    read_status(io, 0x0A);
    read_status(io, 0x0C);

    // 模组第 9 页的 VSA 典型值 4 低于最小值 6，取 6 并保持同步加后肩共 16 行。
    // 240 MHz 整数分频无法得到 45 MHz。ESP-IDF 6.1 在使能 DPI 前读取时钟，
    // 先用私有接口临时使能 APLL，DPI 接管后释放临时引用。升级 IDF 时复核。
    uint32_t apll_hz = 0;
    ESP_GOTO_ON_ERROR(esp_clk_tree_enable_src(SOC_MOD_CLK_APLL, true), fail, TAG, "启用 APLL 失败");
    ret = esp_clk_tree_src_set_freq_hz(SOC_MOD_CLK_APLL, 45000000, &apll_hz);
    if (ret != ESP_OK) {
        esp_clk_tree_enable_src(SOC_MOD_CLK_APLL, false);
        ESP_LOGE(TAG, "设置面板像素时钟失败，原因 %s", esp_err_to_name(ret));
        goto fail;
    }
    ESP_LOGI(TAG, "面板 APLL 时钟 %lu Hz", (unsigned long)apll_hz);
    const esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_APLL,
        .dpi_clock_freq_mhz = 45,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = HL034_H_RES, .v_size = HL034_V_RES,
            .hsync_pulse_width = 20, .hsync_back_porch = 20, .hsync_front_porch = 40,
            .vsync_pulse_width = 6, .vsync_back_porch = 10, .vsync_front_porch = 24,
        },
    };
    ret = esp_lcd_new_panel_dpi(bus, &dpi, &panel);
    esp_clk_tree_enable_src(SOC_MOD_CLK_APLL, false);
    ESP_GOTO_ON_ERROR(ret, fail, TAG, "创建 DPI 面板失败");
    // 只统计启动时的帧完成事件，随后由视频播放器或 LVGL 注册各自的回调。
    esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_frame_buf_complete = frame_done};
    s_frames = 0;
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL),
                      fail, TAG, "注册启动帧回调失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 DPI 视频流失败");
    vTaskDelay(pdMS_TO_TICKS(220));
    callbacks.on_frame_buf_complete = NULL;
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL),
                      fail, TAG, "释放启动帧回调失败");
    const uint32_t elapsed_us = s_last_us - s_first_us;
    ESP_GOTO_ON_FALSE(s_frames >= 2 && elapsed_us, ESP_ERR_TIMEOUT, fail, TAG, "启动后 DPI 帧完成事件不足");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 1), fail, TAG, "开启背光失败");
    ESP_LOGI(TAG, "800×800 RGB888，双通道 750 Mbps，DPI 完成 %lu 帧，间隔合计 %lu 微秒，约 %.2f Hz，背光已开",
             (unsigned long)s_frames, (unsigned long)elapsed_us, (s_frames - 1) * 1e6 / elapsed_us);
    *out_panel = panel;
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    return ESP_OK;

fail:
    gpio_set_level(bl, 0);
    gpio_set_level(rst, 0);
    if (panel) esp_lcd_panel_del(panel);
    if (io) esp_lcd_panel_io_del(io);
    if (bus) esp_lcd_del_dsi_bus(bus);
    esp_ldo_release_channel(s_phy_ldo);
    s_phy_ldo = NULL;
    return ret;
}

const lcd_panel_desc_t lcd_panel_hl034bhd8893ant = {
    .name = "JD9365DA-H3 3.4in HL034BHD8893ANT",
    .video_id = "hl034bhd8893ant",
    .h_res = HL034_H_RES,
    .v_res = HL034_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = hl034_init,
    .touch_prepare = NULL,
    .touch_attach = NULL,
    .touch_listen = NULL,
};
