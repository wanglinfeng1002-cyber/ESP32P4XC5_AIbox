// -*- coding: utf-8 -*-
// Sila ESP32-P4 + ESP32-C5 板（6.2 寸）：
//   AXS15260D 452x1280 MIPI 屏（横屏旋转 90°）+ 面板内置触摸 + ES8389 音频 + C5 ESP-Hosted WiFi
//
// 与 sila-p4c5（4 寸 ST7703）同一板系，引脚完全一致（LCD_RST=26 / BL=30 / TP=28·29·27，
// 音频 BCLK=12 WS=10 DOUT=9 DIN=11，codec I2C=7·8，PA=31），只有屏和触摸不同。
#include "slia_audio_es8389/es8389_audio_codec.h"
#include "wifi_board.h"
#include "application.h"
#include "services/reminder/reminder_controller.h"
#include "config.h"
#include "axs15260_display.h"

#include "esp_lcd_axs15260.h"
#include "esp_lcd_touch_axs15260.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_idf_version.h"
#include "hal/axi_icm_ll.h"
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
#include "hal/mipi_dsi_hal.h"
#include "hal/mipi_dsi_ll.h"
#endif
#include <wifi_manager.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_lvgl_port.h>
#include <driver/i2c_master.h>
#include <esp_log.h>

#define TAG "SilaP4C5_6_2in"

#define LCD_MIPI_DSI_PHY_PWR_LDO_CHAN       3   // LDO_VO3 -> VDD_MIPI_DPHY
#define LCD_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

class SilaP4C5_6_2inBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;   // ES8389
    Axs15260Display* display_ = nullptr;
    axs15260_touch_handle_t touch_ = nullptr;
    lv_indev_t* touch_indev_ = nullptr;
    TaskHandle_t touch_task_ = nullptr;

    // ── 触摸缓存：LVGL 读回调只读缓存，绝不在回调里碰 I2C ──
    static inline int16_t s_touch_x = 0;
    static inline int16_t s_touch_y = 0;
    static inline lv_indev_state_t s_touch_state = LV_INDEV_STATE_RELEASED;
    static inline TaskHandle_t s_touch_task = nullptr;
    static inline axs15260_touch_handle_t s_touch = nullptr;
    static inline lv_indev_t* s_indev = nullptr;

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

    void InitializeDisplay() {
        ESP_LOGI(TAG, "初始化 AXS15260D MIPI 屏（452x1280 RGB888）");

        // 提高 DSI DW-GDMA 在 AXI 总线上的读写优先级，防止双线程 LVGL/PPA/SDIO 抢占 PSRAM 带宽
        axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 15, 15);
        axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 15, 15);
        ESP_LOGI(TAG, "已提升 DSI DW-GDMA AXI QoS 优先级（15/15）");

        // 背光先关，等首帧刷出来再开，避免开机白屏
        gpio_config_t bl_cfg = {
            .pin_bit_mask = 1ULL << DISPLAY_BACKLIGHT_PIN,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&bl_cfg));
        gpio_set_level(DISPLAY_BACKLIGHT_PIN, 0);

        esp_ldo_channel_handle_t phy_ldo = nullptr;
        esp_ldo_channel_config_t ldo_cfg = {
            .chan_id = LCD_MIPI_DSI_PHY_PWR_LDO_CHAN,
            .voltage_mv = LCD_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
        };
        ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &phy_ldo));
        // 等待内部 LDO 电压稳定后再复位面板与启动 PHY（对齐 IDF 6.1 稳定延时）
        vTaskDelay(pdMS_TO_TICKS(1));

        // AXS15260 上电时序：复位低 10ms → 高 170ms。该脚同时复位面板内置触摸。
        gpio_config_t rst_cfg = {
            .pin_bit_mask = 1ULL << PIN_NUM_LCD_RST,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&rst_cfg));
        gpio_set_level(PIN_NUM_LCD_RST, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(PIN_NUM_LCD_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(170));

        esp_lcd_dsi_bus_handle_t dsi_bus = nullptr;
        esp_lcd_dsi_bus_config_t bus_config = AXS15260_PANEL_BUS_DSI_2CH_CONFIG();
        ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus));

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
        // ⚠️ IDF 5.5.x 适配：mipi_dsi_hal_configure_phy_pll 未配置 PHY 寄存器 0x22，
        //    1000Mbps 档位缺少 1~1.5Gbps 模拟电路使能会导致行首/行尾（横屏上下边）出现梳状条纹。
        //    依据 IDF 6.1 components/esp_hal_lcd/mipi_dsi_hal.c，补写 0x22 并确认 PLL 锁定。
        {
            mipi_dsi_hal_context_t phy_hal = {};
            phy_hal.host = MIPI_DSI_LL_GET_HOST(bus_config.bus_id);
            const uint8_t phy_reg22 = (bus_config.lane_bit_rate_mbps >= 1000.0f) ? 0x88 : 0x80;
            mipi_dsi_hal_phy_write_register(&phy_hal, 0x22, phy_reg22);
            vTaskDelay(pdMS_TO_TICKS(1));
            while (!mipi_dsi_phy_ll_is_pll_locked(phy_hal.host)) {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
            ESP_LOGI(TAG, "已补写 MIPI D-PHY 寄存器 0x22=0x%02X（%.0fMbps 模拟电路支持）",
                     phy_reg22, bus_config.lane_bit_rate_mbps);
        }
#endif

        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_dbi_io_config_t dbi_config = AXS15260_PANEL_IO_DBI_CONFIG();
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &panel_io));

        // ⚠️ 不能用驱动的 AXS15260_452_1280_PANEL_60HZ_DPI_CONFIG 宏：它的指定初始化顺序
        //    是 C 风格，C++ 要求与声明顺序一致，直接用会编译报错。参数逐项照抄。
        esp_lcd_dpi_panel_config_t dpi_config = {
            .virtual_channel = 0,
            .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
            .dpi_clock_freq_mhz = AXS15260_DCLK_MHZ,
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
            .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB888,
#endif
            .in_color_format = LCD_COLOR_FMT_RGB888,
            .out_color_format = LCD_COLOR_FMT_RGB888,
            .num_fbs = 2,
            .video_timing = {
                .h_size = AXS15260_LCD_H_RES,
                .v_size = AXS15260_LCD_V_RES,
                .hsync_pulse_width = AXS15260_HSW,
                .hsync_back_porch = AXS15260_HBP,
                .hsync_front_porch = AXS15260_HFP,
                .vsync_pulse_width = AXS15260_VSW,
                .vsync_back_porch = AXS15260_VBP,
                .vsync_front_porch = AXS15260_VFP,
            },
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
            // PPA 直接写入 DPI 后台整帧，使用帧完成回调换缓冲（适配 IDF 5.5.5）。
            .flags = { .use_dma2d = false },
#endif
        };

        axs15260_vendor_config_t vendor_config = {
            .mipi_config = {
                .dsi_bus = dsi_bus,
                .dpi_config = &dpi_config,
                .lane_num = AXS15260_MIPI_LANES,
            },
            .flags = { .use_mipi_interface = 1 },
        };
        esp_lcd_panel_dev_config_t lcd_dev_config = {};
        lcd_dev_config.reset_gpio_num = PIN_NUM_LCD_RST;
        lcd_dev_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        lcd_dev_config.bits_per_pixel = 24;
        lcd_dev_config.vendor_config = &vendor_config;
        esp_lcd_panel_handle_t panel = nullptr;
        ESP_ERROR_CHECK(esp_lcd_new_panel_axs15260(panel_io, &lcd_dev_config, &panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
        // ⚠️ IDF 5.5.x 的 esp_lcd_panel_dpi.c 将 underrun_discard_count 误设为 h_size(452)，
        //    会屏蔽第 452~1279 行的欠载中断；修正为整帧 vtotal，便于完整观测 PSRAM 带宽欠载。
        {
            auto* bridge = MIPI_DSI_LL_GET_BRG(bus_config.bus_id);
            const uint32_t vtotal = AXS15260_VSW + AXS15260_VBP + AXS15260_LCD_V_RES + AXS15260_VFP;
            mipi_dsi_brg_ll_set_underrun_discard_count(bridge, vtotal);
            mipi_dsi_brg_ll_update_dpi_config(bridge);
        }
#endif
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

        // ⚠️ lvgl_port_add_disp_dsi 需要真正的 DPI 面板句柄来注册传输完成回调；
        //    传 vendor 包装句柄会解引用空指针崩溃。
        esp_lcd_panel_handle_t dpi_panel = esp_lcd_axs15260_get_dpi_panel(panel);
        display_ = new Axs15260Display(panel_io, dpi_panel ? dpi_panel : panel, panel,
                                       DISPLAY_WIDTH, DISPLAY_HEIGHT);
    }

    // LVGL 读回调：只返回缓存，不访问 I2C
    static void TouchReadCb(lv_indev_t* indev, lv_indev_data_t* data) {
        (void)indev;
        data->point.x = s_touch_x;
        data->point.y = s_touch_y;
        data->state = s_touch_state;
    }

    // 驱动 INT 回调（ISR 上下文）：唤醒读取任务
    static void IRAM_ATTR TouchIsrCb(axs15260_touch_handle_t handle, void* ctx) {
        (void)handle; (void)ctx;
        if (s_touch_task) {
            BaseType_t woken = pdFALSE;
            vTaskNotifyGiveFromISR(s_touch_task, &woken);
            portYIELD_FROM_ISR(woken);
        }
    }

    // ⚠️ AXS15260 空闲时盲读 I2C 会让内部寄存器指针漫游、返回确定性乱帧，
    //    所以只能在 INT 事件后读，且 LVGL indev 用 EVENT 模式只读缓存。
    static void TouchTask(void* arg) {
        (void)arg;
        for (;;) {
            ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
            do {
                axs15260_touch_data_t td = {};
                if (axs15260_touch_read(s_touch, &td) != ESP_OK || td.point_num == 0) {
                    continue;
                }
                const axs15260_touch_point_t* p = &td.points[0];
                s_touch_x = p->x;
                s_touch_y = p->y;
                s_touch_state = (p->event == AXS15260_TOUCH_EVT_UP) ? LV_INDEV_STATE_RELEASED
                                                                    : LV_INDEV_STATE_PRESSED;
                if (s_indev && lvgl_port_lock(0)) {
                    lv_indev_read(s_indev);
                    lvgl_port_unlock();
                }
            } while (ulTaskNotifyTake(pdFALSE, 0) > 0);
        }
    }

    void InitializeTouch() {
        ESP_LOGI(TAG, "初始化 AXS15260 内置触摸（SDA=%d SCL=%d INT=%d）",
                 TOUCH_I2C_SDA_PIN, TOUCH_I2C_SCL_PIN, TOUCH_INT_GPIO);
        axs15260_touch_config_t cfg = {
            .i2c_sda = TOUCH_I2C_SDA_PIN,
            .i2c_scl = TOUCH_I2C_SCL_PIN,
            // ⚠️ 触摸复位与 LCD 共用 GPIO26，面板初始化时已一并复位。
            //    这里必须传 NC，否则驱动再打一次复位脉冲会把 LCD 一起复位成黑屏。
            .rst_gpio = GPIO_NUM_NC,
            .int_gpio = TOUCH_INT_GPIO,
            .i2c_port = I2C_NUM_1,
            .i2c_freq_hz = AXS15260_TOUCH_I2C_FREQ_HZ,
            .x_max = DISPLAY_WIDTH,
            .y_max = DISPLAY_HEIGHT,
            .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
        };
        if (axs15260_touch_new(&cfg, &touch_) != ESP_OK) {
            ESP_LOGW(TAG, "AXS15260 触摸初始化失败（检查接线与地址 0x3B），继续启动");
            return;
        }
        s_touch = touch_;

        if (xTaskCreate(TouchTask, "axs_touch", 4096, nullptr, 5, &touch_task_) != pdPASS) {
            ESP_LOGW(TAG, "创建触摸任务失败");
            axs15260_touch_del(touch_);
            touch_ = s_touch = nullptr;
            return;
        }
        s_touch_task = touch_task_;

        if (lvgl_port_lock(0)) {
            touch_indev_ = lv_indev_create();
            lv_indev_set_type(touch_indev_, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(touch_indev_, TouchReadCb);
            lv_indev_set_mode(touch_indev_, LV_INDEV_MODE_EVENT);
            lv_indev_set_display(touch_indev_, lv_display_get_default());
            s_indev = touch_indev_;
            lvgl_port_unlock();
        }

        if (axs15260_touch_register_cb(touch_, TouchIsrCb, nullptr) != ESP_OK) {
            ESP_LOGW(TAG, "注册触摸 INT 回调失败");
            return;
        }
        ESP_LOGI(TAG, "AXS15260 触摸已按 INT 事件模式接入 LVGL");
    }

public:
    SilaP4C5_6_2inBoard() {
        codec_i2c_bus_ = CreateI2cBus(I2C_NUM_0, AUDIO_CODEC_I2C_SDA_PIN, AUDIO_CODEC_I2C_SCL_PIN);
        InitializeDisplay();
        InitializeTouch();
        GetBacklight()->RestoreBrightness();
        ReminderController::GetInstance().RegisterTools();
        ESP_LOGI(TAG, "SilaP4C5 6.2 寸板级初始化完成");
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8389AudioCodec audio_codec(
            codec_i2c_bus_, I2C_NUM_0,
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8389_ADDR,
            false,   // 本板 MCLK 未连线，ES8389 从 BCLK/LRCK 派生内部时钟
#ifdef CONFIG_TOUCH_ONLY_INTERRUPTION
            false);  // 触摸打断模式只采集麦克风，不建立 AEC 参考通道。
#else
            true);   // 打开 DAC 回放参考通道，供设备端 AEC 使用
#endif
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        (void)level;
        // 本板为 USB-C 供电桌搭设备，保持 C5 Wi-Fi 性能模式（WIFI_PS_NONE），
        // 避免空闲/对话状态切换反复下发 SDIO RPC 开关省电，防止高负载下 RPC 超时触发重启。
        auto& wifi = WifiManager::GetInstance();
        if (!wifi.IsConnected()) {
            wifi_perf_ps_applied_ = false;
            return;
        }
        if (!wifi_perf_ps_applied_) {
            WifiBoard::SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
            wifi_perf_ps_applied_ = true;
        }
    }

private:
    bool wifi_perf_ps_applied_ = false;
};

DECLARE_BOARD(SilaP4C5_6_2inBoard);
