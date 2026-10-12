// -*- coding: utf-8 -*-
// 🛡️ 防撕裂显示实现。
//
// 旧方案（esp_lvgl_port 局部刷新，多数屏 avoid_tearing=false）把每个局部区域经
// draw_bitmap 拷进 DPI 正在扫描的帧缓冲：IDF 5.5.5 与 6.1 的 dpi_panel_draw_bitmap
// 都写 fbs[cur_fb_index]，扫描和改写同时发生，拖动/动画时画面撕裂。现改为：
//   1. LVGL DIRECT 模式渲染到一块逻辑分辨率整屏缓冲（PSRAM），旋转后 LVGL 自动换宽高；
//   2. 每帧最后一个脏区 flush 时，PPA 把整帧按显示旋转写入 DPI 后台帧缓冲；
//   3. draw_bitmap 传帧缓冲自身指针，驱动只做 Cache 回写并切换下一帧扫描地址，不拷贝；
//   4. 换下的缓冲须再经过 2 次帧完成回调才视为退出扫描，之后才可再写。
// 依据：IDF 5.5.5 / 6.1 的 esp_lcd_panel_dpi.c，DMA 每帧结束时才按 cur_fb_index 重新挂接
// 扫描链表并触发帧完成回调；提交与该中断同时发生时，第 1 次回调可能仍在扫旧缓冲。
// ⚠️ 依赖 DPI 驱动"传入帧缓冲指针即切换扫描地址"的行为，升级 IDF 时需复核。

#include "lcd_display.h"

#include <stdbool.h>

#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "lcd_display";

#define LCD_DISPLAY_FB_COUNT     2
// PSRAM 侧按 L2 Cache 行（本工程配置 128B）对齐：PPA 输出缓冲地址与大小都必须满足
#define LCD_DISPLAY_ALIGN        128
#define LCD_DISPLAY_SYNC_WARN_MS 100

static esp_lcd_panel_handle_t s_dpi_panel;
static uint8_t *s_fb[LCD_DISPLAY_FB_COUNT];
static size_t s_fb_bytes;
static uint32_t s_h_res;
static uint32_t s_v_res;
static uint32_t s_fb_w;       // DPI 帧缓冲每行像素数（窄屏可大于 s_h_res）
static uint32_t s_fb_x_off;   // 画面在帧缓冲中的起始列
static uint32_t s_bytes_per_pixel;
static ppa_srm_color_mode_t s_ppa_cm;
static uint8_t s_fb_front;   // 面板初始化后从 fb0 扫描
static bool s_fb_retiring[LCD_DISPLAY_FB_COUNT];
static uint32_t s_fb_retired_at[LCD_DISPLAY_FB_COUNT];
static ppa_client_handle_t s_ppa;
static SemaphoreHandle_t s_frame_done_sem;
static volatile uint32_t s_frame_done_count;

// DPI 每帧 DMA 结束时调用，在 ISR 中执行
static bool IRAM_ATTR lcd_display_frame_done_cb(esp_lcd_panel_handle_t panel,
                                                esp_lcd_dpi_panel_event_data_t *edata,
                                                void *user_ctx)
{
    (void)panel;
    (void)edata;
    (void)user_ctx;
    s_frame_done_count++;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_frame_done_sem, &woken);
    return woken == pdTRUE;
}

// 等待后台帧缓冲退出扫描。超时只告警并继续等，绝不改写可能仍在扫描的缓冲。
static void lcd_display_wait_fb_writable(uint8_t idx)
{
    if (!s_fb_retiring[idx]) {
        return;
    }
    const int64_t start_us = esp_timer_get_time();
    bool warned = false;
    while ((uint32_t)(s_frame_done_count - s_fb_retired_at[idx]) < 2) {
        xSemaphoreTake(s_frame_done_sem, pdMS_TO_TICKS(10));
        if (!warned && esp_timer_get_time() - start_us >= LCD_DISPLAY_SYNC_WARN_MS * 1000) {
            ESP_LOGW(TAG, "⚠️ 显示同步：等待 DPI 帧完成超过 %d ms，继续等待以免改写扫描中的帧缓冲"
                     "（持续出现请检查面板 DPI 时序）", LCD_DISPLAY_SYNC_WARN_MS);
            warned = true;
        }
    }
    s_fb_retiring[idx] = false;
}

static ppa_srm_rotation_angle_t lcd_display_ppa_angle(lv_display_rotation_t rot)
{
    // 与 esp_lvgl_port 2.7.x 的 sw_rotate 映射一致（LV 90 -> PPA ANGLE_90），朝向与旧固件相同
    switch (rot) {
    case LV_DISPLAY_ROTATION_90:
        return PPA_SRM_ROTATION_ANGLE_90;
    case LV_DISPLAY_ROTATION_180:
        return PPA_SRM_ROTATION_ANGLE_180;
    case LV_DISPLAY_ROTATION_270:
        return PPA_SRM_ROTATION_ANGLE_270;
    default:
        return PPA_SRM_ROTATION_ANGLE_0;
    }
}

static void lcd_display_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)area;
    // DIRECT 模式下 px_map 是整屏缓冲起点；只在本帧最后一个脏区时整帧提交
    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    const uint8_t back = s_fb_front ^ 1;
    lcd_display_wait_fb_writable(back);

    const uint32_t w = lv_display_get_horizontal_resolution(disp);
    const uint32_t h = lv_display_get_vertical_resolution(disp);
    const uint32_t stride = lv_display_get_buf_active(disp)->header.stride;
    const ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = px_map,
            .pic_w = stride / s_bytes_per_pixel,
            .pic_h = h,
            .block_w = w,
            .block_h = h,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = s_ppa_cm,
        },
        .out = {
            .buffer = s_fb[back],
            .buffer_size = s_fb_bytes,
            .pic_w = s_fb_w,
            .pic_h = s_v_res,
            .block_offset_x = s_fb_x_off,
            .block_offset_y = 0,
            .srm_cm = s_ppa_cm,
        },
        .rotation_angle = lcd_display_ppa_angle(lv_display_get_rotation(disp)),
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };

    esp_err_t ret = ppa_do_scale_rotate_mirror(s_ppa, &srm);
    if (ret == ESP_OK) {
        // 传入帧缓冲自身指针：驱动只做 Cache 回写并切换下一帧扫描地址
        ret = esp_lcd_panel_draw_bitmap(s_dpi_panel, 0, 0, s_fb_w, s_v_res, s_fb[back]);
    }
    if (ret == ESP_OK) {
        s_fb_retiring[s_fb_front] = true;
        s_fb_retired_at[s_fb_front] = s_frame_done_count;
        s_fb_front = back;
    } else {
        ESP_LOGE(TAG, "❌ 显示提交失败：PPA 整帧旋转或帧缓冲切换出错，原因=%s",
                 esp_err_to_name(ret));
    }
    lv_display_flush_ready(disp);
}

lv_display_t *lcd_display_create(esp_lcd_panel_handle_t dpi_panel, uint32_t h_res,
                                 uint32_t v_res, uint32_t fb_h_res, uint32_t fb_x_offset,
                                 lv_color_format_t cf)
{
    ESP_RETURN_ON_FALSE(dpi_panel && !s_dpi_panel, NULL, TAG, "参数无效或显示已创建");
    ESP_RETURN_ON_FALSE(cf == LV_COLOR_FORMAT_RGB565 || cf == LV_COLOR_FORMAT_RGB888, NULL, TAG,
                        "不支持的颜色格式 %d，仅支持 RGB565/RGB888", (int)cf);

    s_h_res = h_res;
    s_v_res = v_res;
    s_fb_w = fb_h_res ? fb_h_res : h_res;
    s_fb_x_off = fb_x_offset;
    ESP_RETURN_ON_FALSE(s_fb_x_off + h_res <= s_fb_w, NULL, TAG,
                        "可见区越界：起始列 %lu + 宽 %lu > 帧缓冲宽 %lu", (unsigned long)s_fb_x_off,
                        (unsigned long)h_res, (unsigned long)s_fb_w);
    s_bytes_per_pixel = (cf == LV_COLOR_FORMAT_RGB888) ? 3 : 2;
    s_ppa_cm = (cf == LV_COLOR_FORMAT_RGB888) ? PPA_SRM_COLOR_MODE_RGB888 : PPA_SRM_COLOR_MODE_RGB565;
    // DPI 帧缓冲按扫描宽度；LVGL 缓冲只需可见区大小
    s_fb_bytes = (size_t)s_fb_w * v_res * s_bytes_per_pixel;
    const size_t lv_buf_bytes = (size_t)h_res * v_res * s_bytes_per_pixel;
    ESP_RETURN_ON_FALSE(s_fb_bytes % LCD_DISPLAY_ALIGN == 0, NULL, TAG,
                        "帧缓冲大小 %u 字节未按 %d 字节对齐，PPA 无法直写", (unsigned)s_fb_bytes,
                        LCD_DISPLAY_ALIGN);

    void *fb0 = NULL;
    void *fb1 = NULL;
    ESP_RETURN_ON_FALSE(esp_lcd_dpi_panel_get_frame_buffer(dpi_panel, LCD_DISPLAY_FB_COUNT,
                                                           &fb0, &fb1) == ESP_OK,
                        NULL, TAG, "获取 DPI 双帧缓冲失败：确认面板 DPI num_fbs = 2 且句柄为 DPI 面板");
    s_fb[0] = fb0;
    s_fb[1] = fb1;

    s_frame_done_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_frame_done_sem, NULL, TAG, "创建帧同步信号量失败");

    const ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    ESP_RETURN_ON_FALSE(ppa_register_client(&ppa_cfg, &s_ppa) == ESP_OK, NULL, TAG,
                        "注册 PPA 旋转客户端失败");

    esp_lcd_dpi_panel_event_callbacks_t cbs = {0};
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
    cbs.on_refresh_done = lcd_display_frame_done_cb;
#else
    cbs.on_frame_buf_complete = lcd_display_frame_done_cb;
#endif
    ESP_RETURN_ON_FALSE(esp_lcd_dpi_panel_register_event_callbacks(dpi_panel, &cbs, NULL) == ESP_OK,
                        NULL, TAG, "注册 DPI 帧完成回调失败");

    uint8_t *lv_buf = heap_caps_aligned_alloc(LCD_DISPLAY_ALIGN, lv_buf_bytes,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(lv_buf, NULL, TAG, "分配 LVGL 整屏缓冲失败（需要 %u 字节 PSRAM）",
                        (unsigned)lv_buf_bytes);

    lv_display_t *disp = lv_display_create(h_res, v_res);
    ESP_RETURN_ON_FALSE(disp, NULL, TAG, "创建 LVGL 显示失败");
    lv_display_set_color_format(disp, cf);
    lv_display_set_buffers(disp, lv_buf, NULL, lv_buf_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, lcd_display_flush_cb);
    s_dpi_panel = dpi_panel;

    ESP_LOGI(TAG, "🛡️ 防撕裂显示就绪：%lux%lu %s，DPI 双帧缓冲 2x%u 字节 + LVGL 整屏缓冲 %u 字节（PSRAM）",
             (unsigned long)h_res, (unsigned long)v_res,
             cf == LV_COLOR_FORMAT_RGB888 ? "RGB888" : "RGB565",
             (unsigned)s_fb_bytes, (unsigned)lv_buf_bytes);
    if (s_fb_w != h_res) {
        ESP_LOGI(TAG, "📐 窄屏源极偏移：DPI 每行 %lu 像素，可见区为第 %lu～%lu 列",
                 (unsigned long)s_fb_w, (unsigned long)s_fb_x_off,
                 (unsigned long)(s_fb_x_off + h_res - 1));
    }
    return disp;
}
