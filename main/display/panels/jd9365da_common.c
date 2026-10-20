#include "jd9365da_common.h"

#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"

static const char *TAG = "jd9365da";
static esp_ldo_channel_handle_t s_phy_ldo;

esp_err_t jd9365da_panel_init(const esp_lcd_dpi_panel_config_t *dpi_config,
                             const jd9365_lcd_init_cmd_t *commands, size_t count,
                             gpio_num_t rst, gpio_num_t bl,
                             esp_lcd_panel_handle_t *out_panel,
                             esp_lcd_panel_handle_t *out_ctrl,
                             esp_lcd_panel_io_handle_t *out_io)
{
    ESP_RETURN_ON_FALSE(dpi_config && commands && count && count <= UINT16_MAX && out_panel,
                        ESP_ERR_INVALID_ARG, TAG, "JD9365DA 初始化参数无效");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "JD9365DA 已初始化");
    *out_panel = NULL;
    if (out_ctrl) *out_ctrl = NULL;
    if (out_io) *out_io = NULL;
    esp_err_t ret = ESP_OK;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    const gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_GOTO_ON_ERROR(gpio_config(&bl_cfg), fail, TAG, "配置背光脚失败");
    gpio_set_level(bl, 0);
    const esp_ldo_channel_config_t ldo_cfg = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), fail, TAG, "申请 DSI PHY 电源失败");
    esp_lcd_dsi_bus_config_t bus_cfg = JD9365_PANEL_BUS_DSI_2CH_CONFIG();
    bus_cfg.lane_bit_rate_mbps = 750;
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), fail, TAG, "创建 DSI 总线失败");
    const esp_lcd_dbi_io_config_t io_cfg = JD9365_PANEL_IO_DBI_CONFIG();
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &io_cfg, &io), fail, TAG, "创建 DBI IO 失败");
    esp_lcd_dpi_panel_config_t dpi = *dpi_config;
    const jd9365_vendor_config_t vendor = {
        .init_cmds = commands,
        .init_cmds_size = count,
        .mipi_config = {.dsi_bus = bus, .dpi_config = &dpi, .lane_num = 2},
    };
    const esp_lcd_panel_dev_config_t cfg = {
        .reset_gpio_num = rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = (void *)&vendor,
        .flags.reset_active_high = 0,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_jd9365(io, &cfg, &panel), fail, TAG, "创建 JD9365DA 面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(panel), fail, TAG, "复位面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "初始化面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), fail, TAG, "开启显示失败");
    gpio_set_level(bl, 1);
    *out_panel = panel;
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    return ESP_OK;

fail:
    if (panel) esp_lcd_panel_del(panel);
    if (io) esp_lcd_panel_io_del(io);
    if (bus) esp_lcd_del_dsi_bus(bus);
    if (s_phy_ldo) {
        esp_ldo_release_channel(s_phy_ldo);
        s_phy_ldo = NULL;
    }
    return ret;
}
