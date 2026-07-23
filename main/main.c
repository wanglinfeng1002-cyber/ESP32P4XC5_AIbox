// -*- coding: utf-8 -*-
// ESP32-P4 + AXS15260D 6.2 寸 MIPI-DSI 屏幕 + USB 副屏或 OV2710 视频直显。

#include "app_video.h"
#include "axs15260_lcd.h"
#include "config.h"
#include "driver/i2c_master.h"
#include "driver/ppa.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_types.h"
#include "esp_log.h"
#include "esp_private/esp_cache_private.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pmu_axp2101.h"
#include "sdkconfig.h"
#if CONFIG_APP_USB_SCREEN_MODE
#include "usb_screen.h"
#endif

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static const char *TAG = "Axs15260Display";

#if !CONFIG_APP_USB_SCREEN_MODE

#define CAM_FB_COUNT CONFIG_EXAMPLE_CAM_BUF_COUNT

// 官方 camera->DSI 示例的关键思路是让视频热路径绕过 LVGL，直接更新 DSI framebuffer。
// AXS15260D 使用 RGB888 双 framebuffer，PPA 把摄像头 RGB565 裁切、旋转并转换后直写。
#define CAM_DRAW_BUF_COUNT 2
#define CAM_LCD_DRAW_BYTES (AXS15260_LCD_H_RES * AXS15260_LCD_V_RES * 3)

static esp_lcd_panel_handle_t s_lcd_panel = NULL;
static ppa_client_handle_t s_ppa_client = NULL;
static uint8_t *s_draw_buf[CAM_DRAW_BUF_COUNT] = {NULL};
static size_t s_draw_buf_size = CAM_LCD_DRAW_BYTES;
static bool s_draw_buf_is_panel_fb = false;
static uint8_t s_draw_idx = 1;          // panel 初始化默认从 fb0 输出，首帧写 fb1 避免边写边扫。
static uint32_t s_crop_x = 0;
static uint32_t s_crop_y = 0;
static uint32_t s_crop_w = AXS15260_LCD_V_RES;
static uint32_t s_crop_h = AXS15260_LCD_H_RES;
static float s_ppa_scale_x = 1.0f;
static float s_ppa_scale_y = 1.0f;
static int s_scaler_state = 0;          // 0=未初始化 1=就绪 2=失败放弃

#endif // !CONFIG_APP_USB_SCREEN_MODE

// I2C1 总线：AXP2101 电源管理（两种模式共用，副屏也需要给面板/背光相关电源域上电）
static i2c_master_bus_handle_t create_touch_pmu_i2c_bus(void)
{
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = TOUCH_I2C_SDA_PIN,
        .scl_io_num = TOUCH_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = 1 },
    };

    i2c_master_bus_handle_t bus = NULL;
    esp_err_t ret = i2c_new_master_bus(&i2c_cfg, &bus);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C1 总线创建失败：动作=初始化AXP2101总线，原因=%s", esp_err_to_name(ret));
        return NULL;
    }

    ESP_LOGI(TAG, "I2C1 总线已创建：SDA=GPIO%d SCL=GPIO%d，用于 AXP2101",
             TOUCH_I2C_SDA_PIN, TOUCH_I2C_SCL_PIN);
    return bus;
}

#if !CONFIG_APP_USB_SCREEN_MODE

static esp_err_t prepare_draw_buffers(void)
{
    if (s_lcd_panel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    void *fb0 = NULL;
    void *fb1 = NULL;
    esp_err_t ret = esp_lcd_dpi_panel_get_frame_buffer(s_lcd_panel, CAM_DRAW_BUF_COUNT, &fb0, &fb1);
    if (ret == ESP_OK && fb0 != NULL && fb1 != NULL) {
        s_draw_buf[0] = (uint8_t *)fb0;
        s_draw_buf[1] = (uint8_t *)fb1;
        s_draw_buf_is_panel_fb = true;
        s_draw_idx = 1;
        ESP_LOGI(TAG, "DSI 双 framebuffer 已接入视频直刷：fb0=%p fb1=%p", fb0, fb1);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "获取 DSI framebuffer 失败：原因=%s，退回独立 PPA 缓冲+DMA2D刷屏",
             esp_err_to_name(ret));

    size_t align = 64;
    if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &align) != ESP_OK || align == 0) {
        align = 64;
    }
    s_draw_buf_size = (CAM_LCD_DRAW_BYTES + align - 1) & ~(align - 1);
    for (int i = 0; i < CAM_DRAW_BUF_COUNT; i++) {
        s_draw_buf[i] = heap_caps_aligned_calloc(align, 1, s_draw_buf_size,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        if (s_draw_buf[i] == NULL) {
            ESP_LOGE(TAG, "视频绘制缓冲分配失败：index=%d size=%u", i, (unsigned)s_draw_buf_size);
            return ESP_ERR_NO_MEM;
        }
    }
    s_draw_buf_is_panel_fb = false;
    s_draw_idx = 0;
    ESP_LOGI(TAG, "独立 PPA 视频缓冲已就绪：size=%u x%d", (unsigned)s_draw_buf_size, CAM_DRAW_BUF_COUNT);
    return ESP_OK;
}

// 首帧时按相机实际分辨率初始化 PPA 裁切通路。AXS15260D 原生坐标为 452x1280，
// 先从横屏相机画面中心裁出 1280x452，再逆时针旋转为面板原生方向。
static esp_err_t camera_scaler_init(uint32_t src_w, uint32_t src_h)
{
    if (src_w < AXS15260_LCD_V_RES || src_h < AXS15260_LCD_H_RES) {
        ESP_LOGE(TAG, "摄像头分辨率过小：%lux%lu，无法裁切旋转到 %dx%d",
                 (unsigned long)src_w, (unsigned long)src_h,
                 AXS15260_LCD_H_RES, AXS15260_LCD_V_RES);
        return ESP_FAIL;
    }

    s_crop_w = AXS15260_LCD_V_RES;
    s_crop_h = AXS15260_LCD_H_RES;
    s_crop_x = (src_w - s_crop_w) / 2;
    s_crop_y = (src_h - s_crop_h) / 2;
    s_ppa_scale_x = 1.0f;
    s_ppa_scale_y = 1.0f;

    ESP_RETURN_ON_ERROR(prepare_draw_buffers(), TAG, "视频绘制缓冲准备失败");

    ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    esp_err_t ret = ppa_register_client(&ppa_cfg, &s_ppa_client);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "PPA 客户端注册失败：%s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "PPA 中心裁切直显就绪：src=%lux%lu crop=(%lu,%lu %lux%lu) out=%dx%d panel_fb=%s",
             (unsigned long)src_w, (unsigned long)src_h,
             (unsigned long)s_crop_x, (unsigned long)s_crop_y,
             (unsigned long)s_crop_w, (unsigned long)s_crop_h,
             AXS15260_LCD_H_RES, AXS15260_LCD_V_RES,
             s_draw_buf_is_panel_fb ? "是" : "否");
    return ESP_OK;
}

static void camera_frame_cb(uint8_t *camera_buf,
                            uint8_t camera_buf_index,
                            uint32_t camera_width,
                            uint32_t camera_height,
                            size_t camera_buf_len,
                            void *user_data)
{
    (void)user_data;
    (void)camera_buf_index;
    (void)camera_buf_len;
    if (camera_buf == NULL || s_lcd_panel == NULL) {
        return;
    }

    // 惰性初始化（首帧才知道相机实际分辨率）；失败则放弃，不再每帧重试。
    if (s_scaler_state == 2) {
        return;
    }
    if (s_scaler_state == 0) {
        if (camera_scaler_init(camera_width, camera_height) == ESP_OK) {
            s_scaler_state = 1;
        } else {
            s_scaler_state = 2;
            return;
        }
    }

    // PPA 将中心 1280x452 区域逆时针旋转为面板原生 452x1280，并转换成 RGB888。
    const uint8_t out = s_draw_idx;
    ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = camera_buf,
            .pic_w = camera_width,
            .pic_h = camera_height,
            .block_w = s_crop_w,
            .block_h = s_crop_h,
            .block_offset_x = s_crop_x,
            .block_offset_y = s_crop_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = s_draw_buf[out],
            .buffer_size = s_draw_buf_size,
            .pic_w = AXS15260_LCD_H_RES,
            .pic_h = AXS15260_LCD_V_RES,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_90,
        .scale_x = s_ppa_scale_x,
        .scale_y = s_ppa_scale_y,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    if (ppa_do_scale_rotate_mirror(s_ppa_client, &srm) != ESP_OK) {
        return;
    }

    esp_err_t ret = esp_lcd_panel_draw_bitmap(s_lcd_panel, 0, 0,
                                              AXS15260_LCD_H_RES, AXS15260_LCD_V_RES,
                                              s_draw_buf[out]);
    if (ret != ESP_OK) {
        return;
    }

    s_draw_idx = (s_draw_idx + 1) % CAM_DRAW_BUF_COUNT;
}

static esp_err_t start_ov2710_preview(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));

    ESP_LOGI(TAG, "初始化 OV2710：SCCB=I2C%d SDA=GPIO%d SCL=GPIO%d",
             CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_PORT,
             CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_SDA_PIN,
             CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_SCL_PIN);

    esp_err_t ret = app_video_main(NULL);
    if (ret != ESP_OK) {
        return ret;
    }

    int video_fd = app_video_open(APP_VIDEO_CAM_DEV_PATH, APP_VIDEO_FMT);
    if (video_fd < 0) {
        return ESP_FAIL;
    }

    ret = app_video_set_bufs(video_fd, CAM_FB_COUNT, NULL);
    if (ret != ESP_OK) {
        return ret;
    }

    ESP_LOGI(TAG, "摄像头缓冲申请完成：count=%d buf_size=%" PRIu32 " free_heap=%lu",
             CAM_FB_COUNT, app_video_get_buf_size(), esp_get_free_heap_size());

    app_video_register_frame_operation_cb(camera_frame_cb);
    ret = app_video_stream_task_start(video_fd, 1, NULL);
    if (ret != ESP_OK) {
        return ret;
    }

    return ESP_OK;
}

#endif // !CONFIG_APP_USB_SCREEN_MODE

void app_main(void)
{
#if CONFIG_APP_USB_SCREEN_MODE
    ESP_LOGI(TAG, "ESP32-P4 AXS15260D 6.2 寸屏 + USB 扩展副屏启动");
#else
    ESP_LOGI(TAG, "ESP32-P4 AXS15260D 6.2 寸屏 + OV2710 视频直显启动");
#endif

    i2c_master_bus_handle_t touch_pmu_i2c_bus = create_touch_pmu_i2c_bus();
    if (touch_pmu_i2c_bus == NULL) {
        return;
    }

    esp_err_t ret = pmu_axp2101_init(touch_pmu_i2c_bus);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 初始化失败：原因=%s，外设电源可能异常", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "AXP2101 已开启外设电源：ALDO2=%dmV ALDO3=%dmV ALDO4=%dmV",
                 PMU_ALDO2_MV, PMU_ALDO3_MV, PMU_ALDO4_MV);
    }

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (axs15260_lcd_init(&panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "AXS15260D 屏幕初始化失败");
        return;
    }
    (void)io;

#if CONFIG_APP_USB_SCREEN_MODE
    ret = usb_screen_start(panel, touch_pmu_i2c_bus);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "USB 副屏启动失败：原因=%s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "USB 副屏已启动，PC 安装 IDD 驱动后即可作为扩展显示器");
    }
#else
    s_lcd_panel = panel;

    ret = start_ov2710_preview();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "OV2710 视频预览启动失败：原因=%s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "OV2710 视频预览已启动");
    }
#endif
}
