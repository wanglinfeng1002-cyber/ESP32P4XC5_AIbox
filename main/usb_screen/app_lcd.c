/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * 由 usb_extend_screen 示例 app_lcd_p4.c 裁剪：不再自建面板，
 * 复用本工程 st7703_lcd_init() 创建好的面板与其 DPI 双缓冲。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/ppa.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_types.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/jpeg_decode.h"
#include "app_lcd.h"

static const char *TAG = "usb_screen_lcd";

static esp_lcd_panel_handle_t display_handle = NULL;
static jpeg_decoder_handle_t jpgd_handle = NULL;
static ppa_client_handle_t ppa_client = NULL;

static jpeg_decode_cfg_t decode_cfg = {
    .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
    .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
};

static uint32_t out_size = 0;
static void *lcd_buffer[EXAMPLE_LCD_BUF_NUM];
static uint8_t *decode_buffer = NULL;
static size_t decode_buffer_size = 0;
static uint8_t buf_index = 0;

// 用纯色填满一块 RGB565 framebuffer（开机自检用）
static void fill_rgb565(void *buf, uint16_t color, size_t pixels)
{
    uint16_t *p = (uint16_t *)buf;
    for (size_t i = 0; i < pixels; i++) {
        p[i] = color;
    }
}

static uint32_t align_up_16(uint32_t value)
{
    return (value + 15U) & ~15U;
}

static esp_err_t ensure_decode_buffer(uint16_t width, uint16_t height)
{
    const size_t required = (size_t)width * align_up_16(height) * EXAMPLE_LCD_BIT_PER_PIXEL / 8;
    if (decode_buffer != NULL && decode_buffer_size >= required) {
        return ESP_OK;
    }

    free(decode_buffer);
    decode_buffer = NULL;
    decode_buffer_size = 0;

    jpeg_decode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    size_t allocated = 0;
    decode_buffer = (uint8_t *)jpeg_alloc_decoder_mem(required, &mem_cfg, &allocated);
    if (decode_buffer == NULL) {
        ESP_LOGE(TAG, "JPEG 输出缓冲分配失败：输入=%ux%u size=%u", width, height, (unsigned)required);
        return ESP_ERR_NO_MEM;
    }
    decode_buffer_size = allocated;
    ESP_LOGI(TAG, "JPEG 输出缓冲已分配：输入=%ux%u aligned_h=%lu size=%u",
             width, height, (unsigned long)align_up_16(height), (unsigned)decode_buffer_size);
    return ESP_OK;
}

static esp_err_t scale_to_lcd(void *src, uint16_t src_w, uint16_t src_h, void *dst)
{
    const float scale_w = (float)EXAMPLE_LCD_H_RES / (float)src_w;
    const float scale_h = (float)EXAMPLE_LCD_V_RES / (float)src_h;
    const float scale = scale_w < scale_h ? scale_w : scale_h;
    uint32_t out_w = (uint32_t)((float)src_w * scale);
    uint32_t out_h = (uint32_t)((float)src_h * scale);
    if (out_w == 0 || out_h == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (out_w > EXAMPLE_LCD_H_RES) {
        out_w = EXAMPLE_LCD_H_RES;
    }
    if (out_h > EXAMPLE_LCD_V_RES) {
        out_h = EXAMPLE_LCD_V_RES;
    }

    fill_rgb565(dst, 0x0000, (size_t)EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES);

    ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = src,
            .pic_w = src_w,
            .pic_h = align_up_16(src_h),
            .block_w = src_w,
            .block_h = src_h,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = dst,
            .buffer_size = EXAMPLE_LCD_BUF_LEN,
            .pic_w = EXAMPLE_LCD_H_RES,
            .pic_h = EXAMPLE_LCD_V_RES,
            .block_offset_x = (EXAMPLE_LCD_H_RES - out_w) / 2,
            .block_offset_y = (EXAMPLE_LCD_V_RES - out_h) / 2,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = scale,
        .scale_y = scale,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };

    esp_err_t ret = ppa_do_scale_rotate_mirror(ppa_client, &srm);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "PPA 缩放贴屏失败：输入=%ux%u 输出=%lux%lu 偏移=(%lu,%lu) 原因=%s",
                 src_w, src_h, (unsigned long)out_w, (unsigned long)out_h,
                 (unsigned long)srm.out.block_offset_x, (unsigned long)srm.out.block_offset_y,
                 esp_err_to_name(ret));
        return ret;
    }

    return ESP_OK;
}

void app_lcd_draw(uint8_t *buf, uint32_t len, uint16_t width, uint16_t height)
{
    static int fps_count = 0;
    static int64_t start_time = 0;
    fps_count++;
    if (fps_count == 50) {
        int64_t end_time = esp_timer_get_time();
        ESP_LOGI(TAG, "display fps: %f", 1000000.0 / ((end_time - start_time) / 50.0));
        start_time = end_time;
        fps_count = 0;
    }

    esp_err_t ret = ensure_decode_buffer(width, height);
    if (ret != ESP_OK) {
        return;
    }

    ret = jpeg_decoder_process(jpgd_handle, &decode_cfg, buf, len,
                               decode_buffer, decode_buffer_size, &out_size);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "JPEG 解码失败：输入=%ux%u len=%"PRIu32" 原因=%s",
                 width, height, len, esp_err_to_name(ret));
        return;
    }

    ret = scale_to_lcd(decode_buffer, width, height, lcd_buffer[buf_index]);
    if (ret != ESP_OK) {
        return;
    }

    esp_lcd_panel_draw_bitmap(display_handle, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, lcd_buffer[buf_index]);

    buf_index = (buf_index + 1) == EXAMPLE_LCD_BUF_NUM ? 0 : (buf_index + 1);
}

esp_err_t app_lcd_init(esp_lcd_panel_handle_t panel)
{
    if (panel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    display_handle = panel;

    jpeg_decode_engine_cfg_t decode_eng_cfg = {
        .intr_priority = 1,
        .timeout_ms = 50,
    };
    esp_err_t ret = jpeg_new_decoder_engine(&decode_eng_cfg, &jpgd_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "JPEG 解码器创建失败：%s", esp_err_to_name(ret));
        return ret;
    }

    ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    ret = ppa_register_client(&ppa_cfg, &ppa_client);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "PPA 缩放客户端创建失败：%s", esp_err_to_name(ret));
        return ret;
    }

    // 直接复用面板自带的 2 个 DPI framebuffer 作为解码目标，实现零拷贝切帧。
    ret = esp_lcd_dpi_panel_get_frame_buffer(display_handle, 2, &lcd_buffer[0], &lcd_buffer[1]);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "获取 DPI framebuffer 失败：%s", esp_err_to_name(ret));
        return ret;
    }

    // 开机自检：把两块 framebuffer 刷成纯深蓝，证明显示通路正常（收到第一帧前保持此画面）。
    // 深蓝 RGB565 = 0x0019（R=0 G=0 B=~0xC8），醒目且不刺眼。
    const uint16_t boot_color = 0x0019;
    const size_t pixels = (size_t)EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES;
    for (int i = 0; i < EXAMPLE_LCD_BUF_NUM; i++) {
        fill_rgb565(lcd_buffer[i], boot_color, pixels);
    }
    esp_lcd_panel_draw_bitmap(display_handle, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, lcd_buffer[0]);

    ESP_LOGI(TAG, "USB 副屏显示层就绪：%dx%d RGB565 fb0=%p fb1=%p（已刷开机自检色，等待 PC 推帧）",
             EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, lcd_buffer[0], lcd_buffer[1]);
    return ESP_OK;
}
