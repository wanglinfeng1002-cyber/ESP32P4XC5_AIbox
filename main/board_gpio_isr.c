// -*- coding: utf-8 -*-
#include "board_gpio_isr.h"
#include <stdbool.h>
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static bool s_installed;

esp_err_t board_gpio_isr_ensure(void)
{
    // 静态创建只初始化内存；实际驱动安装放在临界区之外。
    portENTER_CRITICAL(&s_init_lock);
    if (!s_mutex) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
    portEXIT_CRITICAL(&s_init_lock);
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t ret = ESP_OK;
    if (!s_installed) {
        ret = gpio_install_isr_service(0);
        if (ret == ESP_OK || ret == ESP_ERR_INVALID_STATE) {
            s_installed = true;
            ret = ESP_OK;
        }
    }
    xSemaphoreGive(s_mutex);
    return ret;
}
