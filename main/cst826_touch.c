// -*- coding: utf-8 -*-
// 协议来自 xiaozhi-p4c5 分支的 2.8 寸板卡 CST826 驱动。
#include "cst826_touch.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "cst826_touch";
static i2c_master_dev_handle_t s_device;

esp_err_t cst826_touch_init(i2c_master_bus_handle_t bus)
{
    ESP_RETURN_ON_FALSE(bus && !s_device, ESP_ERR_INVALID_STATE, TAG, "触摸总线为空或重复初始化");
    // GPIO26 与 LCD 共用复位线，触摸初始化不再操作该引脚。
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x15,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_device), TAG, "添加 CST826 设备失败");
    uint8_t reg = 0xA7, id = 0;
    esp_err_t ret = i2c_master_transmit_receive(s_device, &reg, 1, &id, 1, 100);
    if (ret != ESP_OK) {
        i2c_master_bus_rm_device(s_device);
        s_device = NULL;
        ESP_LOGE(TAG, "读取 CST826 芯片 ID 失败：%s", esp_err_to_name(ret));
        return ret;
    }
    // 分支记录兼容批次 ID 不同，因此保留后续触摸事件验证。
    if (id != 0xCA) ESP_LOGW(TAG, "CST826 芯片 ID 与参考值不同：实际=0x%02X，参考=0xCA", id);
    ESP_LOGI(TAG, "CST826 触摸通信已就绪：地址=0x15，ID=0x%02X，采用 20ms 轮询", id);
    return ESP_OK;
}

esp_err_t cst826_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    if (!s_device || !x || !y || !pressed) return ESP_ERR_INVALID_ARG;
    *pressed = false;
    uint8_t reg = 0x02, data[13] = {0};
    esp_err_t ret = i2c_master_transmit_receive(s_device, &reg, 1, data, sizeof(data), 100);
    if (ret != ESP_OK) return ret;
    const uint8_t count = data[0] & 0x0F;
    if (count > 2) return ESP_ERR_INVALID_RESPONSE;
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t offset = 1 + i * 6;
        const uint8_t event = data[offset] >> 6;
        if (event == 1 || event == 3) continue;
        *x = ((uint16_t)(data[offset] & 0x0F) << 8) | data[offset + 1];
        *y = ((uint16_t)(data[offset + 2] & 0x0F) << 8) | data[offset + 3];
        if (*x >= 480 || *y >= 480) return ESP_ERR_INVALID_RESPONSE;
        *pressed = true;
        break;
    }
    return ESP_OK;
}
