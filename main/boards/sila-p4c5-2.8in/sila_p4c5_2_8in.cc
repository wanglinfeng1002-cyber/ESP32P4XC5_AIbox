// -*- coding: utf-8 -*-
// Sila ESP32-P4 + ESP32-C5 2.8 寸圆屏板：ST7701 + CST826 + ES8389 + AXP2101。

#include "slia_audio_es8389/es8389_audio_codec.h"
#include "application.h"
#include "button.h"
#include "wifi_board.h"
#include "display/lcd_display.h"
#include "config.h"
#include "pmu_axp2101.h"
#include "sd_scanner.h"
#include "settings.h"
#include "st7701_2_8in_display.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_cst826.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "driver/i2c_master.h"

#define TAG "SilaP4C52_8In"

class SilaP4C52_8InBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;
    i2c_master_bus_handle_t touch_i2c_bus_ = nullptr;
    LcdDisplay *display_ = nullptr;
    esp_lcd_touch_handle_t touch_ = nullptr;
    Button boot_button_;

    i2c_master_bus_handle_t CreateI2cBus(i2c_port_t port, gpio_num_t sda, gpio_num_t scl) {
        i2c_master_bus_config_t config = {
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
        ESP_ERROR_CHECK(i2c_new_master_bus(&config, &bus));
        return bus;
    }

    void ScanCodecI2cBus() {
        const uint8_t expected_addr_7bit = AUDIO_CODEC_ES8389_ADDR >> 1;
        if (i2c_master_probe(codec_i2c_bus_, expected_addr_7bit, pdMS_TO_TICKS(50)) == ESP_OK) {
            ESP_LOGI(TAG, "ES8389 I2C 地址确认成功：7-bit=0x%02X（8-bit写=0x%02X）",
                     expected_addr_7bit, AUDIO_CODEC_ES8389_ADDR);
            return;
        }

        ESP_LOGW(TAG, "ES8389 期望地址无应答，开始扫描 Codec I2C 总线：SDA=%d SCL=%d",
                 AUDIO_CODEC_I2C_SDA_PIN, AUDIO_CODEC_I2C_SCL_PIN);
        bool found_any = false;
        for (uint8_t addr = 0x08; addr < 0x78; ++addr) {
            if (i2c_master_probe(codec_i2c_bus_, addr, pdMS_TO_TICKS(50)) == ESP_OK) {
                found_any = true;
                ESP_LOGI(TAG, "Codec I2C 发现设备：7-bit=0x%02X，8-bit写=0x%02X", addr, addr << 1);
            }
        }
        ESP_LOGW(TAG, "ES8389 扫描结束：期望地址=0x%02X，总线%s其他设备",
                 expected_addr_7bit, found_any ? "存在" : "不存在");
    }

    void InitializePmu() {
        ESP_LOGI(TAG, "初始化 AXP2101 PMU：IRQ=GPIO%d", PMU_IRQ_PIN);
        const esp_err_t ret = pmu_axp2101_init(touch_i2c_bus_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "AXP2101 初始化失败：原因=%s，继续启动系统", esp_err_to_name(ret));
        }
    }

    void InitializeDisplay() {
        ESP_LOGI(TAG, "初始化 ST7701 2.8 寸圆屏");
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        ESP_ERROR_CHECK(sila_st7701_2_8in_create(&panel_io, &panel));

        display_ = new MipiLcdDisplay(panel_io, panel,
                                      DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                      DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
                                      DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
        ESP_LOGI(TAG, "ST7701 已接入 LVGL：分辨率=%dx%d", DISPLAY_WIDTH, DISPLAY_HEIGHT);
    }

    void InitializeTouch() {
        ESP_LOGI(TAG, "初始化 CST826 触摸：I2C地址=0x%02X，使用轮询模式",
                 ESP_LCD_TOUCH_IO_I2C_CST826_ADDRESS);

        esp_lcd_panel_io_handle_t touch_io = nullptr;
        esp_lcd_panel_io_i2c_config_t touch_io_config = ESP_LCD_TOUCH_IO_I2C_CST826_CONFIG();
        touch_io_config.scl_speed_hz = TOUCH_I2C_FREQ_HZ;
        esp_err_t ret = esp_lcd_new_panel_io_i2c(touch_i2c_bus_, &touch_io_config, &touch_io);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "CST826 初始化失败：动作=创建I2C IO，原因=%s", esp_err_to_name(ret));
            return;
        }

        // CST826 与 LCD 共用 GPIO26 复位。面板启动后禁止触摸驱动再次输出复位脉冲。
        esp_lcd_touch_config_t touch_config = {
            .x_max = DISPLAY_WIDTH,
            .y_max = DISPLAY_HEIGHT,
            .rst_gpio_num = GPIO_NUM_NC,
            .int_gpio_num = GPIO_NUM_NC,
            .levels = { .reset = 0, .interrupt = 0 },
            .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
        };
        ret = esp_lcd_touch_new_i2c_cst826(touch_io, &touch_config, &touch_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "CST826 初始化失败：动作=创建触摸设备，原因=%s", esp_err_to_name(ret));
            touch_ = nullptr;
            return;
        }

        lvgl_port_touch_cfg_t touch_port_config = {
            .disp = lv_display_get_default(),
            .handle = touch_,
        };
        if (lvgl_port_add_touch(&touch_port_config) == nullptr) {
            ESP_LOGW(TAG, "CST826 初始化失败：动作=注册到LVGL，原因=返回空句柄");
        } else {
            ESP_LOGI(TAG, "CST826 已接入 LVGL");
        }
    }

    void InitializeSdCard() {
        ESP_LOGI(TAG, "初始化 SDMMC SD 卡扫描器");
        const esp_err_t ret = sd_scanner_init_and_scan();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SD 卡初始化或扫描失败：原因=%s，继续启动系统", esp_err_to_name(ret));
        }
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto &app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                ESP_LOGI(TAG, "BOOT 按键单击：写入强制配网标记并重启");
                {
                    Settings wifi_settings("wifi", true);
                    wifi_settings.SetBool("force_config", true);
                }
                app.Reboot();
                return;
            }

            ESP_LOGI(TAG, "BOOT 按键单击：切换对话状态");
            app.ToggleChatState();
        });
        ESP_LOGI(TAG, "BOOT 按键已启用：GPIO%d，低电平有效", BOOT_BUTTON_GPIO);
    }

public:
    SilaP4C52_8InBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        codec_i2c_bus_ = CreateI2cBus(I2C_NUM_0, AUDIO_CODEC_I2C_SDA_PIN, AUDIO_CODEC_I2C_SCL_PIN);
        touch_i2c_bus_ = CreateI2cBus(I2C_NUM_1, TOUCH_I2C_SDA_PIN, TOUCH_I2C_SCL_PIN);
        ScanCodecI2cBus();
        InitializePmu();
        InitializeDisplay();
        InitializeTouch();
        InitializeSdCard();
        InitializeButtons();
        GetBacklight()->RestoreBrightness();
        ESP_LOGI(TAG, "Sila P4C5 2.8 寸圆屏板级初始化完成");
    }

    AudioCodec *GetAudioCodec() override {
        static Es8389AudioCodec audio_codec(
            codec_i2c_bus_, I2C_NUM_0,
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8389_ADDR,
            false,
            true);
        return &audio_codec;
    }

    Display *GetDisplay() override {
        return display_;
    }

    Backlight *GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

DECLARE_BOARD(SilaP4C52_8InBoard);
