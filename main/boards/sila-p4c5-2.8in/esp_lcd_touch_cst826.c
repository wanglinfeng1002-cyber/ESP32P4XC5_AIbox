// -*- coding: utf-8 -*-
/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_lcd_touch_cst826.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define POINT_NUM_MAX  2
#define TOUCH_NUM_REG  0x02
#define TOUCH_DATA_LEN (1 + POINT_NUM_MAX * 6)
#define CHIP_ID_REG    0xA7
#define CST826_CHIP_ID 0xCA

static const char *TAG = "CST826";

static esp_err_t read_data(esp_lcd_touch_handle_t touch);
static bool get_xy(esp_lcd_touch_handle_t touch, uint16_t *x, uint16_t *y,
                   uint16_t *strength, uint8_t *point_num, uint8_t max_point_num);
static esp_err_t del(esp_lcd_touch_handle_t touch);
static esp_err_t reset(esp_lcd_touch_handle_t touch);
static esp_err_t read_id(esp_lcd_touch_handle_t touch);
static esp_err_t i2c_read_bytes(esp_lcd_touch_handle_t touch, uint16_t reg,
                                uint8_t *data, uint8_t len);

esp_err_t esp_lcd_touch_new_i2c_cst826(const esp_lcd_panel_io_handle_t io,
                                       const esp_lcd_touch_config_t *config,
                                       esp_lcd_touch_handle_t *touch)
{
    ESP_RETURN_ON_FALSE(io != NULL, ESP_ERR_INVALID_ARG, TAG, "触摸 I2C IO 为空");
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "触摸配置为空");
    ESP_RETURN_ON_FALSE(touch != NULL, ESP_ERR_INVALID_ARG, TAG, "触摸输出句柄为空");

    esp_err_t ret = ESP_OK;
    esp_lcd_touch_handle_t cst826 = calloc(1, sizeof(esp_lcd_touch_t));
    ESP_GOTO_ON_FALSE(cst826 != NULL, ESP_ERR_NO_MEM, err, TAG, "触摸句柄内存分配失败");

    cst826->io = io;
    cst826->read_data = read_data;
    cst826->get_xy = get_xy;
    cst826->del = del;
    cst826->data.lock.owner = portMUX_FREE_VAL;
    memcpy(&cst826->config, config, sizeof(esp_lcd_touch_config_t));

    if (cst826->config.int_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t int_gpio_config = {
            .pin_bit_mask = BIT64(cst826->config.int_gpio_num),
            .mode = GPIO_MODE_INPUT,
            .intr_type = cst826->config.levels.interrupt ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&int_gpio_config), err, TAG, "触摸中断 GPIO 配置失败");
        if (cst826->config.interrupt_callback != NULL) {
            ESP_GOTO_ON_ERROR(esp_lcd_touch_register_interrupt_callback(cst826,
                                                                        cst826->config.interrupt_callback),
                              err, TAG, "触摸中断回调注册失败");
        }
    }

    if (cst826->config.rst_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t rst_gpio_config = {
            .pin_bit_mask = BIT64(cst826->config.rst_gpio_num),
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&rst_gpio_config), err, TAG, "触摸复位 GPIO 配置失败");
    }

    ESP_GOTO_ON_ERROR(reset(cst826), err, TAG, "CST826 复位失败");
    ESP_GOTO_ON_ERROR(read_id(cst826), err, TAG, "CST826 芯片 ID 读取失败");
    *touch = cst826;
    return ESP_OK;

err:
    if (cst826 != NULL) {
        del(cst826);
    }
    return ret;
}

static esp_err_t read_data(esp_lcd_touch_handle_t touch)
{
    uint8_t data[TOUCH_DATA_LEN] = {0};
    esp_lcd_touch_point_data_t coords[POINT_NUM_MAX] = {0};
    uint8_t valid_points = 0;

    ESP_RETURN_ON_ERROR(i2c_read_bytes(touch, TOUCH_NUM_REG, data, sizeof(data)),
                        TAG, "读取触摸数据失败");

    uint8_t points = data[0] & 0x0F;
    if (points > POINT_NUM_MAX) {
        ESP_LOGW(TAG, "触摸点数异常：点数=%u，按最大值=%u处理", points, POINT_NUM_MAX);
        points = POINT_NUM_MAX;
    }

    for (uint8_t i = 0; i < points; ++i) {
        const uint8_t offset = 1 + i * 6;
        const uint8_t event = data[offset] >> 6;
        if (event == 0x01 || event == 0x03) {
            continue;
        }

        const uint16_t x = ((uint16_t)(data[offset] & 0x0F) << 8) | data[offset + 1];
        const uint16_t y = ((uint16_t)(data[offset + 2] & 0x0F) << 8) | data[offset + 3];
        if (x >= touch->config.x_max || y >= touch->config.y_max) {
            ESP_LOGW(TAG, "触摸坐标越界：X=%u Y=%u 范围=%ux%u",
                     x, y, touch->config.x_max, touch->config.y_max);
            continue;
        }

        coords[valid_points].x = x;
        coords[valid_points].y = y;
        coords[valid_points].strength = data[offset + 4] != 0 ? data[offset + 4] : 50;
        ++valid_points;
    }

    portENTER_CRITICAL(&touch->data.lock);
    touch->data.points = valid_points;
    for (uint8_t i = 0; i < valid_points; ++i) {
        touch->data.coords[i] = coords[i];
    }
    portEXIT_CRITICAL(&touch->data.lock);
    return ESP_OK;
}

static bool get_xy(esp_lcd_touch_handle_t touch, uint16_t *x, uint16_t *y,
                   uint16_t *strength, uint8_t *point_num, uint8_t max_point_num)
{
    portENTER_CRITICAL(&touch->data.lock);
    *point_num = touch->data.points > max_point_num ? max_point_num : touch->data.points;
    for (uint8_t i = 0; i < *point_num; ++i) {
        x[i] = touch->data.coords[i].x;
        y[i] = touch->data.coords[i].y;
        if (strength != NULL) {
            strength[i] = touch->data.coords[i].strength;
        }
    }
    touch->data.points = 0;
    portEXIT_CRITICAL(&touch->data.lock);
    return *point_num > 0;
}

static esp_err_t del(esp_lcd_touch_handle_t touch)
{
    if (touch->config.int_gpio_num != GPIO_NUM_NC) {
        gpio_reset_pin(touch->config.int_gpio_num);
        if (touch->config.interrupt_callback != NULL) {
            gpio_isr_handler_remove(touch->config.int_gpio_num);
        }
    }
    if (touch->config.rst_gpio_num != GPIO_NUM_NC) {
        gpio_reset_pin(touch->config.rst_gpio_num);
    }
    free(touch);
    return ESP_OK;
}

static esp_err_t reset(esp_lcd_touch_handle_t touch)
{
    if (touch->config.rst_gpio_num == GPIO_NUM_NC) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(gpio_set_level(touch->config.rst_gpio_num, touch->config.levels.reset),
                        TAG, "触摸复位脚拉低失败");
    vTaskDelay(pdMS_TO_TICKS(200));
    ESP_RETURN_ON_ERROR(gpio_set_level(touch->config.rst_gpio_num, !touch->config.levels.reset),
                        TAG, "触摸复位脚释放失败");
    vTaskDelay(pdMS_TO_TICKS(200));
    return ESP_OK;
}

static esp_err_t read_id(esp_lcd_touch_handle_t touch)
{
    uint8_t id = 0;
    ESP_RETURN_ON_ERROR(i2c_read_bytes(touch, CHIP_ID_REG, &id, 1),
                        TAG, "读取 CST826 芯片 ID 失败");
    if (id == CST826_CHIP_ID) {
        ESP_LOGI(TAG, "CST826 芯片 ID 确认成功：0x%02X", id);
    } else {
        // 部分兼容批次返回不同 ID，但坐标寄存器协议相同，因此保留运行验证机会。
        ESP_LOGW(TAG, "CST826 芯片 ID 与参考值不同：实际=0x%02X 参考=0x%02X，继续初始化",
                 id, CST826_CHIP_ID);
    }
    return ESP_OK;
}

static esp_err_t i2c_read_bytes(esp_lcd_touch_handle_t touch, uint16_t reg,
                                uint8_t *data, uint8_t len)
{
    ESP_RETURN_ON_FALSE(data != NULL && len > 0, ESP_ERR_INVALID_ARG,
                        TAG, "触摸读取参数无效");
    return esp_lcd_panel_io_rx_param(touch->io, reg, data, len);
}
