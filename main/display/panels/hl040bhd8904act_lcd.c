// 海量视界 HL040BHD8904ACT，4 寸方屏，JD9365DA-H3 + FT6336U。
#include "hl040bhd8904act_lcd.h"

#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft6336u.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "hal/mipi_dsi_host_ll.h"

static const char *TAG = "HL040";
static esp_ldo_channel_handle_t s_phy_ldo;
static volatile uint32_t s_frames;
static volatile uint32_t s_first_us, s_last_us;

// 《8904ANT------code .txt》的 208 条有效写入。模组手册第 4 页为四通道，
// P4 仅接 D0/D1，沿用本工程 JD9365DA 双通道屏的第 0 页 0x80=0x01
// （原值 0x03）。第 1 页同地址是 Gamma 数据，须保留原值 0x37。
static const uint8_t init_regs[][2] = {
    // 第 0 页
    {0xE0, 0x00}, {0xE1, 0x93}, {0xE2, 0x65}, {0xE3, 0xF8}, {0x80, 0x01},
    // 第 1 页
    {0xE0, 0x01}, {0x00, 0x00}, {0x01, 0x85}, {0x03, 0x00}, {0x04, 0x73},
    {0x17, 0x00}, {0x18, 0xBF}, {0x19, 0x00}, {0x1A, 0x00}, {0x1B, 0xBF},
    {0x1C, 0x00}, {0x1F, 0x7E}, {0x20, 0x24}, {0x21, 0x24}, {0x22, 0x4E},
    {0x24, 0xFE}, {0x37, 0x09}, {0x38, 0x04}, {0x3C, 0x76}, {0x3D, 0xFF},
    {0x3E, 0xFF}, {0x3F, 0x7F}, {0x40, 0x04}, {0x41, 0x5A}, {0x44, 0x11},
    {0x55, 0x02}, {0x56, 0x01}, {0x57, 0x69}, {0x58, 0x09}, {0x59, 0xEA},
    {0x5A, 0x1E}, {0x5B, 0x1E}, {0x5D, 0x78}, {0x5E, 0x64}, {0x5F, 0x54},
    {0x60, 0x48}, {0x61, 0x43}, {0x62, 0x35}, {0x63, 0x3A}, {0x64, 0x24},
    {0x65, 0x3D}, {0x66, 0x3C}, {0x67, 0x3C}, {0x68, 0x5C}, {0x69, 0x4D},
    {0x6A, 0x56}, {0x6B, 0x49}, {0x6C, 0x45}, {0x6D, 0x37}, {0x6E, 0x25},
    {0x6F, 0x0F}, {0x70, 0x78}, {0x71, 0x64}, {0x72, 0x54}, {0x73, 0x48},
    {0x74, 0x43}, {0x75, 0x35}, {0x76, 0x3A}, {0x77, 0x24}, {0x78, 0x3D},
    {0x79, 0x3C}, {0x7A, 0x3C}, {0x7B, 0x5C}, {0x7C, 0x4D}, {0x7D, 0x56},
    {0x7E, 0x49}, {0x7F, 0x45}, {0x80, 0x37}, {0x81, 0x25}, {0x82, 0x0F},
    // 第 2 页
    {0xE0, 0x02}, {0x00, 0x35}, {0x01, 0x5F}, {0x02, 0x40}, {0x03, 0x42},
    {0x04, 0x5F}, {0x05, 0x17}, {0x06, 0x18}, {0x07, 0x5E}, {0x08, 0x48},
    {0x09, 0x4A}, {0x0A, 0x44}, {0x0B, 0x46}, {0x0C, 0x5F}, {0x0D, 0x5F},
    {0x0E, 0x5F}, {0x0F, 0x5F}, {0x10, 0x5F}, {0x11, 0x5F}, {0x12, 0x5F},
    {0x13, 0x5F}, {0x14, 0x5F}, {0x15, 0x5F}, {0x16, 0x35}, {0x17, 0x5F},
    {0x18, 0x41}, {0x19, 0x43}, {0x1A, 0x5F}, {0x1B, 0x17}, {0x1C, 0x18},
    {0x1D, 0x5E}, {0x1E, 0x49}, {0x1F, 0x4B}, {0x20, 0x45}, {0x21, 0x47},
    {0x22, 0x5F}, {0x23, 0x5F}, {0x24, 0x5F}, {0x25, 0x5F}, {0x26, 0x5F},
    {0x27, 0x5F}, {0x28, 0x5F}, {0x29, 0x5F}, {0x2A, 0x5F}, {0x2B, 0x5F},
    {0x2C, 0x35}, {0x2D, 0x5E}, {0x2E, 0x43}, {0x2F, 0x41}, {0x30, 0x5F},
    {0x31, 0x17}, {0x32, 0x18}, {0x33, 0x5F}, {0x34, 0x47}, {0x35, 0x45},
    {0x36, 0x4B}, {0x37, 0x49}, {0x38, 0x5F}, {0x39, 0x5F}, {0x3A, 0x5F},
    {0x3B, 0x5F}, {0x3C, 0x5F}, {0x3D, 0x5F}, {0x3E, 0x5F}, {0x3F, 0x5F},
    {0x40, 0x5F}, {0x41, 0x5F}, {0x42, 0x35}, {0x43, 0x5E}, {0x44, 0x42},
    {0x45, 0x40}, {0x46, 0x5F}, {0x47, 0x17}, {0x48, 0x18}, {0x49, 0x5F},
    {0x4A, 0x46}, {0x4B, 0x44}, {0x4C, 0x4A}, {0x4D, 0x48}, {0x4E, 0x5F},
    {0x4F, 0x5F}, {0x50, 0x5F}, {0x51, 0x5F}, {0x52, 0x5F}, {0x53, 0x5F},
    {0x54, 0x5F}, {0x55, 0x5F}, {0x56, 0x5F}, {0x57, 0x5F}, {0x58, 0x40},
    {0x59, 0x00}, {0x5A, 0x00}, {0x5B, 0x30}, {0x5C, 0x07}, {0x5D, 0x30},
    {0x5E, 0x01}, {0x5F, 0x02}, {0x60, 0x40}, {0x61, 0x01}, {0x62, 0x02},
    {0x63, 0x06}, {0x64, 0x68}, {0x65, 0x42}, {0x66, 0xE5}, {0x67, 0x73},
    {0x68, 0x0B}, {0x69, 0x06}, {0x6A, 0x68}, {0x6B, 0x08}, {0x6C, 0x00},
    {0x6D, 0x08}, {0x6E, 0x08}, {0x6F, 0x08}, {0x70, 0x00}, {0x71, 0x00},
    {0x72, 0x06}, {0x73, 0x68}, {0x74, 0x00}, {0x75, 0xF8}, {0x76, 0x00},
    {0x77, 0xAA}, {0x78, 0xDF}, {0x79, 0xE1}, {0x7A, 0x06}, {0x7B, 0x00},
    {0x7C, 0x00}, {0x7D, 0x03}, {0x7E, 0x7B}, {0x81, 0x20}, {0x83, 0xD6},
    // 第 0 页
    {0xE0, 0x00}, {0xE6, 0x02}, {0xE7, 0x02},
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

static esp_err_t hl040_init(gpio_num_t rst, gpio_num_t bl, const lcd_touch_pins_t *pins,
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

    // 规格书第 9～10 页：在 LP-11 下复位。GPIO26 同时复位 FT6336U。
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

    // 厂家表在页 0 的 0xE7 结束。JD9365DA-H3 第 157 页规定 DPI 为 111，
    // 按模组第 9 页补齐退睡、等待 120 ms、开显示，再启动视频。
    const uint8_t rgb888 = 0x70;
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x3A, &rgb888, 1), fail, TAG, "设置 RGB888 失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x11, NULL, 0), fail, TAG, "退出休眠失败");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x29, NULL, 0), fail, TAG, "开启显示失败");
    vTaskDelay(pdMS_TO_TICKS(20));
    read_status(io, 0x80);
    read_status(io, 0x0A);
    read_status(io, 0x0C);

    // 模组第 9 页典型值折算为 38.04 Hz，样机可见闪烁。按同芯片
    // QV040LDQ-N80 的 880 × 760 总时序保留 16 行同步和后肩，
    // 其中 VSA 满足本模组最少 6 行。40 MHz / (880 × 760) ≈ 59.81 Hz。
    const esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 40,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = HL040_H_RES, .v_size = HL040_V_RES,
            .hsync_pulse_width = 20, .hsync_back_porch = 20, .hsync_front_porch = 120,
            .vsync_pulse_width = 6, .vsync_back_porch = 10, .vsync_front_porch = 24,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi, &panel), fail, TAG, "创建 DPI 面板失败");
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
    ESP_LOGI(TAG, "720×720 RGB888，双通道 750 Mbps，DPI 完成 %lu 帧，间隔合计 %lu 微秒，约 %.2f Hz，背光已开",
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

static void hl040_touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_touch_ft6336u_handle_t touch = lv_indev_get_user_data(indev);
    esp_touch_point_t point;
    uint8_t count = 0;
    static bool pressed;
    data->state = LV_INDEV_STATE_RELEASED;
    if (esp_touch_ft6336u_read_data(touch) == ESP_OK &&
        esp_touch_ft6336u_get_coordinates(touch, &point, 1, &count) && count) {
        data->point.x = point.x;
        data->point.y = point.y;
        data->state = LV_INDEV_STATE_PRESSED;
        if (!pressed) ESP_LOGI(TAG, "触摸按下 X=%u Y=%u", point.x, point.y);
    }
    pressed = data->state == LV_INDEV_STATE_PRESSED;
}

static void hl040_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                               uint32_t width, uint32_t height)
{
    esp_touch_ft6336u_config_t tp = ESP_TOUCH_FT6336U_CONFIG_DEFAULT();
    tp.x_max = width;
    tp.y_max = height;
    // LCD 和触摸共享 GPIO26。此时距释放复位已超过 FT6336U 要求的 300 ms。
    tp.rst_gpio_num = GPIO_NUM_NC;
    tp.int_gpio_num = pins->irq;
    esp_touch_ft6336u_i2c_config_t i2c = ESP_TOUCH_FT6336U_I2C_CONFIG_DEFAULT();
    i2c.i2c_num = I2C_NUM_0;
    i2c.sda_gpio_num = pins->sda;
    i2c.scl_gpio_num = pins->scl;
    i2c.i2c_clk_hz = 400000;
    // 本批次样机在 0x48 返回芯片 ID 0x64，其他批次保留 0x38 探测。
    esp_touch_ft6336u_handle_t touch = NULL;
    i2c.device_address = 0x48;
    if (esp_touch_ft6336u_new(&i2c, &tp, &touch) != ESP_OK) {
        i2c.device_address = 0x38;
        if (esp_touch_ft6336u_new(&i2c, &tp, &touch) != ESP_OK) {
            ESP_LOGW(TAG, "FT6336U 在 0x38 和 0x48 均未就绪，继续显示");
            return;
        }
    }
    lv_indev_t *indev = NULL;
    if (lvgl_port_lock(0)) {
        indev = lv_indev_create();
        if (indev) {
            lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_display(indev, disp);
            lv_indev_set_user_data(indev, touch);
            lv_indev_set_read_cb(indev, hl040_touch_read);
        }
        lvgl_port_unlock();
    }
    if (!indev) {
        esp_touch_ft6336u_del(touch);
        ESP_LOGW(TAG, "FT6336U 输入设备创建失败，继续显示");
        return;
    }
    ESP_LOGI(TAG, "FT6336U 已接入 LVGL，地址 0x%02X", i2c.device_address);
}

const lcd_panel_desc_t lcd_panel_hl040bhd8904act = {
    .name = "JD9365DA-H3 4in HL040BHD8904ACT",
    .video_id = "hl040bhd8904act",
    .h_res = HL040_H_RES,
    .v_res = HL040_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = hl040_init,
    .touch_attach = hl040_touch_attach,
};
