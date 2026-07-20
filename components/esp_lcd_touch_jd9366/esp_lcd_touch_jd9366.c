// -*- coding: utf-8 -*-
/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_lcd_touch_jd9366.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define JD9366T_ID             0x9032
#define JD9366T_TOUCH_DATA_LEN 60
#define JD9366T_TOUCH_DATA_REG 0x20021120

static const char *TAG = "jd9366_touch";
static uint32_t s_touch_frame_log_count = 0;
static uint32_t s_touch_read_error_count = 0;

static esp_err_t jd9366_enter_backdoor(esp_lcd_touch_handle_t tp);
static esp_err_t jd9366_read_chip_id(esp_lcd_touch_handle_t tp, uint16_t *chip_id);
static esp_err_t touch_jd9366_read_data(esp_lcd_touch_handle_t tp);
static bool touch_jd9366_get_xy(esp_lcd_touch_handle_t tp, uint16_t *x,
                                uint16_t *y, uint16_t *strength,
                                uint8_t *point_num, uint8_t max_point_num);
static esp_err_t touch_jd9366_del(esp_lcd_touch_handle_t tp);
static esp_err_t touch_jd9366_reset(esp_lcd_touch_handle_t tp);

esp_err_t esp_lcd_touch_new_i2c_jd9366(esp_lcd_panel_io_handle_t io,
                                        const esp_lcd_touch_config_t *config,
                                        esp_lcd_touch_handle_t *out_touch)
{
    ESP_RETURN_ON_FALSE(io && config && out_touch, ESP_ERR_INVALID_ARG, TAG,
                        "触摸创建参数无效");

    esp_lcd_touch_handle_t touch = heap_caps_calloc(1, sizeof(esp_lcd_touch_t),
                                                     MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(touch, ESP_ERR_NO_MEM, TAG, "触摸对象内存不足");

    touch->io = io;
    touch->read_data = touch_jd9366_read_data;
    touch->get_xy = touch_jd9366_get_xy;
    touch->del = touch_jd9366_del;
    touch->data.lock.owner = portMUX_FREE_VAL;
    memcpy(&touch->config, config, sizeof(esp_lcd_touch_config_t));

    esp_err_t ret = ESP_OK;
    if (config->rst_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t rst_config = {
            .pin_bit_mask = 1ULL << config->rst_gpio_num,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ret = gpio_config(&rst_config);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "❌ 配置触摸复位脚失败：%s", esp_err_to_name(ret));
            goto err_free;
        }
        ret = touch_jd9366_reset(touch);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "❌ 触摸复位失败：%s", esp_err_to_name(ret));
            goto err_free;
        }
    }

    if (config->int_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t int_config = {
            .pin_bit_mask = 1ULL << config->int_gpio_num,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            // esp_lvgl_port 检测到 INT 引脚后会切换为事件模式；这里必须配置
            // 有效边沿，否则 gpio_intr_enable() 之后仍不会产生触摸唤醒事件。
            .intr_type = config->levels.interrupt ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE,
        };
        ret = gpio_config(&int_config);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "❌ 配置触摸中断脚失败：%s", esp_err_to_name(ret));
            goto err_free;
        }
        ESP_LOGI(TAG, "✅ 触摸中断 GPIO%d 已配置为%s沿触发",
                 config->int_gpio_num,
                 config->levels.interrupt ? "上升" : "下降");
    }

    uint16_t chip_id = 0;
    ret = jd9366_read_chip_id(touch, &chip_id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 读取触摸芯片 ID 失败：%s", esp_err_to_name(ret));
        goto err_free;
    }
    ESP_LOGI(TAG, "🔍 触摸芯片 ID：0x%04X（期望 0x%04X）", chip_id, JD9366T_ID);
    if (chip_id != JD9366T_ID) {
        ESP_LOGW(TAG, "⚠️ 触摸芯片 ID 不匹配，继续尝试 BackDoor 初始化");
    }

    ret = jd9366_enter_backdoor(touch);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 进入触摸 BackDoor 模式失败：%s", esp_err_to_name(ret));
        goto err_free;
    }

    *out_touch = touch;
    ESP_LOGI(TAG, "✅ JD9366T 触摸初始化完成");
    return ESP_OK;

err_free:
    free(touch);
    return ret;
}

static esp_err_t jd9366_enter_backdoor(esp_lcd_touch_handle_t tp)
{
    esp_err_t ret = esp_lcd_panel_io_tx_param(tp->io, 0x40008004,
                                               (uint8_t[]){0xA5}, 1);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_lcd_panel_io_tx_param(tp->io, 0x40008081,
                                    (uint8_t[]){0x00}, 1);
    if (ret == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ret;
}

static esp_err_t jd9366_read_chip_id(esp_lcd_touch_handle_t tp, uint16_t *chip_id)
{
    uint8_t data[2] = {0};
    const esp_err_t ret = esp_lcd_panel_io_rx_param(tp->io, 0x40008076,
                                                     data, sizeof(data));
    if (ret == ESP_OK) {
        *chip_id = (uint16_t)(((uint16_t)data[1] << 8) | data[0]);
    }
    return ret;
}

static esp_err_t touch_jd9366_read_data(esp_lcd_touch_handle_t tp)
{
    uint8_t data[JD9366T_TOUCH_DATA_LEN] = {0};
    const esp_err_t ret = esp_lcd_panel_io_rx_param(tp->io,
                                                     JD9366T_TOUCH_DATA_REG,
                                                     data, sizeof(data));
    if (ret != ESP_OK) {
        if (s_touch_read_error_count < 5) {
            ++s_touch_read_error_count;
            ESP_LOGE(TAG, "❌ 读取触摸数据失败（%lu/5）：%s",
                     (unsigned long)s_touch_read_error_count,
                     esp_err_to_name(ret));
        }
        return ret;
    }

    bool has_touch = false;
    uint16_t touch_x = 0;
    uint16_t touch_y = 0;
    portENTER_CRITICAL(&tp->data.lock);
    if (data[0] != 0x00) {
        const uint16_t x_region_width = tp->config.x_max / 3;
        const uint16_t y_region_height = tp->config.y_max / 5;
        uint16_t x = data[3] * x_region_width +
                     ((uint32_t)data[4] * x_region_width) / 255;
        uint16_t y = data[5] * y_region_height +
                     ((uint32_t)data[6] * y_region_height) / 255;

        if (x >= tp->config.x_max) {
            x = tp->config.x_max - 1;
        }
        if (y >= tp->config.y_max) {
            y = tp->config.y_max - 1;
        }
        tp->data.coords[0].x = x;
        tp->data.coords[0].y = y;
        tp->data.coords[0].strength = 50;
        tp->data.points = 1;
        has_touch = true;
        touch_x = x;
        touch_y = y;
    } else {
        tp->data.points = 0;
    }
    portEXIT_CRITICAL(&tp->data.lock);

    if (has_touch && s_touch_frame_log_count < 10) {
        ++s_touch_frame_log_count;
        ESP_LOGI(TAG,
                 "🔍 触摸帧 %lu：raw=%02X %02X %02X %02X %02X %02X %02X %02X，坐标=(%u,%u)，INT=%d",
                 (unsigned long)s_touch_frame_log_count,
                 data[0], data[1], data[2], data[3],
                 data[4], data[5], data[6], data[7],
                 touch_x, touch_y,
                 tp->config.int_gpio_num == GPIO_NUM_NC ? -1 : gpio_get_level(tp->config.int_gpio_num));
    }
    return ESP_OK;
}

static bool touch_jd9366_get_xy(esp_lcd_touch_handle_t tp, uint16_t *x,
                                uint16_t *y, uint16_t *strength,
                                uint8_t *point_num, uint8_t max_point_num)
{
    assert(tp && x && y && point_num && max_point_num > 0);

    portENTER_CRITICAL(&tp->data.lock);
    *point_num = tp->data.points > max_point_num ? max_point_num : tp->data.points;
    for (size_t i = 0; i < *point_num; ++i) {
        x[i] = tp->data.coords[i].x;
        y[i] = tp->data.coords[i].y;
        if (strength) {
            strength[i] = tp->data.coords[i].strength;
        }
    }
    tp->data.points = 0;
    portEXIT_CRITICAL(&tp->data.lock);
    return *point_num > 0;
}

static esp_err_t touch_jd9366_reset(esp_lcd_touch_handle_t tp)
{
    ESP_RETURN_ON_ERROR(gpio_set_level(tp->config.rst_gpio_num,
                                       tp->config.levels.reset),
                        TAG, "拉低触摸复位脚失败");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(gpio_set_level(tp->config.rst_gpio_num,
                                       !tp->config.levels.reset),
                        TAG, "释放触摸复位脚失败");
    vTaskDelay(pdMS_TO_TICKS(200));
    return ESP_OK;
}

static esp_err_t touch_jd9366_del(esp_lcd_touch_handle_t tp)
{
    free(tp);
    return ESP_OK;
}
