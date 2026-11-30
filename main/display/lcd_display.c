// -*- coding: utf-8 -*-
// 🛡️ 防撕裂显示实现。
//
// 旧方案（esp_lvgl_port 局部刷新，多数屏 avoid_tearing=false）把每个局部区域经
// draw_bitmap 拷进 DPI 正在扫描的帧缓冲：IDF 5.5.5 与 6.1 的 dpi_panel_draw_bitmap
// 都写 fbs[cur_fb_index]，扫描和改写同时发生，拖动/动画时画面撕裂。现改为：
//   1. LVGL DIRECT 模式渲染到一块逻辑分辨率整屏缓冲（PSRAM），旋转后 LVGL 自动换宽高；
//   2. 每帧最后一个脏区 flush 时，PPA 按显示旋转把脏区写入 DPI 后台帧缓冲。后台缓冲上次
//      写入是在两帧之前，所以要写「本帧 + 上一帧」脏区（去重合并）；合计达到整屏、脏区
//      过多或旋转刚变化时整帧写；
//   3. draw_bitmap 传帧缓冲自身指针且只给 1 行：驱动只回写这一行 Cache 并切换下一帧
//      扫描地址，不拷贝（帧缓冲只由 PPA 经 DMA 写入，CPU 从不写，无需整帧回写）；
//   4. 换下的缓冲须再经过 2 次帧完成回调才视为退出扫描，之后才可再写。
// 依据：IDF 5.5.5 / 6.1 的 esp_lcd_panel_dpi.c，DMA 每帧结束时才按 cur_fb_index 重新挂接
// 扫描链表并触发帧完成回调；提交与该中断同时发生时，第 1 次回调可能仍在扫旧缓冲。
// ⚠️ 依赖 DPI 驱动"传入帧缓冲指针即切换扫描地址"的行为，升级 IDF 时需复核。
//
// 脏区合并与旋转坐标映射参考 esp32p4c5_aibox 仓库 lcd_tearfree.c（4d5e4541）。该实现只等
// 1 次回调，需把 LVGL 任务与 DPI 中断绑在同一核心避免竞态；本模块按第 4 条等 2 次回调，
// 跨核也成立，因此不要求绑核。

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
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "lcd_display";

#define LCD_DISPLAY_FB_COUNT     2
// PSRAM 侧按 L2 Cache 行（本工程配置 128B）对齐：PPA 输出缓冲地址与大小都必须满足
#define LCD_DISPLAY_ALIGN        128
#define LCD_DISPLAY_SYNC_WARN_MS 100
#define LCD_DISPLAY_SYNC_TIMEOUT_MS 250
#define LCD_DISPLAY_RETRY_MS      500
// 每帧最多记录的脏区数，与 LVGL 的 LV_INV_BUF_SIZE 一致（超出时 LVGL 自己会整屏刷新）
#define LCD_DISPLAY_MAX_AREAS    32

// 🧪 1 = 每 5 秒打印帧数、每帧写入比例、等待与 PPA 耗时，用于评估帧率
#ifndef LCD_DISPLAY_STATS
#define LCD_DISPLAY_STATS        0
#endif

typedef struct {
    lv_area_t areas[LCD_DISPLAY_MAX_AREAS];
    int cnt;
    bool full;
} lcd_display_dirty_t;

static esp_lcd_panel_handle_t s_dpi_panel;
static uint8_t *s_fb[LCD_DISPLAY_FB_COUNT];
static size_t s_fb_bytes;
static size_t s_ppa_fb_bytes;
static uint32_t s_h_res;
static uint32_t s_v_res;
static uint32_t s_fb_w;       // DPI 帧缓冲每行像素数（窄屏可大于 s_h_res）
static uint32_t s_fb_x_off;   // 画面在帧缓冲中的起始列
static uint32_t s_bytes_per_pixel;
static ppa_srm_color_mode_t s_ppa_cm;
static uint8_t s_fb_front;
static bool s_fb_retiring[LCD_DISPLAY_FB_COUNT];
static uint32_t s_fb_retired_at[LCD_DISPLAY_FB_COUNT];
static ppa_client_handle_t s_ppa;
static SemaphoreHandle_t s_frame_done_sem;
static StaticSemaphore_t s_frame_done_storage;
static volatile uint32_t s_frame_done_count;
static lv_timer_t *s_retry_timer;
static int64_t s_last_error_us;
static lcd_display_dirty_t s_dirty_cur;    // 本帧脏区（逻辑坐标）
static lcd_display_dirty_t s_dirty_prev;   // 上一帧脏区，只写进了另一块帧缓冲
static uint8_t s_force_full = 2;           // 首帧与旋转后，两块帧缓冲都整帧写一次
#if LCD_DISPLAY_STATS
static uint32_t s_st_frames;
static uint32_t s_st_full;
static uint64_t s_st_px;
static int64_t s_st_wait_us;
static int64_t s_st_copy_us;
static int64_t s_st_last_us;
#endif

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

// 超时后放弃本次提交；缓冲仍保持退役状态，刷新恢复前绝不改写。
static esp_err_t lcd_display_wait_fb_writable(uint8_t idx)
{
    if (!s_fb_retiring[idx]) {
        return ESP_OK;
    }
    const int64_t start_us = esp_timer_get_time();
    bool warned = false;
    while ((uint32_t)(s_frame_done_count - s_fb_retired_at[idx]) < 2) {
        xSemaphoreTake(s_frame_done_sem, pdMS_TO_TICKS(10));
        if (esp_timer_get_time() - start_us >= LCD_DISPLAY_SYNC_TIMEOUT_MS * 1000) {
            return ESP_ERR_TIMEOUT;
        }
        if (!warned && esp_timer_get_time() - start_us >= LCD_DISPLAY_SYNC_WARN_MS * 1000) {
            ESP_LOGW(TAG, "⚠️ 显示同步：等待 DPI 帧完成超过 %d ms，继续等待以免改写扫描中的帧缓冲"
                     "（持续出现请检查面板 DPI 时序）", LCD_DISPLAY_SYNC_WARN_MS);
            warned = true;
        }
    }
    s_fb_retiring[idx] = false;
    return ESP_OK;
}

static void lcd_display_retry_cb(lv_timer_t *timer)
{
    lv_display_t *disp = lv_timer_get_user_data(timer);
    lv_timer_pause(timer);
    lv_obj_invalidate(lv_display_get_screen_active(disp));
}

static void lcd_display_retry(esp_err_t ret)
{
    const int64_t now = esp_timer_get_time();
    if (!s_last_error_us || now - s_last_error_us >= 1000000) {
        ESP_LOGE(TAG, "显示提交失败，保留扫描缓冲并延后重试：%s", esp_err_to_name(ret));
        s_last_error_us = now;
    }
    s_dirty_cur = (lcd_display_dirty_t){0};
    s_dirty_prev = (lcd_display_dirty_t){0};
    s_force_full = 2;
    lv_timer_reset(s_retry_timer);
    lv_timer_resume(s_retry_timer);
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

static void lcd_display_dirty_add(lcd_display_dirty_t *d, const lv_area_t *a)
{
    if (d->full) {
        return;
    }
    if (d->cnt >= LCD_DISPLAY_MAX_AREAS) {
        d->full = true;
        return;
    }
    d->areas[d->cnt++] = *a;
}

// 矩形运算自行实现：LVGL 9.5 的 lv_area_is_on / lv_area_join 位于私有头文件
static inline bool lcd_display_area_in(const lv_area_t *in, const lv_area_t *holder)
{
    return in->x1 >= holder->x1 && in->y1 >= holder->y1 &&
           in->x2 <= holder->x2 && in->y2 <= holder->y2;
}

static inline bool lcd_display_area_overlap(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

// 把 a 并入列表：被已有区域包含则丢弃；与某块重叠且外包框不大于两者面积之和时合并
// （与 LVGL 合并无效区的判据一致），否则追加。返回 false 表示列表已满。
static bool lcd_display_list_add(lv_area_t *list, int *cnt, const lv_area_t *a)
{
    for (int i = 0; i < *cnt; i++) {
        if (lcd_display_area_in(a, &list[i])) {
            return true;
        }
        if (lcd_display_area_overlap(a, &list[i])) {
            const lv_area_t u = {
                .x1 = LV_MIN(a->x1, list[i].x1),
                .y1 = LV_MIN(a->y1, list[i].y1),
                .x2 = LV_MAX(a->x2, list[i].x2),
                .y2 = LV_MAX(a->y2, list[i].y2),
            };
            if (lv_area_get_size(&u) <= lv_area_get_size(a) + lv_area_get_size(&list[i])) {
                list[i] = u;
                return true;
            }
        }
    }
    if (*cnt >= LCD_DISPLAY_MAX_AREAS * 2) {
        return false;
    }
    list[(*cnt)++] = *a;
    return true;
}

// 把逻辑坐标 area 从 LVGL 缓冲经 PPA 写进帧缓冲 fb。物理坐标映射与 esp_lvgl_port 2.7.x
// 的 lcd_ppa.c 一致，再叠加窄屏的帧缓冲起始列。
static esp_err_t lcd_display_copy_area(lv_display_t *disp, const uint8_t *px_map, uint8_t *fb,
                                       const lv_area_t *area)
{
    const lv_display_rotation_t rot = lv_display_get_rotation(disp);
    const int32_t hres = lv_display_get_horizontal_resolution(disp);
    const int32_t vres = lv_display_get_vertical_resolution(disp);
    const uint32_t stride = lv_display_get_buf_active(disp)->header.stride;

    lv_area_t a = *area;
    a.x1 = LV_MAX(a.x1, 0);
    a.y1 = LV_MAX(a.y1, 0);
    a.x2 = LV_MIN(a.x2, hres - 1);
    a.y2 = LV_MIN(a.y2, vres - 1);
    if (a.x2 < a.x1 || a.y2 < a.y1) {
        return ESP_OK;
    }

    int32_t ox = a.x1;
    int32_t oy = a.y1;
    switch (rot) {
    case LV_DISPLAY_ROTATION_90:
        ox = a.y1;
        oy = hres - a.x2 - 1;
        break;
    case LV_DISPLAY_ROTATION_180:
        ox = hres - a.x2 - 1;
        oy = vres - a.y2 - 1;
        break;
    case LV_DISPLAY_ROTATION_270:
        ox = vres - a.y2 - 1;
        oy = a.x1;
        break;
    default:
        break;
    }

    const ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = px_map,
            .pic_w = stride / s_bytes_per_pixel,
            .pic_h = vres,
            .block_w = lv_area_get_width(&a),
            .block_h = lv_area_get_height(&a),
            .block_offset_x = a.x1,
            .block_offset_y = a.y1,
            .srm_cm = s_ppa_cm,
        },
        .out = {
            .buffer = fb,
            .buffer_size = s_ppa_fb_bytes,
            .pic_w = s_fb_w,
            .pic_h = s_v_res,
            .block_offset_x = s_fb_x_off + ox,
            .block_offset_y = oy,
            .srm_cm = s_ppa_cm,
        },
        .rotation_angle = lcd_display_ppa_angle(rot),
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_scale_rotate_mirror(s_ppa, &srm);
}

// 一帧渲染完成：等后台缓冲退出扫描 → 写入脏区 → 切换扫描地址
static void lcd_display_present(lv_display_t *disp, const uint8_t *px_map)
{
#if LCD_DISPLAY_STATS
    const int64_t t0 = esp_timer_get_time();
#endif
    const uint8_t back = s_fb_front ^ 1;
    esp_err_t ret = lcd_display_wait_fb_writable(back);
    if (ret != ESP_OK) {
        lcd_display_retry(ret);
        return;
    }
#if LCD_DISPLAY_STATS
    const int64_t t1 = esp_timer_get_time();
#endif

    const lv_area_t all = {
        .x1 = 0,
        .y1 = 0,
        .x2 = lv_display_get_horizontal_resolution(disp) - 1,
        .y2 = lv_display_get_vertical_resolution(disp) - 1,
    };
    static lv_area_t list[LCD_DISPLAY_MAX_AREAS * 2];
    int n = 0;
    bool full = s_force_full || s_dirty_cur.full || s_dirty_prev.full;
    for (int i = 0; !full && i < s_dirty_cur.cnt; i++) {
        full = !lcd_display_list_add(list, &n, &s_dirty_cur.areas[i]);
    }
    for (int i = 0; !full && i < s_dirty_prev.cnt; i++) {
        full = !lcd_display_list_add(list, &n, &s_dirty_prev.areas[i]);
    }
    uint32_t px = 0;
    for (int i = 0; !full && i < n; i++) {
        px += lv_area_get_size(&list[i]);
    }

    // 合计达到整屏时单次整帧写，省去多次 PPA 调度
    if (full || px >= lv_area_get_size(&all)) {
        full = true;
        px = lv_area_get_size(&all);
        ret = lcd_display_copy_area(disp, px_map, s_fb[back], &all);
    } else {
        for (int i = 0; i < n && ret == ESP_OK; i++) {
            ret = lcd_display_copy_area(disp, px_map, s_fb[back], &list[i]);
        }
    }
#if LCD_DISPLAY_STATS
    const int64_t t2 = esp_timer_get_time();
#endif
    if (ret == ESP_OK) {
        // 帧缓冲自身指针 + 1 行：驱动只回写首行 Cache 并切换下一帧扫描地址
        ret = esp_lcd_panel_draw_bitmap(s_dpi_panel, 0, 0, s_fb_w, 1, s_fb[back]);
    }
    if (ret == ESP_OK) {
        lv_timer_pause(s_retry_timer);
        s_fb_retiring[s_fb_front] = true;
        s_fb_retired_at[s_fb_front] = s_frame_done_count;
        s_fb_front = back;
        s_dirty_prev = s_dirty_cur;
        if (s_force_full) {
            s_force_full--;
        }
    } else {
        lcd_display_retry(ret);
    }
    s_dirty_cur.cnt = 0;
    s_dirty_cur.full = false;

#if LCD_DISPLAY_STATS
    s_st_frames++;
    s_st_full += full;
    s_st_px += px;
    s_st_wait_us += t1 - t0;
    s_st_copy_us += t2 - t1;
    if (t2 - s_st_last_us >= 5000000) {
        ESP_LOGI(TAG, "📊 显示统计：%lu 帧/%.1fs，每帧写入 %.0f%% 屏（整帧 %lu 次），"
                 "等待均值 %.2fms，PPA 均值 %.2fms，旋转 %d°",
                 (unsigned long)s_st_frames, (t2 - s_st_last_us) / 1e6,
                 100.0 * s_st_px / s_st_frames / lv_area_get_size(&all), (unsigned long)s_st_full,
                 s_st_wait_us / 1000.0 / s_st_frames, s_st_copy_us / 1000.0 / s_st_frames,
                 (int)lv_display_get_rotation(disp) * 90);
        s_st_frames = 0;
        s_st_full = 0;
        s_st_px = 0;
        s_st_wait_us = 0;
        s_st_copy_us = 0;
        s_st_last_us = t2;
    }
#endif
}

static void lcd_display_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    // DIRECT 模式下 px_map 是整屏缓冲起点，area 是本次脏区（逻辑坐标）
    lcd_display_dirty_add(&s_dirty_cur, area);
    if (lv_display_flush_is_last(disp)) {
        lcd_display_present(disp, px_map);
    }
    lv_display_flush_ready(disp);
}

// 旋转或分辨率变化后脏区坐标系改变，两块帧缓冲都整帧重写一次
static void lcd_display_resolution_cb(lv_event_t *e)
{
    (void)e;
    s_dirty_cur.cnt = 0;
    s_dirty_cur.full = false;
    s_dirty_prev.cnt = 0;
    s_dirty_prev.full = false;
    s_force_full = 2;
}

// 其他任务（触摸、按键）改界面后立即唤醒 LVGL 任务，否则它最长要睡满 task_max_sleep_ms
static void lcd_display_wake_cb(lv_event_t *e)
{
    (void)e;
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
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
    void *fb0 = NULL;
    void *fb1 = NULL;
    ESP_RETURN_ON_FALSE(esp_lcd_dpi_panel_get_frame_buffer(dpi_panel, LCD_DISPLAY_FB_COUNT,
                                                           &fb0, &fb1) == ESP_OK,
                        NULL, TAG, "获取 DPI 双帧缓冲失败：确认面板 DPI num_fbs = 2 且句柄为 DPI 面板");
    // IDF 6.1 的 DPI 分配会给不足一行 Cache 的帧尾留填充。PPA 需对齐长度，
    // 先验证实际容量，DPI 扫描与 LVGL 坐标仍按原始像素尺寸。
    s_ppa_fb_bytes = (s_fb_bytes + LCD_DISPLAY_ALIGN - 1) & ~(size_t)(LCD_DISPLAY_ALIGN - 1);
    ESP_RETURN_ON_FALSE(heap_caps_get_allocated_size(fb0) >= s_ppa_fb_bytes &&
                        heap_caps_get_allocated_size(fb1) >= s_ppa_fb_bytes, NULL, TAG,
                        "DPI 帧缓冲未留足 PPA 对齐空间，需要 %u 字节", (unsigned)s_ppa_fb_bytes);
    s_fb[0] = fb0;
    s_fb[1] = fb1;

    esp_err_t ret = ESP_OK;
    uint8_t *lv_buf = NULL;
    lv_display_t *disp = NULL;
    bool callbacks_registered = false;
    // 回调注销时另一核心的 ISR 可能仍在退出，静态信号量保证该窗口内句柄仍有效。
    if (!s_frame_done_sem) {
        s_frame_done_sem = xSemaphoreCreateBinaryStatic(&s_frame_done_storage);
    }

    const ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    ESP_GOTO_ON_ERROR(ppa_register_client(&ppa_cfg, &s_ppa), fail, TAG,
                      "注册 PPA 旋转客户端失败");

    lv_buf = heap_caps_aligned_alloc(LCD_DISPLAY_ALIGN, lv_buf_bytes,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_GOTO_ON_FALSE(lv_buf, ESP_ERR_NO_MEM, fail, TAG,
                      "分配 LVGL 整屏缓冲失败（需要 %u 字节 PSRAM）", (unsigned)lv_buf_bytes);
    disp = lv_display_create(h_res, v_res);
    ESP_GOTO_ON_FALSE(disp, ESP_ERR_NO_MEM, fail, TAG, "创建 LVGL 显示失败");
    s_retry_timer = lv_timer_create(lcd_display_retry_cb, LCD_DISPLAY_RETRY_MS, disp);
    ESP_GOTO_ON_FALSE(s_retry_timer, ESP_ERR_NO_MEM, fail, TAG, "创建显示重试定时器失败");
    lv_timer_pause(s_retry_timer);

    s_frame_done_count = 0;
    s_last_error_us = 0;
    s_dirty_cur = (lcd_display_dirty_t){0};
    s_dirty_prev = (lcd_display_dirty_t){0};
    s_force_full = 2;

    esp_lcd_dpi_panel_event_callbacks_t cbs = {0};
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
    cbs.on_refresh_done = lcd_display_frame_done_cb;
#else
    cbs.on_frame_buf_complete = lcd_display_frame_done_cb;
#endif
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(dpi_panel, &cbs, NULL),
                      fail, TAG, "注册 DPI 帧完成回调失败");
    callbacks_registered = true;
    // 视频可能从任意帧缓冲退出。先只切扫描地址，不写像素，后台缓冲再等两次完成事件。
    // 适配 IDF 5.5.5/6.1 的 DPI 地址切换语义，升级 IDF 后需复核。
    ESP_GOTO_ON_ERROR(esp_lcd_panel_draw_bitmap(dpi_panel, 0, 0, s_fb_w, 1, s_fb[0]),
                      fail, TAG, "切换 LVGL 初始扫描缓冲失败");
    s_fb_front = 0;
    s_fb_retiring[0] = false;
    s_fb_retiring[1] = true;
    s_fb_retired_at[1] = s_frame_done_count;
    lv_display_set_color_format(disp, cf);
    lv_display_set_buffers(disp, lv_buf, NULL, lv_buf_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, lcd_display_flush_cb);
    lv_display_add_event_cb(disp, lcd_display_resolution_cb, LV_EVENT_RESOLUTION_CHANGED, NULL);
    lv_display_add_event_cb(disp, lcd_display_wake_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(disp, lcd_display_wake_cb, LV_EVENT_REFR_REQUEST, NULL);
    s_dpi_panel = dpi_panel;
#if LCD_DISPLAY_STATS
    s_st_last_us = esp_timer_get_time();
#endif

    ESP_LOGI(TAG, "🛡️ 防撕裂显示就绪：%lux%lu %s，DPI 双帧缓冲 2x%u 字节 + LVGL 整屏缓冲 %u 字节（PSRAM），"
             "按脏区写后台帧缓冲",
             (unsigned long)h_res, (unsigned long)v_res,
             cf == LV_COLOR_FORMAT_RGB888 ? "RGB888" : "RGB565",
             (unsigned)s_fb_bytes, (unsigned)lv_buf_bytes);
    if (s_fb_w != h_res) {
        ESP_LOGI(TAG, "📐 窄屏源极偏移：DPI 每行 %lu 像素，可见区为第 %lu～%lu 列",
                 (unsigned long)s_fb_w, (unsigned long)s_fb_x_off,
                 (unsigned long)(s_fb_x_off + h_res - 1));
    }
    return disp;

fail:
    if (callbacks_registered) {
        const esp_lcd_dpi_panel_event_callbacks_t empty = {0};
        esp_lcd_dpi_panel_register_event_callbacks(dpi_panel, &empty, NULL);
    }
    if (s_retry_timer) {
        lv_timer_delete(s_retry_timer);
        s_retry_timer = NULL;
    }
    if (disp) {
        lv_display_delete(disp);
    }
    heap_caps_free(lv_buf);
    if (s_ppa) {
        ppa_unregister_client(s_ppa);
        s_ppa = NULL;
    }
    ESP_LOGE(TAG, "显示创建失败，已回收初始化资源：%s", esp_err_to_name(ret));
    return NULL;
}
