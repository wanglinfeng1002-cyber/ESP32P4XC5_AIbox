// -*- coding: utf-8 -*-
// Sila ESP32-P4 + ESP32-C5 2.8 寸圆屏板：ST7701 + CST826 + ES8389 + AXP2101。

#include "slia_audio_es8389/es8389_audio_codec.h"
#include "application.h"
#include "button.h"
#include "wifi_board.h"
#include "display/lcd_display.h"
#include "config.h"
#include "emotion_video_player.h"
#include "pmu_axp2101.h"
#include "sd_scanner.h"
#include "settings.h"
#include "st7701_2_8in_display.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_cst826.h"
#include "esp_lvgl_port.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "driver/i2c_master.h"

#include <cstring>

#define TAG "SilaP4C52_8In"

class SdMjpegDisplay final : public MipiLcdDisplay {
private:
    emotion_video_handle_t emotion_player_ = nullptr;
    lv_obj_t *video_canvas_ = nullptr;

    void CreateVideoCanvas() {
        if (video_canvas_ != nullptr) {
            return;
        }
        if (!Lock(200)) {
            ESP_LOGE(TAG, "创建表情画布失败：原因=无法获取 LVGL 锁");
            return;
        }

        video_canvas_ = lv_canvas_create(lv_screen_active());
        if (video_canvas_ == nullptr) {
            ESP_LOGE(TAG, "创建表情画布失败：原因=LVGL 返回空对象");
            Unlock();
            return;
        }

        constexpr size_t kBufferSize = DISPLAY_WIDTH * DISPLAY_HEIGHT * 2;
        void *canvas_buffer = heap_caps_aligned_calloc(
            64, 1, kBufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (canvas_buffer == nullptr) {
            ESP_LOGE(TAG, "创建表情画布失败：原因=PSRAM 不足，需要=%u 字节",
                     static_cast<unsigned>(kBufferSize));
            lv_obj_delete(video_canvas_);
            video_canvas_ = nullptr;
            Unlock();
            return;
        }

        lv_canvas_set_buffer(video_canvas_, canvas_buffer,
                             DISPLAY_WIDTH, DISPLAY_HEIGHT, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_size(video_canvas_, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_center(video_canvas_);
        lv_obj_clear_flag(video_canvas_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(video_canvas_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_border_width(video_canvas_, 0, 0);
        lv_obj_set_style_pad_all(video_canvas_, 0, 0);

        // 保持视频在背景之上、状态栏和对话层之下。
        lv_obj_move_to_index(video_canvas_, 1);
        lv_obj_set_user_data(video_canvas_, canvas_buffer);
        lv_obj_add_event_cb(video_canvas_, [](lv_event_t *event) {
            lv_obj_t *canvas = lv_event_get_target_obj(event);
            void *buffer = lv_obj_get_user_data(canvas);
            if (buffer != nullptr) {
                heap_caps_free(buffer);
            }
        }, LV_EVENT_DELETE, nullptr);

        Unlock();
        ESP_LOGI(TAG, "480x480 RGB565 表情视频画布创建完成");
    }

    bool InitializeEmotionPlayer() {
        if (emotion_player_ != nullptr) {
            return true;
        }
        if (video_canvas_ == nullptr || !sd_scanner_is_mounted()) {
            ESP_LOGW(TAG, "表情播放器暂未初始化：画布=%s SD卡=%s",
                     video_canvas_ != nullptr ? "就绪" : "未就绪",
                     sd_scanner_is_mounted() ? "已挂载" : "未挂载");
            return false;
        }

        const emotion_video_config_t config = {
            .output_format = ESP_VIDEO_CODEC_PIXEL_FMT_RGB565_LE,
            .frame_rate = 24,
            .canvas_width = DISPLAY_WIDTH,
            .canvas_height = DISPLAY_HEIGHT,
        };
        esp_err_t ret = emotion_video_player_init(&config, &emotion_player_);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "初始化 SD 表情播放器失败：原因=%s", esp_err_to_name(ret));
            emotion_player_ = nullptr;
            return false;
        }

        ret = emotion_video_player_register_frame_callback(
            emotion_player_, EmotionFrameCallback, this);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "注册表情帧回调失败：原因=%s", esp_err_to_name(ret));
            emotion_video_player_deinit(emotion_player_);
            emotion_player_ = nullptr;
            return false;
        }
        return true;
    }

    static void EmotionFrameCallback(emotion_video_handle_t handle,
                                     uint8_t *frame_data,
                                     uint32_t frame_size,
                                     uint32_t width,
                                     uint32_t height,
                                     void *user_data) {
        (void)handle;
        auto *display = static_cast<SdMjpegDisplay *>(user_data);
        if (display == nullptr || display->video_canvas_ == nullptr || frame_data == nullptr) {
            return;
        }

        constexpr uint32_t kExpectedSize = DISPLAY_WIDTH * DISPLAY_HEIGHT * 2;
        if (width != DISPLAY_WIDTH || height != DISPLAY_HEIGHT || frame_size < kExpectedSize) {
            ESP_LOGW(TAG, "表情帧尺寸不匹配：实际=%ux%u/%u，期望=%dx%d/%u",
                     static_cast<unsigned>(width), static_cast<unsigned>(height),
                     static_cast<unsigned>(frame_size), DISPLAY_WIDTH, DISPLAY_HEIGHT,
                     static_cast<unsigned>(kExpectedSize));
            return;
        }

        if (!display->Lock(5)) {
            return;
        }
        const lv_image_dsc_t *image = lv_canvas_get_image(display->video_canvas_);
        if (image != nullptr && image->data != nullptr) {
            std::memcpy(const_cast<uint8_t *>(image->data), frame_data, kExpectedSize);
            lv_obj_remove_flag(display->video_canvas_, LV_OBJ_FLAG_HIDDEN);
            if (display->emoji_box_ != nullptr) {
                lv_obj_add_flag(display->emoji_box_, LV_OBJ_FLAG_HIDDEN);
            }
            lv_obj_invalidate(display->video_canvas_);
        }
        display->Unlock();
    }

public:
    SdMjpegDisplay(esp_lcd_panel_io_handle_t panel_io,
                   esp_lcd_panel_handle_t panel,
                   int width,
                   int height,
                   int offset_x,
                   int offset_y,
                   bool mirror_x,
                   bool mirror_y,
                   bool swap_xy)
        : MipiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y,
                         mirror_x, mirror_y, swap_xy) {}

    ~SdMjpegDisplay() override {
        if (emotion_player_ != nullptr) {
            emotion_video_player_deinit(emotion_player_);
            emotion_player_ = nullptr;
        }
    }

    void SetupUI() override {
        MipiLcdDisplay::SetupUI();
        CreateVideoCanvas();
        InitializeEmotionPlayer();
    }

    void SetEmotion(const char *emotion) override {
        if (emotion == nullptr) {
            return;
        }
        if (!InitializeEmotionPlayer()) {
            MipiLcdDisplay::SetEmotion(emotion);
            return;
        }

        const char *mapped_emotion = emotion;
        if (std::strcmp(emotion, "neutral") == 0 &&
            Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
            mapped_emotion = "standby";
        }

        const esp_err_t ret = emotion_video_player_play_emotion(emotion_player_, mapped_emotion);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "播放 SD 表情失败：表情=%s 原因=%s，回退内置表情",
                     mapped_emotion, esp_err_to_name(ret));
            MipiLcdDisplay::SetEmotion(emotion);
        }
    }
};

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
        ESP_LOGI(TAG, "使用 2.8 寸板专用驱动初始化 AXP2101");
        const esp_err_t ret = axp2101_init(touch_i2c_bus_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "AXP2101 初始化失败：原因=%s，继续启动系统", esp_err_to_name(ret));
        }
    }

    void InitializeDisplay() {
        ESP_LOGI(TAG, "初始化 ST7701 2.8 寸圆屏");
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        ESP_ERROR_CHECK(sila_st7701_2_8in_create(&panel_io, &panel));

        display_ = new SdMjpegDisplay(panel_io, panel,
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
