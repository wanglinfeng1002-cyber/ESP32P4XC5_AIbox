// -*- coding: utf-8 -*-
// ESP32-P4 MIPI-DSI 屏 + MIPI CSI 摄像头视频直显。屏型由 menuconfig 选，摄像头自动探测。

#include "app_video.h"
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
#include "lcd_panel.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static const char *TAG = "CamPreview";

#define CAM_FB_COUNT CONFIG_EXAMPLE_CAM_BUF_COUNT

// 官方 camera->DSI 示例的关键思路是让视频热路径绕过 LVGL，直接更新 DSI framebuffer。
// 这里优先把 PPA 输出写入 DPI panel 自带的双 framebuffer，draw_bitmap 只做 cache 同步和 FB 切换。
// 面板分辨率在运行期由描述符给出，退回缓冲按已支持面板的最大分辨率静态取上限。
#define CAM_DRAW_BUF_COUNT 2
#define CAM_LCD_DRAW_BYTES_MAX (LCD_PANEL_MAX_H_RES * LCD_PANEL_MAX_V_RES * 2)

static const lcd_panel_desc_t *s_panel = NULL;   // 当前面板描述符，app_main 里赋值
static esp_lcd_panel_handle_t s_lcd_panel = NULL;
static ppa_client_handle_t s_ppa_client = NULL;
static uint8_t *s_draw_buf[CAM_DRAW_BUF_COUNT] = {NULL};
static size_t s_draw_buf_size = CAM_LCD_DRAW_BYTES_MAX;
static bool s_draw_buf_is_panel_fb = false;
static uint8_t s_draw_idx = 1;          // panel 初始化默认从 fb0 输出，首帧写 fb1 避免边写边扫。
static uint32_t s_crop_x = 0;
static uint32_t s_crop_y = 0;
static uint32_t s_crop_w = 0;
static uint32_t s_crop_h = 0;
static float s_ppa_scale_x = 1.0f;
static float s_ppa_scale_y = 1.0f;
static int s_scaler_state = 0;          // 0=未初始化 1=就绪 2=失败放弃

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

// 面板自检：绕开摄像头与 PPA，直接往 DSI framebuffer 填纯色。
// 能看到红/绿/蓝/白依次切换 = 面板、DSI 时序、draw_bitmap 切帧都正常，问题在视频通路；
// 依然全黑 = 问题在面板初始化或 DSI 链路本身（多半是屏型选错了）。
// 换屏或改显示链路后如需复查，把这里改成 1。
#define PANEL_COLOR_TEST_ENABLE 0

#if PANEL_COLOR_TEST_ENABLE
static void panel_color_test(esp_lcd_panel_handle_t panel)
{
    void *fb[CAM_DRAW_BUF_COUNT] = {NULL};
    esp_err_t ret = esp_lcd_dpi_panel_get_frame_buffer(panel, CAM_DRAW_BUF_COUNT, &fb[0], &fb[1]);
    if (ret != ESP_OK || fb[0] == NULL || fb[1] == NULL) {
        ESP_LOGE(TAG, "面板自检失败：取 framebuffer 出错，原因=%s", esp_err_to_name(ret));
        return;
    }

    // RGB565 纯色：红 绿 蓝 白
    static const uint16_t kColors[] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    static const char *kNames[] = {"红", "绿", "蓝", "白"};
    const size_t px_count = (size_t)s_panel->h_res * s_panel->v_res;

    ESP_LOGW(TAG, "===== 面板纯色自检开始（每色 1.5 秒，共 6 秒）=====");
    for (size_t i = 0; i < sizeof(kColors) / sizeof(kColors[0]); ++i) {
        uint16_t *buf = (uint16_t *)fb[i % CAM_DRAW_BUF_COUNT];
        for (size_t p = 0; p < px_count; ++p) {
            buf[p] = kColors[i];
        }
        ret = esp_lcd_panel_draw_bitmap(panel, 0, 0,
                                        s_panel->h_res, s_panel->v_res, buf);
        ESP_LOGW(TAG, "面板自检：刷 %s 色 fb=%p 结果=%s",
                 kNames[i], buf, esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    ESP_LOGW(TAG, "===== 面板纯色自检结束，转入摄像头预览 =====");
}
#endif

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
    const size_t need = (size_t)s_panel->h_res * s_panel->v_res * 2;
    s_draw_buf_size = (need + align - 1) & ~(align - 1);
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

// 首帧时按相机实际分辨率初始化 PPA 裁切通路。摄像头型号由 SCCB 自动探测，
// 分辨率是运行期从 V4L2 读回来的，所以这里对任意「摄像头 x 面板」组合都成立：
// 摄像头够大就中心裁切（scale=1，接近硬件拷贝），不够大则整帧等比缩放。
static esp_err_t camera_scaler_init(uint32_t src_w, uint32_t src_h)
{
    const uint32_t dst_w = s_panel->h_res;
    const uint32_t dst_h = s_panel->v_res;

    if (src_w >= dst_w && src_h >= dst_h) {
        s_crop_w = dst_w;
        s_crop_h = dst_h;
        s_ppa_scale_x = 1.0f;
        s_ppa_scale_y = 1.0f;
    } else {
        // 摄像头比屏小：取源图能覆盖的最大同比例区域，再由 PPA 放大到整屏。
        const float scale = (float)dst_w / (float)src_w > (float)dst_h / (float)src_h
                                ? (float)dst_w / (float)src_w
                                : (float)dst_h / (float)src_h;
        s_crop_w = (uint32_t)(dst_w / scale);
        s_crop_h = (uint32_t)(dst_h / scale);
        if (s_crop_w > src_w) {
            s_crop_w = src_w;
        }
        if (s_crop_h > src_h) {
            s_crop_h = src_h;
        }
        s_ppa_scale_x = (float)dst_w / (float)s_crop_w;
        s_ppa_scale_y = (float)dst_h / (float)s_crop_h;
    }
    s_crop_x = (src_w - s_crop_w) / 2;
    s_crop_y = (src_h - s_crop_h) / 2;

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

    ESP_LOGI(TAG, "PPA 直显就绪：面板=%s src=%lux%lu crop=(%lu,%lu %lux%lu) scale=%.2fx%.2f out=%ux%u panel_fb=%s",
             s_panel->name,
             (unsigned long)src_w, (unsigned long)src_h,
             (unsigned long)s_crop_x, (unsigned long)s_crop_y,
             (unsigned long)s_crop_w, (unsigned long)s_crop_h,
             s_ppa_scale_x, s_ppa_scale_y,
             s_panel->h_res, s_panel->v_res,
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

    // PPA 把裁切区送到输出 framebuffer。摄像头不小于面板时 scale=1，成本接近硬件拷贝。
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
            .pic_w = s_panel->h_res,
            .pic_h = s_panel->v_res,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = s_ppa_scale_x,
        .scale_y = s_ppa_scale_y,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    if (ppa_do_scale_rotate_mirror(s_ppa_client, &srm) != ESP_OK) {
        return;
    }

    esp_err_t ret = esp_lcd_panel_draw_bitmap(s_lcd_panel, 0, 0,
                                              s_panel->h_res, s_panel->v_res,
                                              s_draw_buf[out]);
    if (ret != ESP_OK) {
        return;
    }

    s_draw_idx = (s_draw_idx + 1) % CAM_DRAW_BUF_COUNT;
}

// 摄像头型号不写死：sdkconfig 里 OV2710 与 SC2336 的驱动都编进固件，
// esp_video 启动时按 SCCB 地址探测（OV2710=0x36 / SC2336=0x30），谁在用谁。
static esp_err_t start_camera_preview(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));

    ESP_LOGI(TAG, "初始化摄像头（自动探测 OV2710/SC2336）：SCCB=I2C%d SDA=GPIO%d SCL=GPIO%d",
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

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-P4 AXP2101 摄像头电源初始化");

    i2c_master_bus_handle_t touch_pmu_i2c_bus = create_touch_pmu_i2c_bus();
    if (touch_pmu_i2c_bus == NULL) {
        return;
    }

    esp_err_t ret = axp2101_init(touch_pmu_i2c_bus);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AXP2101 摄像头电源开启失败：原因=%s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "AXP2101 摄像头电源已就绪：ALDO2=%dmV ALDO3=%dmV ALDO4=%dmV",
                 PMU_ALDO2_MV, PMU_ALDO3_MV, PMU_ALDO4_MV);
    }

    s_panel = lcd_panel_get_selected();

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (s_panel->init(&panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "面板初始化失败：%s", s_panel->name);
        return;
    }
    (void)io;
    s_lcd_panel = panel;

#if PANEL_COLOR_TEST_ENABLE
    panel_color_test(panel);
#endif

    ret = start_camera_preview();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "摄像头预览启动失败：原因=%s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "摄像头视频预览已启动");
    }
}
