// Sila ESP32-P4 + ESP32-C5 板：ST7703 720x720 MIPI 屏 + GT911 触摸 + ES8389 音频 + C5 ESP-Hosted WiFi
#include "slia_audio_es8389/es8389_audio_codec.h"
#include "wifi_board.h"
#include "display/lcd_display.h"
#include "application.h"
#include "config.h"
#include "pmu_axp2101.h"
#include "sd_scanner.h"

#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7703.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#include <freertos/FreeRTOS.h>
#include <esp_lvgl_port.h>
#include <driver/i2c_master.h>
#include <esp_log.h>

#define TAG "SilaP4C5Board"

#define LCD_MIPI_DSI_PHY_PWR_LDO_CHAN       3   // LDO_VO3 -> VDD_MIPI_DPHY
#define LCD_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

class SilaP4C5Board : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;   // ES8389
    i2c_master_bus_handle_t touch_i2c_bus_ = nullptr;   // GT911
    LcdDisplay* display_ = nullptr;
    esp_lcd_touch_handle_t touch_ = nullptr;

    i2c_master_bus_handle_t CreateI2cBus(i2c_port_t port, gpio_num_t sda, gpio_num_t scl) {
        i2c_master_bus_config_t cfg = {
            .i2c_port = port,
            .sda_io_num = sda,
            .scl_io_num = scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = { .enable_internal_pullup = 1 },
        };
        i2c_master_bus_handle_t bus = nullptr;
        ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &bus));
        return bus;
    }

    void ScanCodecI2cBus() {
        const uint8_t expected_addr_7bit = AUDIO_CODEC_ES8389_ADDR >> 1;
        // 正常路径：只探测期望地址，省去全总线扫描的启动耗时
        if (i2c_master_probe(codec_i2c_bus_, expected_addr_7bit, pdMS_TO_TICKS(50)) == ESP_OK) {
            ESP_LOGI(TAG, "ES8389 I2C 地址确认成功：7-bit=0x%02X（8-bit写=0x%02X）",
                     expected_addr_7bit, AUDIO_CODEC_ES8389_ADDR);
            return;
        }

        // 期望地址无应答时才做一次全总线扫描，帮助定位接线/地址问题
        ESP_LOGW(TAG, "ES8389 期望 7-bit 地址 0x%02X 无应答，开始全总线扫描诊断（SDA=%d SCL=%d）",
                 expected_addr_7bit, AUDIO_CODEC_I2C_SDA_PIN, AUDIO_CODEC_I2C_SCL_PIN);
        bool found_any = false;
        for (uint8_t addr = 0x08; addr < 0x78; addr++) {
            if (i2c_master_probe(codec_i2c_bus_, addr, pdMS_TO_TICKS(50)) == ESP_OK) {
                found_any = true;
                ESP_LOGI(TAG, "Codec I2C 发现设备：7-bit=0x%02X，8-bit写=0x%02X", addr, addr << 1);
            }
        }
        ESP_LOGW(TAG, "ES8389 I2C 扫描失败：期望7-bit地址=0x%02X，总线%s其他设备，请检查I2C上拉、供电和地址脚",
                 expected_addr_7bit, found_any ? "存在" : "无任何");
    }

    void InitializePmu() {
        ESP_LOGI(TAG, "初始化 AXP2101 PMU，IRQ=GPIO%d", PMU_IRQ_PIN);
        esp_err_t ret = pmu_axp2101_init(touch_i2c_bus_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "AXP2101 PMU 初始化失败：原因=%s，继续启动系统", esp_err_to_name(ret));
        }
    }

    void InitializeDisplay() {
        ESP_LOGI(TAG, "初始化 ST7703 MIPI 屏");

        // DSI PHY 电源（内部 LDO）
        esp_ldo_channel_handle_t phy_ldo = nullptr;
        esp_ldo_channel_config_t ldo_cfg = {
            .chan_id = LCD_MIPI_DSI_PHY_PWR_LDO_CHAN,
            .voltage_mv = LCD_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
        };
        ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &phy_ldo));

        esp_lcd_dsi_bus_handle_t dsi_bus = nullptr;
        esp_lcd_dsi_bus_config_t bus_config = {
            .bus_id = 0,
            .num_data_lanes = 2,
            // 0 = 让驱动按芯片版本选 PHY PLL 参考时钟：P4 v1.x 用 PLL_F20M，P4X(v3.x) 用 XTAL。
            // 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定为 PLL_F20M，在 v3.x 上会在 esp_lcd_new_dsi_bus 里 abort()。
            .phy_clk_src = (mipi_dsi_phy_pllref_clock_source_t)0,
            .lane_bit_rate_mbps = 480,
        };
        ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus));

        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_dbi_io_config_t dbi_config = ST7703_PANEL_IO_DBI_CONFIG();
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &panel_io));

        esp_lcd_dpi_panel_config_t dpi_config = {
            .virtual_channel = 0,
            .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
            .dpi_clock_freq_mhz = 46,
            .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
            .num_fbs = 2,
            .video_timing = {
                .h_size = DISPLAY_WIDTH,
                .v_size = DISPLAY_HEIGHT,
                .hsync_pulse_width = 20,
                .hsync_back_porch = 80,
                .hsync_front_porch = 80,
                .vsync_pulse_width = 4,
                .vsync_back_porch = 12,
                .vsync_front_porch = 30,
            },
            .flags = { .use_dma2d = true },
        };

        st7703_vendor_config_t vendor_config = {
            .mipi_config = {
                .dsi_bus = dsi_bus,
                .dpi_config = &dpi_config,
            },
            .flags = { .use_mipi_interface = 1 },
        };
        esp_lcd_panel_dev_config_t lcd_dev_config = {
            .reset_gpio_num = PIN_NUM_LCD_RST,
            .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
            .bits_per_pixel = 16,
            .vendor_config = &vendor_config,
        };
        esp_lcd_panel_handle_t panel = nullptr;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7703(panel_io, &lcd_dev_config, &panel));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

        display_ = new MipiLcdDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                      DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
                                      DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTouch() {
        ESP_LOGI(TAG, "初始化 GT911 触摸");
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_WIDTH,
            .y_max = DISPLAY_HEIGHT,
            .rst_gpio_num = GPIO_NUM_NC,
            .int_gpio_num = TOUCH_INT_GPIO,
            .levels = { .reset = 0, .interrupt = 0 },
            .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
        };
        esp_lcd_panel_io_handle_t tp_io = nullptr;
        esp_lcd_panel_io_i2c_config_t tp_io_cfg = {
            .dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
            .control_phase_bytes = 1,
            .dc_bit_offset = 0,
            .lcd_cmd_bits = 16,
            .lcd_param_bits = 0,
            .flags = { .disable_control_phase = 1 },
            .scl_speed_hz = 400000,
        };
        esp_err_t ret = esp_lcd_new_panel_io_i2c(touch_i2c_bus_, &tp_io_cfg, &tp_io);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "GT911 触摸初始化失败：动作=创建I2C IO，原因=%s", esp_err_to_name(ret));
            return;
        }
        ret = esp_lcd_touch_new_i2c_gt911(tp_io, &tp_cfg, &touch_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "GT911 触摸初始化失败：动作=创建触摸设备，原因=%s", esp_err_to_name(ret));
            touch_ = nullptr;
            return;
        }
        // 注册到 LVGL（MipiLcdDisplay 已创建默认 lv_display）
        lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = touch_,
        };
        if (lvgl_port_add_touch(&touch_cfg) == nullptr) {
            ESP_LOGW(TAG, "GT911 触摸初始化失败：动作=注册到LVGL，原因=返回空句柄");
        } else {
            ESP_LOGI(TAG, "GT911 触摸已接入 LVGL");
        }
    }

    void InitializeSdCard() {
        ESP_LOGI(TAG, "初始化 SDMMC SD 卡扫描器");
        esp_err_t ret = sd_scanner_init_and_scan();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SD 卡初始化或扫描失败：原因=%s，继续启动系统", esp_err_to_name(ret));
        }
    }

public:
    SilaP4C5Board() {
        codec_i2c_bus_ = CreateI2cBus(I2C_NUM_0, AUDIO_CODEC_I2C_SDA_PIN, AUDIO_CODEC_I2C_SCL_PIN);
        touch_i2c_bus_ = CreateI2cBus(I2C_NUM_1, TOUCH_I2C_SDA_PIN, TOUCH_I2C_SCL_PIN);
        ScanCodecI2cBus();
        InitializePmu();
        InitializeDisplay();
        InitializeTouch();
        InitializeSdCard();
        GetBacklight()->RestoreBrightness();
        ESP_LOGI(TAG, "SilaP4C5 板级初始化完成");
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8389AudioCodec audio_codec(
            codec_i2c_bus_, I2C_NUM_0,
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8389_ADDR,
            false,   // ES8389 本板不接 MCLK，使用 BCLK/LRCK 派生内部时钟
            true);   // 打开 DAC 回放参考通道，供 Xiaozhi 设备端 AEC 使用
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

DECLARE_BOARD(SilaP4C5Board);
