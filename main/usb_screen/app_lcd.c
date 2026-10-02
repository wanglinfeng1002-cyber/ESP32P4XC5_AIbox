/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏显示层：两级硬件流水线。
 * 级 1（调用方任务）：JPEG 硬件解码为面板色深，写入空闲解码槽位。
 * 级 2（内部显示任务）：PPA 硬件旋转/搬运，直写 DPI 三 framebuffer。
 * 色深与旋转角度随面板而定，见 panel_select.h。
 * 两级通过槽位队列衔接，解码第 N+1 帧与旋转第 N 帧并行。
 */

#include "app_lcd.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "jpeg_frame.h"
#include "display_buffers.h"

#include "driver/jpeg_decode.h"
#include "driver/ppa.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

static const char *TAG = "usb_screen_lcd";

// 旋转角度由面板决定（见 panel_select.h）：6.2 寸竖屏需转 90°，5.08 寸方屏不转。
#define PANEL_ROTATION       PANEL_USB_ROTATION
#define PANEL_FB_COUNT       USB_SCREEN_FRAMEBUFFERS
#define PANEL_FB_BYTES       ((size_t)EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES * PANEL_COLOR_BYTES)
#define DECODE_SLOT_COUNT    2

typedef struct {
    uint8_t *buf;
    size_t buf_size;
    uint16_t width;
    uint16_t height;
    uint32_t stride, rows, session;
    int64_t received_us, decode_start_us, decode_done_us;
} decode_slot_t;

static esp_lcd_panel_handle_t s_display = NULL;
static jpeg_decoder_handle_t s_jpeg_decoder = NULL;
static ppa_client_handle_t s_ppa_client = NULL;
static uint8_t *s_fb[PANEL_FB_COUNT] = {NULL};
static uint8_t s_fb_idx = 1;    // 面板初始化后从 fb0 扫描输出，首帧写 fb1 避免撕裂。

static decode_slot_t s_slots[DECODE_SLOT_COUNT];
static QueueHandle_t s_free_slots = NULL;
static QueueHandle_t s_filled_slots = NULL;
static TaskHandle_t s_display_task;
static SemaphoreHandle_t s_refresh_signal;
static portMUX_TYPE s_refresh_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_refresh_count;
static atomic_uint s_session, s_decode_dropped, s_decode_failed;
static bool s_callbacks_registered;

void app_lcd_set_session(uint32_t session)
{
    atomic_store(&s_session, session);
}

static bool IRAM_ATTR refresh_done(esp_lcd_panel_handle_t panel,
                                   esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    (void)panel; (void)event; (void)ctx;
    portENTER_CRITICAL_ISR(&s_refresh_lock);
    s_refresh_count++;
    portEXIT_CRITICAL_ISR(&s_refresh_lock);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_refresh_signal, &woken);
    return woken == pdTRUE;
}

static uint32_t refresh_count(void)
{
    portENTER_CRITICAL(&s_refresh_lock);
    uint32_t count = s_refresh_count;
    portEXIT_CRITICAL(&s_refresh_lock);
    return count;
}

static bool wait_refresh(uint32_t after)
{
    // IDF 5.5.4 的 draw_bitmap 只设置下一扫描地址，回调不携带 framebuffer 身份。
    // 提交返回后等两个边界，覆盖与 DMA 换址同时发生的竞争；不依赖 IDF 私有结构。
    const TickType_t start = xTaskGetTickCount();
    while ((uint32_t)(refresh_count() - after) < 2) {
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(100)) return false;
        xSemaphoreTake(s_refresh_signal, pdMS_TO_TICKS(10));
    }
    return true;
}

// 解码输出格式与面板色深保持一致，PPA 就只做旋转/搬运不做色深转换：
//   RGB888 面板（6.2 寸）——直解 24 位，避免 565 中转的量化色带；
//   RGB565 配置——直解 16 位，相比 RGB888 节省三分之一像素内存。
#define DECODE_BYTES_PER_PIXEL PANEL_COLOR_BYTES

static const jpeg_decode_cfg_t s_decode_cfg = {
    .output_format = PANEL_JPEG_OUT_FMT,
    // ⚠️ 必须是 BGR：配成 RGB 会红蓝互换（两种色深都一样）。
    .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
};

static uint32_t align_up_16(uint32_t value)
{
    return (value + 15U) & ~15U;
}

// 槽位从空闲队列取出后由当前任务独占，重分配是安全的。
static esp_err_t ensure_slot_buffer(decode_slot_t *slot,
                                    uint16_t width, uint16_t height)
{
    const size_t required =
        (size_t)align_up_16(width) * align_up_16(height) * DECODE_BYTES_PER_PIXEL;
    if (slot->buf != NULL && slot->buf_size >= required) {
        return ESP_OK;
    }

    free(slot->buf);
    slot->buf = NULL;
    slot->buf_size = 0;

    jpeg_decode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    size_t allocated = 0;
    slot->buf = jpeg_alloc_decoder_mem(required, &mem_cfg, &allocated);
    if (slot->buf == NULL) {
        ESP_LOGE(TAG, "JPEG 输出缓冲分配失败：输入=%ux%u，需求=%u字节",
                 width, height, (unsigned)required);
        return ESP_ERR_NO_MEM;
    }

    slot->buf_size = allocated;
    ESP_LOGI(TAG, "JPEG 解码槽位已分配：输入=%ux%u，容量=%u字节",
             width, height, (unsigned)slot->buf_size);
    return ESP_OK;
}

// PPA：把解码帧按面板方向旋转后直写目标 framebuffer（进出同色深，不做转换）。
static esp_err_t rotate_to_framebuffer(const decode_slot_t *slot,
                                       uint8_t *dst_fb)
{
    ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = slot->buf,
            .pic_w = slot->stride,
            .pic_h = slot->rows,
            .block_w = slot->width,
            .block_h = slot->height,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PANEL_PPA_COLOR_MODE,
        },
        .out = {
            .buffer = dst_fb,
            .buffer_size = PANEL_FB_BYTES,
            .pic_w = EXAMPLE_LCD_H_RES,
            .pic_h = EXAMPLE_LCD_V_RES,
            .srm_cm = PANEL_PPA_COLOR_MODE,
        },
        .rotation_angle = PANEL_ROTATION,
        // 输入与协商分辨率一致时即 1.0；异常尺寸帧按比例缩放兜底。
        // 输入是 Windows 帧、输出是面板帧；旋转 90/270 时两者宽高互换，
        // 所以分子取 PANEL_WIN_W/H（已按是否旋转折算好），不能写死。
        .scale_x = (float)PANEL_WIN_W / (float)slot->width,
        .scale_y = (float)PANEL_WIN_H / (float)slot->height,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_scale_rotate_mirror(s_ppa_client, &srm);
}

// 流水线级 2：等待已解码槽位，硬件旋转后提交 framebuffer 切换。
static void display_task(void *arg)
{
    (void)arg;
    uint32_t fps_count = 0, failed = 0;
    int64_t fps_start_us = esp_timer_get_time();
    int64_t decode_us = 0, ppa_us = 0, sync_us = 0, latency_us = 0, queue_us = 0;
    framebuffer_sync_t buffers = {0};
    uint8_t slot_idx = 0;

    while (1) {
        if (xQueueReceive(s_filled_slots, &slot_idx, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        decode_slot_t *slot = &s_slots[slot_idx];

        if (slot->session != atomic_load(&s_session)) {
            xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
            continue;
        }

        // 超时后继续等待同一次切换，绝不能把超时当完成而改写扫描中的缓冲。
        const int64_t sync_start = esp_timer_get_time();
        const uint8_t out = s_fb_idx;
        if (!framebuffer_sync_ready(&buffers, out, refresh_count()) &&
            !wait_refresh(buffers.retired_at[out])) {
            failed++;
            ESP_LOGW(TAG, "副屏等待刷新超时：保留扫描缓冲，丢弃本帧");
            xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
            continue;
        }
        const int64_t ppa_start = esp_timer_get_time();

        esp_err_t ret = rotate_to_framebuffer(slot, s_fb[out]);
        const int64_t ppa_done = esp_timer_get_time();
        if (ret == ESP_OK && slot->session != atomic_load(&s_session)) {
            xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
            continue;
        }
        if (ret == ESP_OK) {
            ret = esp_lcd_panel_draw_bitmap(s_display, 0, 0,
                                            EXAMPLE_LCD_H_RES,
                                            EXAMPLE_LCD_V_RES, s_fb[out]);
            if (ret == ESP_OK) {
                framebuffer_sync_submit(&buffers, out, refresh_count());
                s_fb_idx = (uint8_t)((out + 1) % PANEL_FB_COUNT);
            } else {
                ESP_LOGE(TAG, "副屏帧提交失败：原因=%s", esp_err_to_name(ret));
            }
        } else {
            ESP_LOGE(TAG, "PPA 旋转转换失败：输入=%ux%u，原因=%s",
                     slot->width, slot->height, esp_err_to_name(ret));
        }

        if (ret != ESP_OK) {
            failed++;
            xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
            continue;
        }
        const int64_t now_us = esp_timer_get_time();
        decode_us += slot->decode_done_us - slot->decode_start_us;
        queue_us += slot->decode_start_us - slot->received_us + sync_start - slot->decode_done_us;
        ppa_us += ppa_done - ppa_start;
        sync_us += ppa_start - sync_start;
        latency_us += now_us - slot->received_us;
        fps_count++;
        xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
        if (now_us - fps_start_us >= 5000000) {
            ESP_LOGI(TAG, "副屏提交统计：%.1f帧/秒，平均排队/解码/PPA/换帧等待=%.2f/%.2f/%.2f/%.2f毫秒，"
                     "收完至提交=%.2f毫秒，解码丢帧=%u，解码失败=%u，显示失败=%" PRIu32,
                     fps_count * 1000000.0 / (now_us - fps_start_us),
                     queue_us / (1000.0 * fps_count), decode_us / (1000.0 * fps_count),
                     ppa_us / (1000.0 * fps_count), sync_us / (1000.0 * fps_count),
                     latency_us / (1000.0 * fps_count), atomic_exchange(&s_decode_dropped, 0),
                     atomic_exchange(&s_decode_failed, 0), failed);
            fps_count = failed = 0;
            decode_us = ppa_us = sync_us = latency_us = queue_us = 0;
            fps_start_us = now_us;
        }
    }
}

// 流水线级 1：解码进空闲槽位后立即返回，调用方可马上归还 USB 帧缓冲。
void app_lcd_draw(uint8_t *buf, uint32_t len, uint16_t width, uint16_t height,
                   uint32_t session, int64_t received_us)
{
    if (session != atomic_load(&s_session)) return;
    jpeg_frame_info_t info;
    if (!jpeg_frame_info(buf, len, &info) || info.width != width || info.height != height ||
        width != CONFIG_USB_EXTEND_SCREEN_WIDTH || height != CONFIG_USB_EXTEND_SCREEN_HEIGHT) {
        // 只接受协商的完整帧，避免把局部更新误当整屏缩放，也防止外部尺寸伪造。
        atomic_fetch_add(&s_decode_failed, 1);
        return;
    }

    uint8_t slot_idx = 0;
    if (xQueueReceive(s_free_slots, &slot_idx, 0) != pdTRUE) {
        // 显示端落后时回收未显示的过期解码帧复用，最新帧优先，不阻塞排队。
        if (xQueueReceive(s_filled_slots, &slot_idx, 0) != pdTRUE) {
            atomic_fetch_add(&s_decode_dropped, 1);
            return;
        }
        atomic_fetch_add(&s_decode_dropped, 1);
    }
    decode_slot_t *slot = &s_slots[slot_idx];

    esp_err_t ret = ensure_slot_buffer(slot, width, height);
    if (ret != ESP_OK) {
        xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
        return;
    }

    uint32_t out_size = 0;
    slot->decode_start_us = esp_timer_get_time();
    ret = jpeg_decoder_process(s_jpeg_decoder, &s_decode_cfg, buf, len,
                               slot->buf, slot->buf_size, &out_size);
    slot->decode_done_us = esp_timer_get_time();
    if (ret != ESP_OK || out_size != info.stride * info.rows * DECODE_BYTES_PER_PIXEL) {
        if (ret == ESP_OK) ret = ESP_ERR_INVALID_SIZE;
        atomic_fetch_add(&s_decode_failed, 1);
        ESP_LOGW(TAG, "JPEG 帧解码失败：输入=%ux%u，长度=%" PRIu32 "，原因=%s",
                 width, height, len, esp_err_to_name(ret));
        xQueueSend(s_free_slots, &slot_idx, portMAX_DELAY);
        return;
    }

    slot->width = width;
    slot->height = height;
    slot->stride = info.stride;
    slot->rows = info.rows;
    slot->session = session;
    slot->received_us = received_us;
    xQueueSend(s_filled_slots, &slot_idx, portMAX_DELAY);
}

static esp_err_t draw_boot_background(void)
{
    // 开机蓝底。RGB888 的 framebuffer 字节序是 B、G、R；RGB565 则是小端 16 位。
    uint8_t *fb = s_fb[0];
#if PANEL_COLOR_BYTES == 2
    const uint16_t blue565 = 0x0019;   // R0 G0 B25 → 与 RGB888 的 B=200 同亮度
    for (size_t i = 0; i < PANEL_FB_BYTES; i += 2) {
        fb[i + 0] = (uint8_t)(blue565 & 0xFF);
        fb[i + 1] = (uint8_t)(blue565 >> 8);
    }
#else
    for (size_t i = 0; i < PANEL_FB_BYTES; i += 3) {
        fb[i + 0] = 200;
        fb[i + 1] = 0;
        fb[i + 2] = 0;
    }
#endif
    // draw_bitmap 传入 framebuffer 自身指针时仅做 cache 回写与扫描切换，无拷贝。
    return esp_lcd_panel_draw_bitmap(s_display, 0, 0,
                                     EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES,
                                     s_fb[0]);
}

esp_err_t app_lcd_init(esp_lcd_panel_handle_t panel)
{
    esp_err_t ret = ESP_OK;
    ESP_RETURN_ON_FALSE(panel != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "输入面板句柄为空");
    ESP_RETURN_ON_FALSE(s_display == NULL, ESP_ERR_INVALID_STATE, TAG, "显示层已初始化");
    ESP_RETURN_ON_FALSE(CONFIG_USB_EXTEND_SCREEN_WIDTH == PANEL_WIN_W &&
                        CONFIG_USB_EXTEND_SCREEN_HEIGHT == PANEL_WIN_H,
                        ESP_ERR_INVALID_ARG, TAG, "USB 协商分辨率与所选面板不一致");
    s_display = panel;

    void *fb0 = NULL;
    void *fb1 = NULL;
    void *fb2 = NULL;
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, PANEL_FB_COUNT,
                                                           &fb0, &fb1, &fb2),
                        fail, TAG, "获取 DPI 三 framebuffer 失败");
    ESP_GOTO_ON_FALSE(fb0 != NULL && fb1 != NULL && fb2 != NULL, ESP_FAIL, fail, TAG,
                        "DPI framebuffer 指针为空");
    s_fb[0] = (uint8_t *)fb0;
    s_fb[1] = (uint8_t *)fb1;
    s_fb[2] = (uint8_t *)fb2;
    s_fb_idx = 1;

    jpeg_decode_engine_cfg_t decoder_cfg = {
        .intr_priority = 1,
        .timeout_ms = 80,
    };
    ESP_GOTO_ON_ERROR(jpeg_new_decoder_engine(&decoder_cfg, &s_jpeg_decoder),
                        fail, TAG, "创建 JPEG 硬件解码器失败");

    ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    ESP_GOTO_ON_ERROR(ppa_register_client(&ppa_cfg, &s_ppa_client), fail, TAG,
                        "注册 PPA 客户端失败");

    s_free_slots = xQueueCreate(DECODE_SLOT_COUNT, sizeof(uint8_t));
    s_filled_slots = xQueueCreate(DECODE_SLOT_COUNT, sizeof(uint8_t));
    s_refresh_signal = xSemaphoreCreateBinary();
    ESP_GOTO_ON_FALSE(s_free_slots != NULL && s_filled_slots != NULL && s_refresh_signal,
                        ESP_ERR_NO_MEM, fail, TAG, "创建流水线队列或刷新信号失败");
    for (uint8_t i = 0; i < DECODE_SLOT_COUNT; ++i) {
        // 启动时预分配，不在每次分辨率变化时反复释放和申请 PSRAM。
        ESP_GOTO_ON_ERROR(ensure_slot_buffer(&s_slots[i], CONFIG_USB_EXTEND_SCREEN_WIDTH,
                          CONFIG_USB_EXTEND_SCREEN_HEIGHT), fail, TAG, "预分配解码槽位失败");
        xQueueSend(s_free_slots, &i, 0);
    }

    const esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_refresh_done = refresh_done};
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL),
                      fail, TAG, "注册刷新完成事件失败");
    s_callbacks_registered = true;

    ESP_GOTO_ON_ERROR(draw_boot_background(), fail, TAG,
                        "绘制副屏启动背景失败");

    ESP_GOTO_ON_FALSE(
        xTaskCreatePinnedToCore(display_task, "usb_disp", 4096, NULL,
                                CONFIG_VENDOR_TASK_PRIORITY, &s_display_task, 0) == pdPASS,
        ESP_ERR_NO_MEM, fail, TAG, "创建副屏显示任务失败");

    ESP_LOGI(TAG, "USB 副屏显示层已就绪：Windows=%dx%d，" PANEL_NAME " 物理屏=%dx%d，解码/旋转两级流水线",
             CONFIG_USB_EXTEND_SCREEN_WIDTH,
             CONFIG_USB_EXTEND_SCREEN_HEIGHT,
             EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    return ESP_OK;
fail:
    app_lcd_deinit();
    return ret;
}

void app_lcd_deinit(void)
{
    if (s_callbacks_registered) {
        const esp_lcd_dpi_panel_event_callbacks_t callbacks = {0};
        esp_lcd_dpi_panel_register_event_callbacks(s_display, &callbacks, NULL);
        s_callbacks_registered = false;
    }
    if (s_display_task) vTaskDelete(s_display_task);
    s_display_task = NULL;
    if (s_free_slots) vQueueDelete(s_free_slots);
    if (s_filled_slots) vQueueDelete(s_filled_slots);
    if (s_refresh_signal) vSemaphoreDelete(s_refresh_signal);
    s_free_slots = s_filled_slots = NULL;
    s_refresh_signal = NULL;
    for (int i = 0; i < DECODE_SLOT_COUNT; ++i) {
        free(s_slots[i].buf);
        s_slots[i] = (decode_slot_t){0};
    }
    if (s_ppa_client) ppa_unregister_client(s_ppa_client);
    if (s_jpeg_decoder) jpeg_del_decoder_engine(s_jpeg_decoder);
    s_ppa_client = NULL;
    s_jpeg_decoder = NULL;
    s_display = NULL;
}
