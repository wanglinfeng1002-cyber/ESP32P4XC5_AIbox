// -*- coding: utf-8 -*-
// JD9365TX In-Cell 触摸驱动（Jadard 协议）——从 mipi_lcd 分支的面板驱动中抽出，
// 去掉 LVGL 相关部分，改为复用外部 I2C 总线并由上层轮询读点。
//
// ⚠️ 铁律：绝不在空闲时盲读触摸 I2C（无手指时会读到乱帧变成幻影触摸）。
//    必须由 INT 事件驱动：ISR 通知 → 任务读 I2C。上层 app_touch.c 已按此实现。

#include "jd9365tx_touch.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "jd9365tx_touch";

// 厂家调试指导明确"i2c 速率建议 100K 或 200K"，400K 超出建议范围。
#define TP_I2C_HZ                 200000
#define TP_ADDR                   0x68
#define TP_CHIP_ID                0x9084
#define TP_CHIP_ID_REG            0x40008076
#define TP_SOFT_RESET_REG         0x40008004
#define TP_POR_INIT_REG           0x40008081
#define TP_FW_VERSION_REG         0x20000F1C
#define TP_RESOLUTION_REG         0x20000904
#define TP_REPORT_REG             0x20011120
#define TP_REPORT_BYTES           60
#define TP_REPORT_HEADER_BYTES    7
#define TP_MAX_POINTS             5
#define TP_I2C_TIMEOUT_MS         200
#define TP_BACKDOOR_READ_OPTION   0x03

#ifndef JD9365TX_TOUCH_DUMP
#define JD9365TX_TOUCH_DUMP  1
#endif

typedef struct {
    uint16_t x;
    uint16_t y;
} tp_point_t;

typedef enum {
    TP_ACCESS_DIRECT,
    TP_ACCESS_BACKDOOR,
} tp_access_mode_t;

static i2c_master_bus_handle_t s_tp_bus;
static i2c_master_dev_handle_t s_tp_dev;
static gpio_num_t              s_tp_int_pin = GPIO_NUM_NC;
static uint16_t                s_tp_native_x = JD9365TX_TOUCH_H_RES;
static uint16_t                s_tp_native_y = JD9365TX_TOUCH_V_RES;
static uint16_t                s_tp_display_x = JD9365TX_TOUCH_H_RES;
static uint16_t                s_tp_display_y = JD9365TX_TOUCH_V_RES;
static uint32_t                s_tp_frame_log_count;
static uint32_t                s_tp_read_error_count;
static tp_access_mode_t        s_tp_access_mode = TP_ACCESS_BACKDOOR;
static uint8_t                 s_tp_backdoor_read_option = TP_BACKDOOR_READ_OPTION;
static jd9365tx_touch_int_cb_t s_tp_int_cb;
static void                   *s_tp_int_arg;

static esp_err_t jd9365tx_touch_enter_backdoor(void)
{
    ESP_RETURN_ON_FALSE(s_tp_dev, ESP_ERR_INVALID_STATE, TAG, "触摸 I2C 尚未初始化");

    // 每次寄存器操作前重发，兼容软复位后 Backdoor 状态丢失
    static const uint8_t command[] = {0xF2, 0xAA, 0x55, 0x0F, 0xF0, 0x68};
    const esp_err_t ret = i2c_master_transmit(s_tp_dev, command, sizeof(command),
                                               TP_I2C_TIMEOUT_MS);
    if (ret == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(1));   // 留 1ms 完成模式切换
    }
    return ret;
}

// SRAM(0x2xxxxxxx) 读法（厂家 RTOS 参考代码）：裸 4 字节地址 → STOP → 50us →
// 新 START 连续读，不进后门。Backdoor F3 只对 0x4 硬件寄存器有效。
static esp_err_t jd9365tx_touch_sram_read(uint32_t reg, void *data, size_t data_bytes)
{
    ESP_RETURN_ON_FALSE(s_tp_dev && data && data_bytes, ESP_ERR_INVALID_ARG, TAG,
                        "触摸 SRAM 读取参数无效");
    const uint8_t addr[4] = {
        (uint8_t)(reg >> 24), (uint8_t)(reg >> 16),
        (uint8_t)(reg >> 8), (uint8_t)reg,
    };
    ESP_RETURN_ON_ERROR(i2c_master_transmit(s_tp_dev, addr, sizeof(addr),
                                            TP_I2C_TIMEOUT_MS),
                        TAG, "发送 SRAM 地址 0x%08lX 失败", (unsigned long)reg);
    esp_rom_delay_us(50);
    return i2c_master_receive(s_tp_dev, data, data_bytes, TP_I2C_TIMEOUT_MS);
}

static esp_err_t jd9365tx_touch_reg_read(uint32_t reg, void *data, size_t data_bytes)
{
    ESP_RETURN_ON_FALSE(s_tp_dev && data && data_bytes, ESP_ERR_INVALID_ARG, TAG,
                        "触摸寄存器读取参数无效");

    // SRAM 空间走厂家 RTOS 读法；0x4 硬件寄存器空间维持已验证的 Backdoor 路径
    if ((reg >> 28) == 0x2) {
        return jd9365tx_touch_sram_read(reg, data, data_bytes);
    }

    uint8_t request[6];
    if (s_tp_access_mode == TP_ACCESS_BACKDOOR) {
        ESP_RETURN_ON_ERROR(jd9365tx_touch_enter_backdoor(), TAG,
                            "进入触摸 Backdoor 模式失败");
        request[0] = 0xF3;
        request[1] = (uint8_t)(reg >> 24);
        request[2] = (uint8_t)(reg >> 16);
        request[3] = (uint8_t)(reg >> 8);
        request[4] = (uint8_t)reg;
        // 尾字节按地址空间：0x4 空间用 0x03，0x2 空间用 0x01（厂家抓包）
        request[5] = ((reg >> 28) == 0x2) ? 0x01 : s_tp_backdoor_read_option;
    } else {
        ESP_RETURN_ON_FALSE(data_bytes <= UINT16_MAX, ESP_ERR_INVALID_SIZE, TAG,
                            "触摸寄存器 0x%08lX 读取长度过大：%u",
                            (unsigned long)reg, (unsigned)data_bytes);
        request[0] = (uint8_t)(reg >> 24);
        request[1] = (uint8_t)(reg >> 16);
        request[2] = (uint8_t)(reg >> 8);
        request[3] = (uint8_t)reg;
        request[4] = (uint8_t)(data_bytes >> 8);
        request[5] = (uint8_t)data_bytes;
    }

    // ⚠️ 写地址与读数据必须用重复起始(Sr)连成一笔事务（厂家抓包如此）；
    //    拆成 STOP + 新 START 会读回全 0。
    return i2c_master_transmit_receive(s_tp_dev, request, sizeof(request),
                                       data, data_bytes, TP_I2C_TIMEOUT_MS);
}

static esp_err_t jd9365tx_touch_reg_write_u8(uint32_t reg, uint8_t value)
{
    ESP_RETURN_ON_FALSE(s_tp_dev, ESP_ERR_INVALID_STATE, TAG, "触摸 I2C 尚未初始化");
    uint8_t packet[6];
    size_t packet_bytes;
    if (s_tp_access_mode == TP_ACCESS_BACKDOOR) {
        ESP_RETURN_ON_ERROR(jd9365tx_touch_enter_backdoor(), TAG,
                            "进入触摸 Backdoor 模式失败");
        packet[0] = 0xF2;
        packet[1] = (uint8_t)(reg >> 24);
        packet[2] = (uint8_t)(reg >> 16);
        packet[3] = (uint8_t)(reg >> 8);
        packet[4] = (uint8_t)reg;
        packet[5] = value;
        packet_bytes = 6;
    } else {
        packet[0] = (uint8_t)(reg >> 24);
        packet[1] = (uint8_t)(reg >> 16);
        packet[2] = (uint8_t)(reg >> 8);
        packet[3] = (uint8_t)reg;
        packet[4] = value;
        packet_bytes = 5;
    }
    return i2c_master_transmit(s_tp_dev, packet, packet_bytes, TP_I2C_TIMEOUT_MS);
}

static uint16_t jd9365tx_touch_decode_chip_id(const uint8_t data[2])
{
    return ((uint16_t)data[1] << 8) | data[0];
}

static const char *jd9365tx_touch_access_name(void)
{
    return s_tp_access_mode == TP_ACCESS_DIRECT ? "直接模式" :
           (s_tp_backdoor_read_option == 0x01 ? "Backdoor-01" : "Backdoor-03");
}

static esp_err_t jd9365tx_touch_detect_protocol(uint16_t *chip_id, uint8_t raw[2])
{
    static const struct {
        tp_access_mode_t mode;
        uint8_t option;
    } candidates[] = {
        {TP_ACCESS_DIRECT, 0x00},
        {TP_ACCESS_BACKDOOR, 0x03},
        {TP_ACCESS_BACKDOOR, 0x01},
    };

    esp_err_t last_error = ESP_OK;
    for (int recovery = 0; recovery < 2; ++recovery) {
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
            s_tp_access_mode = candidates[i].mode;
            s_tp_backdoor_read_option = candidates[i].option;

            if (recovery) {
                // 首轮无效则按厂家要求执行软复位 + Por Init 后重试
                last_error = jd9365tx_touch_reg_write_u8(TP_SOFT_RESET_REG, 0xA5);
                if (last_error == ESP_OK) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                    last_error = jd9365tx_touch_reg_write_u8(TP_POR_INIT_REG, 0x00);
                }
                if (last_error != ESP_OK) {
                    ESP_LOGW(TAG, "⚠️ %s 触摸软复位失败：%s",
                             jd9365tx_touch_access_name(), esp_err_to_name(last_error));
                    continue;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
            }

            raw[0] = 0;
            raw[1] = 0;
            // 按厂家抓包读 4 字节，芯片 ID 取前 2 字节（小端）
            uint8_t id_frame[4] = {0};
            last_error = jd9365tx_touch_reg_read(TP_CHIP_ID_REG, id_frame, sizeof(id_frame));
            raw[0] = id_frame[0];
            raw[1] = id_frame[1];
            if (last_error != ESP_OK) {
                ESP_LOGW(TAG, "⚠️ %s 读取芯片 ID 失败：%s",
                         jd9365tx_touch_access_name(), esp_err_to_name(last_error));
                continue;
            }

            *chip_id = jd9365tx_touch_decode_chip_id(raw);
            ESP_LOGI(TAG, "🔍 %s%s：ID 原始字节 %02X %02X，解析值 0x%04X",
                     jd9365tx_touch_access_name(), recovery ? "（复位后）" : "",
                     raw[0], raw[1], *chip_id);
            if (*chip_id == TP_CHIP_ID) {
                return ESP_OK;
            }
        }
    }
    return last_error == ESP_OK ? ESP_ERR_INVALID_RESPONSE : last_error;
}

static uint16_t jd9365tx_scale_axis(uint16_t value, uint16_t source_size,
                                    uint16_t target_size)
{
    if (source_size <= 1 || target_size <= 1) {
        return value;
    }
    if (value >= source_size) {
        value = source_size - 1;
    }
    return (uint16_t)(((uint32_t)value * (target_size - 1) +
                       (source_size - 1) / 2) /
                      (source_size - 1));
}
// 报点格式（厂家抓包）：buf[0]=触点数，buf[3..4]=X，buf[5..6]=Y（均大端）。
// 只取首点：HID 上报当前也是单点，多点扩展需厂家完整字段表。
static int jd9365tx_touch_parse(const uint8_t *buf, size_t len, tp_point_t *pts, int max_pts)
{
    if (!buf || !pts || len < TP_REPORT_HEADER_BYTES || max_pts < 1) {
        return -1;
    }

    const uint8_t point_count = buf[0];
    if (point_count == 0) {
        return 0;
    }
    if (point_count > TP_MAX_POINTS) {
        return -1;
    }

    const uint16_t raw_x = ((uint16_t)buf[3] << 8) | buf[4];
    const uint16_t raw_y = ((uint16_t)buf[5] << 8) | buf[6];
    if (raw_x == UINT16_MAX || raw_y == UINT16_MAX ||
        raw_x >= s_tp_native_x || raw_y >= s_tp_native_y) {
        return -1;
    }

    pts[0].x = jd9365tx_scale_axis(raw_x, s_tp_native_x, s_tp_display_x);
    pts[0].y = jd9365tx_scale_axis(raw_y, s_tp_native_y, s_tp_display_y);
    return 1;
}

// INT 下降沿 → 转交上层回调（ISR 里只做通知，不碰 I2C）
static void IRAM_ATTR jd9365tx_touch_isr(void *arg)
{
    (void)arg;
    if (s_tp_int_cb) {
        s_tp_int_cb(s_tp_int_arg);
    }
}

esp_err_t jd9365tx_touch_new(i2c_master_bus_handle_t i2c_bus, gpio_num_t int_gpio)
{
    ESP_RETURN_ON_FALSE(i2c_bus, ESP_ERR_INVALID_ARG, TAG, "I2C 总线句柄为空");
    s_tp_bus = i2c_bus;
    s_tp_int_pin = int_gpio;

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TP_ADDR,
        .scl_speed_hz = TP_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_tp_bus, &dev_cfg, &s_tp_dev),
                        TAG, "挂载触摸 I2C 设备(0x%02X)失败", TP_ADDR);

    // 探测协议：先按 backdoor 方式读 CHIP_ID，失败则软复位重试其他访问方式
    uint16_t chip_id = 0;
    uint8_t raw[2] = {0};
    const esp_err_t det = jd9365tx_touch_detect_protocol(&chip_id, raw);
    if (det != ESP_OK) {
        ESP_LOGE(TAG, "❌ 触摸未应答（0x%02X）：%s，请检查 TP 固件是否已烧录",
                 TP_ADDR, esp_err_to_name(det));
        i2c_master_bus_rm_device(s_tp_dev);
        s_tp_dev = NULL;
        return det;
    }
    ESP_LOGI(TAG, "✅ 触摸芯片已识别：CHIP_ID=0x%04X（%s 访问）",
             chip_id, jd9365tx_touch_access_name());

    // 读固件版本与分辨率（读不到不致命，用默认值继续）
    uint8_t fw[4] = {0};
    if (jd9365tx_touch_reg_read(TP_FW_VERSION_REG, fw, sizeof(fw)) == ESP_OK) {
        ESP_LOGI(TAG, "触摸固件版本：%02X %02X %02X %02X", fw[0], fw[1], fw[2], fw[3]);
    }
    uint8_t res[4] = {0};
    if (jd9365tx_touch_reg_read(TP_RESOLUTION_REG, res, sizeof(res)) == ESP_OK) {
        const uint16_t rx = (uint16_t)(res[0] | ((uint16_t)res[1] << 8));   // 小端
        const uint16_t ry = (uint16_t)(res[2] | ((uint16_t)res[3] << 8));
        if (rx > 1 && ry > 1) {
            s_tp_native_x = rx;
            s_tp_native_y = ry;
            ESP_LOGI(TAG, "触摸原生分辨率：%ux%u", rx, ry);
        }
    }

    const gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << int_gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&int_cfg), TAG, "配置触摸 INT 失败");
    return ESP_OK;
}

esp_err_t jd9365tx_touch_register_cb(jd9365tx_touch_int_cb_t cb, void *user_data)
{
    ESP_RETURN_ON_FALSE(s_tp_dev, ESP_ERR_INVALID_STATE, TAG, "触摸尚未初始化");
    s_tp_int_cb = cb;
    s_tp_int_arg = user_data;
    gpio_install_isr_service(0);   // 已安装则返回 INVALID_STATE，忽略
    return gpio_isr_handler_add(s_tp_int_pin, jd9365tx_touch_isr, NULL);
}

esp_err_t jd9365tx_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    ESP_RETURN_ON_FALSE(x && y && pressed, ESP_ERR_INVALID_ARG, TAG, "出参为空");
    ESP_RETURN_ON_FALSE(s_tp_dev, ESP_ERR_INVALID_STATE, TAG, "触摸尚未初始化");
    *pressed = false;

    uint8_t buf[TP_REPORT_BYTES];
    memset(buf, 0, sizeof(buf));
    const esp_err_t rd = jd9365tx_touch_reg_read(TP_REPORT_REG, buf, sizeof(buf));
    if (rd != ESP_OK) {
        if (++s_tp_read_error_count <= 5) {
            ESP_LOGW(TAG, "⚠️ 读取报点失败（%lu/5）：%s，INT=%d",
                     (unsigned long)s_tp_read_error_count, esp_err_to_name(rd),
                     gpio_get_level(s_tp_int_pin));
        }
        return rd;
    }

    tp_point_t pts[TP_MAX_POINTS];
    const int n = jd9365tx_touch_parse(buf, sizeof(buf), pts, TP_MAX_POINTS);
    if (n < 0) {
        // 异常帧当作无触点丢弃（前 10 帧打日志便于定位协议问题）
        if (s_tp_frame_log_count < 10) {
            ++s_tp_frame_log_count;
            ESP_LOGW(TAG, "⚠️ 丢弃异常触摸帧 %lu：%02X %02X %02X %02X %02X %02X %02X",
                     (unsigned long)s_tp_frame_log_count,
                     buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6]);
        }
        return ESP_OK;
    }
    if (n > 0) {
        *x = pts[0].x;
        *y = pts[0].y;
        *pressed = true;
    }
    return ESP_OK;
}
