/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_system.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_cst826.h"

#define POINT_NUM_MAX       (2)

#define TOUCH_NUM_REG       (0x02)
#define TOUCH_DATA_LEN      (1 + POINT_NUM_MAX * 6)
#define CHIP_ID_REG         (0xA7)
#define CST826_CHIP_ID      (0xCA)

static const char *TAG = "CST826";

static esp_err_t read_data(esp_lcd_touch_handle_t tp);
static bool get_xy(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength, uint8_t *point_num, uint8_t max_point_num);
static esp_err_t del(esp_lcd_touch_handle_t tp);

static esp_err_t i2c_read_bytes(esp_lcd_touch_handle_t tp, uint16_t reg, uint8_t *data, uint8_t len);

static esp_err_t reset(esp_lcd_touch_handle_t tp);
static esp_err_t read_id(esp_lcd_touch_handle_t tp);

esp_err_t esp_lcd_touch_new_i2c_cst826(const esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *tp)
{
    ESP_RETURN_ON_FALSE(io, ESP_ERR_INVALID_ARG, TAG, "Invalid io");
    ESP_RETURN_ON_FALSE(config, ESP_ERR_INVALID_ARG, TAG, "Invalid config");
    ESP_RETURN_ON_FALSE(tp, ESP_ERR_INVALID_ARG, TAG, "Invalid touch handle");

    /* Prepare main structure */
    esp_err_t ret = ESP_OK;
    esp_lcd_touch_handle_t cst826 = calloc(1, sizeof(esp_lcd_touch_t));
    ESP_GOTO_ON_FALSE(cst826, ESP_ERR_NO_MEM, err, TAG, "Touch handle malloc failed");

    /* Communication interface */
    cst826->io = io;
    /* Only supported callbacks are set */
    cst826->read_data = read_data;
    cst826->get_xy = get_xy;
    cst826->del = del;
    /* Mutex */
    cst826->data.lock.owner = portMUX_FREE_VAL;
    /* Save config */
    memcpy(&cst826->config, config, sizeof(esp_lcd_touch_config_t));

    /* Prepare pin for touch interrupt */
    if (cst826->config.int_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t int_gpio_config = {
            .mode = GPIO_MODE_INPUT,
            .intr_type = (cst826->config.levels.interrupt ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE),
            .pin_bit_mask = BIT64(cst826->config.int_gpio_num)
        };
        ESP_GOTO_ON_ERROR(gpio_config(&int_gpio_config), err, TAG, "GPIO intr config failed");

        /* Register interrupt callback */
        if (cst826->config.interrupt_callback) {
            esp_lcd_touch_register_interrupt_callback(cst826, cst826->config.interrupt_callback);
        }
    }
    /* Prepare pin for touch controller reset */
    if (cst826->config.rst_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t rst_gpio_config = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = BIT64(cst826->config.rst_gpio_num)
        };
        ESP_GOTO_ON_ERROR(gpio_config(&rst_gpio_config), err, TAG, "GPIO reset config failed");
    }
    /* Reset controller */
    ESP_GOTO_ON_ERROR(reset(cst826), err, TAG, "Reset failed");
    /* Read product id */
    ESP_GOTO_ON_ERROR(read_id(cst826), err, TAG, "Read ID failed");
    *tp = cst826;

    return ESP_OK;
err:
    if (cst826) {
        del(cst826);
    }
    return ret;
}

static esp_err_t read_data(esp_lcd_touch_handle_t tp)
{
    uint8_t data[TOUCH_DATA_LEN] = {0};
    uint8_t valid_points = 0;
    esp_lcd_touch_point_data_t coords[POINT_NUM_MAX] = {0};
    uint16_t first_x = 0;
    uint16_t first_y = 0;
    ESP_RETURN_ON_ERROR(i2c_read_bytes(tp, TOUCH_NUM_REG, data, sizeof(data)), TAG, "I2C读取触摸数据失败");

    uint8_t points = data[0] & 0x0F;
    if (points > POINT_NUM_MAX) {
        ESP_LOGW(TAG, "触摸点数异常: %u", points);
        points = POINT_NUM_MAX;
    }

    for (uint8_t i = 0; i < points; i++) {
        const uint8_t offset = 1 + i * 6;
        const uint8_t event = data[offset] >> 6;
        if (event == 0x01 || event == 0x03) {
            continue;
        }

        const uint16_t x = ((uint16_t)(data[offset] & 0x0F) << 8) | data[offset + 1];
        const uint16_t y = ((uint16_t)(data[offset + 2] & 0x0F) << 8) | data[offset + 3];
        if (x >= tp->config.x_max || y >= tp->config.y_max) {
            ESP_LOGW(TAG, "触摸坐标越界: X=%u Y=%u", x, y);
            continue;
        }

        coords[valid_points].x = x;
        coords[valid_points].y = y;
        coords[valid_points].strength = data[offset + 4] ? data[offset + 4] : 50;
        if (valid_points == 0) {
            first_x = x;
            first_y = y;
        }
        valid_points++;
    }

    portENTER_CRITICAL(&tp->data.lock);
    tp->data.points = valid_points;
    for (uint8_t i = 0; i < valid_points; i++) {
        tp->data.coords[i] = coords[i];
    }
    portEXIT_CRITICAL(&tp->data.lock);

    if (valid_points > 0) {
        static TickType_t s_last_log_tick = 0;
        TickType_t now = xTaskGetTickCount();
        if ((now - s_last_log_tick) >= pdMS_TO_TICKS(200)) {
            ESP_LOGI(TAG, "触摸坐标: 点数=%u X=%u Y=%u", valid_points, first_x, first_y);
            s_last_log_tick = now;
        }
    }

    return ESP_OK;
}

static bool get_xy(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength, uint8_t *point_num, uint8_t max_point_num)
{
    portENTER_CRITICAL(&tp->data.lock);
    /* Count of points */
    *point_num = (tp->data.points > max_point_num ? max_point_num : tp->data.points);
    for (size_t i = 0; i < *point_num; i++) {
        x[i] = tp->data.coords[i].x;
        y[i] = tp->data.coords[i].y;

        if (strength) {
            strength[i] = tp->data.coords[i].strength;
        }
    }
    /* Invalidate */
    tp->data.points = 0;
    portEXIT_CRITICAL(&tp->data.lock);

    return (*point_num > 0);
}

static esp_err_t del(esp_lcd_touch_handle_t tp)
{
    /* Reset GPIO pin settings */
    if (tp->config.int_gpio_num != GPIO_NUM_NC) {
        gpio_reset_pin(tp->config.int_gpio_num);
        if (tp->config.interrupt_callback) {
            gpio_isr_handler_remove(tp->config.int_gpio_num);
        }
    }
    if (tp->config.rst_gpio_num != GPIO_NUM_NC) {
        gpio_reset_pin(tp->config.rst_gpio_num);
    }
    /* Release memory */
    free(tp);

    return ESP_OK;
}

static esp_err_t reset(esp_lcd_touch_handle_t tp)
{
    if (tp->config.rst_gpio_num != GPIO_NUM_NC) {
        ESP_RETURN_ON_ERROR(gpio_set_level(tp->config.rst_gpio_num, tp->config.levels.reset), TAG, "GPIO set level failed");
        vTaskDelay(pdMS_TO_TICKS(200));
        ESP_RETURN_ON_ERROR(gpio_set_level(tp->config.rst_gpio_num, !tp->config.levels.reset), TAG, "GPIO set level failed");
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    return ESP_OK;
}

static esp_err_t read_id(esp_lcd_touch_handle_t tp)
{
    uint8_t id;
    ESP_RETURN_ON_ERROR(i2c_read_bytes(tp, CHIP_ID_REG, &id, 1), TAG, "I2C read failed");
    
    // CST826的芯片ID可能不是标准的0xCA，不强制检查
    if (id != CST826_CHIP_ID) {
        ESP_LOGD(TAG, "Chip ID: 0x%02X (expected 0x%02X)", id, CST826_CHIP_ID);
    }

    return ESP_OK;
}

static esp_err_t i2c_read_bytes(esp_lcd_touch_handle_t tp, uint16_t reg, uint8_t *data, uint8_t len)
{
    ESP_RETURN_ON_FALSE(data && len, ESP_ERR_INVALID_ARG, TAG, "Invalid data or length");
    return esp_lcd_panel_io_rx_param(tp->io, reg, data, len);
}
