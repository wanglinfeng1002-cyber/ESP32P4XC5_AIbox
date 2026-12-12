// 海量视界 HL028BWV8541DCT4，2.8 寸圆屏，ST7701S + CST836U。
#include "st7701s_2_8in_lcd.h"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_cst826.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "HL028";
static esp_ldo_channel_handle_t s_phy_ldo;
static volatile uint32_t s_frames;

// 依据厂家《2.8圆形  新代码.ini》。直接发 DCS，避免通用驱动额外写入
// 0x36 / 0x3A 或重复开显示。0x11、0x29 都是无参数短包。
static const struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t delay_ms;
    uint8_t data[16];
} init_cmds[] = {
    {0xFF, 5, 0, {0x77, 0x01, 0x00, 0x00, 0x13}},
    {0xEF, 1, 0, {0x08}},
    {0xFF, 5, 0, {0x77, 0x01, 0x00, 0x00, 0x10}},
    {0xC0, 2, 0, {0x3B, 0x00}},
    {0xC1, 2, 0, {0x12, 0x0C}},
    {0xC2, 2, 0, {0x07, 0x0A}},
    {0xCC, 1, 0, {0x10}},
    {0xB0, 16, 0, {0xC0, 0x0B, 0xD5, 0x0C, 0x90, 0x05, 0x09, 0x09, 0x09, 0x23, 0x05, 0x10, 0x0E, 0xEB, 0xB7, 0x95}},
    {0xB1, 16, 0, {0xC0, 0x57, 0x1C, 0x10, 0x12, 0x07, 0x08, 0x08, 0x08, 0x22, 0x03, 0x92, 0x11, 0xE5, 0xA9, 0x69}},
    {0xFF, 5, 0, {0x77, 0x01, 0x00, 0x00, 0x11}},
    {0xB0, 1, 0, {0x4D}},
    {0xB1, 1, 0, {0x3C}},
    {0xB2, 1, 0, {0x87}},
    {0xB3, 1, 0, {0x80}},
    {0xB5, 1, 0, {0x4E}},
    {0xB7, 1, 0, {0x85}},
    {0xB8, 1, 0, {0x20}},
    {0xC1, 1, 0, {0x78}},
    {0xC2, 1, 0, {0x78}},
    {0xD0, 1, 0, {0x88}},
    {0xE0, 3, 0, {0x00, 0x00, 0x02}},
    {0xE1, 11, 0, {0x03, 0xF0, 0x09, 0xF0, 0x00, 0xF0, 0x08, 0xF0, 0x00, 0x46, 0x46}},
    {0xE2, 13, 0, {0x00, 0x00, 0x44, 0x44, 0x00, 0xF0, 0x00, 0xF0, 0x00, 0xF0, 0x00, 0xF0, 0x00}},
    {0xE3, 4, 0, {0x00, 0x00, 0x11, 0x11}},
    {0xE4, 2, 0, {0x44, 0x44}},
    {0xE5, 16, 0, {0x0F, 0xF7, 0x32, 0xF0, 0x11, 0xF9, 0x32, 0xF0, 0x0B, 0xF3, 0x32, 0xF0, 0x0D, 0xF5, 0x32, 0xF0}},
    {0xE6, 4, 0, {0x00, 0x00, 0x11, 0x11}},
    {0xE7, 2, 0, {0x44, 0x44}},
    {0xE8, 16, 0, {0x0E, 0xF6, 0x32, 0xF0, 0x10, 0xF8, 0x32, 0xF0, 0x0A, 0xF2, 0x32, 0xF0, 0x0C, 0xF4, 0x32, 0xF0}},
    {0xEB, 7, 0, {0x00, 0x01, 0x4E, 0x4E, 0x00, 0x00, 0x00}},
    {0xEC, 2, 0, {0x76, 0x01}},
    {0xED, 16, 0, {0xFF, 0x17, 0x65, 0x48, 0x9F, 0x0A, 0xBF, 0xFF, 0xFF, 0xFB, 0xA0, 0xF9, 0x84, 0x56, 0x71, 0xFF}},
    {0xEF, 6, 0, {0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}},
    {0xFF, 5, 0, {0x77, 0x01, 0x00, 0x00, 0x00}},
    {0x11, 0, 120, {0}},
    {0x36, 1, 0, {0x00}},
    {0x35, 1, 0, {0x00}},
    {0x29, 0, 50, {0}},
};

static bool IRAM_ATTR frame_done(esp_lcd_panel_handle_t panel,
                                 esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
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

static esp_err_t hl028_init(gpio_num_t rst, gpio_num_t bl, const lcd_touch_pins_t *pins,
                            esp_lcd_panel_handle_t *out_panel, esp_lcd_panel_handle_t *out_ctrl,
                            esp_lcd_panel_io_handle_t *out_io)
{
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
        .bus_id = 0, .num_data_lanes = 2, .phy_clk_src = 0, .lane_bit_rate_mbps = 400,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&dsi, &bus), fail, TAG, "创建 DSI 总线失败");
    const esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), fail, TAG, "创建 DCS 命令口失败");

    // 规格书第 12 页和厂家 INI 要求复位释放后等待 120 ms。
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 1), fail, TAG, "释放复位失败");
    vTaskDelay(pdMS_TO_TICKS(120));
    const size_t count = sizeof(init_cmds) / sizeof(init_cmds[0]);
    for (size_t i = 0; i < count; ++i) {
        ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, init_cmds[i].cmd,
                           init_cmds[i].len ? init_cmds[i].data : NULL, init_cmds[i].len),
                           fail, TAG, "第 %u 条命令 0x%02X 发送失败", (unsigned)i + 1, init_cmds[i].cmd);
        if (init_cmds[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(init_cmds[i].delay_ms));
        }
    }
    ESP_LOGI(TAG, "厂家初始化命令已发送，共 %u 条", (unsigned)count);
    read_status(io, 0x0A);  // 电源与显示状态
    read_status(io, 0x0C);  // 像素格式

    // 规格书第 4、11 页：16.7M 色，20 MHz，按典型列取 HSA=20
    // （该行最大值 8 与典型值冲突）。620 × 524 个时钟约为 61.56 Hz。
    const esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 20,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = HL028_H_RES, .v_size = HL028_V_RES,
            .hsync_pulse_width = 20, .hsync_back_porch = 60, .hsync_front_porch = 60,
            .vsync_pulse_width = 4, .vsync_back_porch = 20, .vsync_front_porch = 20,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi, &panel), fail, TAG, "创建 DPI 面板失败");
    // 只统计启动时的帧完成事件，随后由视频播放器或 LVGL 注册各自的回调。
    esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_frame_buf_complete = frame_done};
    s_frames = 0;
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL),
                      fail, TAG, "注册启动帧回调失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 DPI 视频流失败");
    vTaskDelay(pdMS_TO_TICKS(100));
    callbacks.on_frame_buf_complete = NULL;
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL),
                      fail, TAG, "释放启动帧回调失败");
    ESP_GOTO_ON_FALSE(s_frames > 0, ESP_ERR_TIMEOUT, fail, TAG, "启动后 100 ms 未收到 DPI 帧完成事件");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 1), fail, TAG, "开启背光失败");
    ESP_LOGI(TAG, "480×480 RGB888，双通道 400 Mbps，启动 100 ms 完成 %lu 帧，背光已开",
             (unsigned long)s_frames);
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

// 规格书没有提供 CST836U 的寄存器表，先探测现有 CST8xx 轮询接口。
// GPIO26 与 LCD 共用，初始化触摸时不能再次复位。无应答不影响显示。
static void hl028_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                               uint32_t width, uint32_t height)
{
    const i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0, .sda_io_num = pins->sda, .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io = ESP_LCD_TOUCH_IO_I2C_CST826_CONFIG();
    tp_io.scl_speed_hz = 100000;
    const esp_lcd_touch_config_t tp = {
        .x_max = width, .y_max = height, .rst_gpio_num = GPIO_NUM_NC, .int_gpio_num = GPIO_NUM_NC,
    };
    esp_err_t ret = i2c_new_master_bus(&cfg, &bus);
    if (ret == ESP_OK) ret = i2c_master_probe(bus, tp_io.dev_addr, 50);
    if (ret == ESP_OK) ret = esp_lcd_new_panel_io_i2c(bus, &tp_io, &io);
    if (ret == ESP_OK) ret = esp_lcd_touch_new_i2c_cst826(io, &tp, &touch);
    if (ret == ESP_OK) {
        const lvgl_port_touch_cfg_t input = {.disp = disp, .handle = touch};
        if (lvgl_port_add_touch(&input)) {
            ESP_LOGI(TAG, "触摸 0x%02X 已接入 LVGL，等待 CST836U 坐标验证", tp_io.dev_addr);
            return;
        }
        ret = ESP_FAIL;
    }
    ESP_LOGW(TAG, "CST836U 兼容轮询未就绪，继续显示（%s）", esp_err_to_name(ret));
    if (touch) esp_lcd_touch_del(touch);
    if (io) esp_lcd_panel_io_del(io);
    if (bus) i2c_del_master_bus(bus);
}

const lcd_panel_desc_t lcd_panel_st7701s_2_8in = {
    .name = "ST7701S 2.8in HL028BWV8541DCT4",
    .video_id = "st7701s_2_8in",
    .h_res = HL028_H_RES,
    .v_res = HL028_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = hl028_init,
    .touch_attach = hl028_touch_attach,
};
