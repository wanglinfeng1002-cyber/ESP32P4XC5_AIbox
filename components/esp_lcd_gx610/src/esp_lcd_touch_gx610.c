// -*- coding: utf-8 -*-
/**
 * @file esp_lcd_touch_gx610.c
 * @brief GX610 模组内置 Techwin TW31xx 触摸控制器驱动
 *
 * 协议依据：tw31xx_FreeRtos_v5.1。TW31xx 使用 16 位寄存器地址，
 * 触摸事件由“事件头 + 动态载荷 + DONE 确认”三步组成。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/i2c.h"

#include "esp_lcd_touch_gx610.h"

static const char *TAG = "gx610_touch";

#define TW31XX_REG_EVENT            0x0000
#define TW31XX_REG_CHIP_ID          0x10FC
#define TW31XX_REG_COMMAND          0x10FF
#define TW31XX_COMMAND_DONE         0x01

#define TW31XX_EVENT_NONE           0
#define TW31XX_EVENT_PON            4
#define TW31XX_EVENT_TOUCH          5
#define TW31XX_EVENT_HEADER_SIZE    16
#define TW31XX_CRC_SIZE             2
#define TW31XX_TOUCH_INFO_SIZE      12
#define TW31XX_POINT_SIZE           4
#define TW31XX_I2C_RETRY_COUNT      5
#define TW31XX_I2C_TIMEOUT_MS       100
#define TW31XX_I2C_PROBE_TIMEOUT_MS 1000
#define TW31XX_READY_TIMEOUT_MS     6000
#define TW31XX_READY_POLL_MS        100
#define TW31XX_WORKER_WAIT_MS        1
#define TW31XX_INT_DIAG_TIMEOUT_MS 3000
#define TW31XX_DIAG_MAX_EVENTS       10
#define TW31XX_WORKER_STACK_SIZE  4096
#define TW31XX_WORKER_PRIORITY       5
#define TW31XX_WORKER_STOP_MS     1000
#define TW31XX_I2C_EN_PIN           GPIO_NUM_NC

struct gx610_touch_dev {
    i2c_port_num_t i2c_port;
    gpio_num_t rst_gpio;
    gpio_num_t int_gpio;
    uint16_t x_max;
    uint16_t y_max;
    uint8_t i2c_addr;
    gx610_touch_cb_t callback;
    void *user_data;
    SemaphoreHandle_t lock;
    TaskHandle_t worker_task;
    gx610_touch_data_t cached_data;
    volatile bool worker_stop;
    bool first_point_logged;
    bool invalid_point_logged;
    bool i2c_driver_installed;
    bool isr_registered;
    bool first_irq_logged;
    bool first_read_logged;
    bool first_crc_failure_logged;
    bool reverse_crc_logged;
    bool int_low_latched;
    bool int_level_fallback_pending;
    bool first_level_fallback_logged;
    volatile uint32_t irq_count;
    uint32_t handled_irq_count;
    uint32_t crc_failure_count;
    uint32_t diag_event_count;
    TickType_t last_crc_warning_tick;
    struct {
        uint8_t swap_xy: 1;
        uint8_t mirror_x: 1;
        uint8_t mirror_y: 1;
        uint8_t shared_reset: 1;
        uint8_t inited: 1;
    } flags;
};

static esp_err_t tw31xx_process_event(gx610_touch_handle_t handle,
                                      gx610_touch_data_t *data,
                                      bool *touch_event_updated);
static void tw31xx_event_task(void *arg);

static uint16_t get_le16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t get_le32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static uint16_t swap_u16(uint16_t value)
{
    return (uint16_t)((value << 8) | (value >> 8));
}

/* 与厂家范例 techwin_GetCRC16() 完全一致。 */
static uint16_t tw31xx_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;

    while (len--) {
        crc ^= *data++;
        for (int i = 0; i < 8; ++i) {
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
        }
    }
    return (uint16_t)((crc << 8) | (crc >> 8));
}

static void tw31xx_log_diag_packet(uint32_t index, const char *name,
                                   const uint8_t *data, size_t len)
{
    char hex[GX610_TOUCH_BUF_SIZE * 3] = {0};
    size_t offset = 0;

    for (size_t i = 0; i < len && offset < sizeof(hex); ++i) {
        const int written = snprintf(&hex[offset], sizeof(hex) - offset,
                                     "%s%02X", i == 0 ? "" : " ", data[i]);
        if (written <= 0 || (size_t)written >= sizeof(hex) - offset) {
            break;
        }
        offset += (size_t)written;
    }

    ESP_LOGI(TAG, "📊 诊断帧%lu %s（%u字节）：%s",
             (unsigned long)index, name, (unsigned int)len, hex);
}

static void tw31xx_log_diag_crc(uint32_t index, const char *name,
                                const uint8_t *data, size_t len)
{
    if (len < TW31XX_CRC_SIZE) {
        return;
    }

    const uint16_t received = get_le16(&data[len - TW31XX_CRC_SIZE]);
    const uint16_t calculated = tw31xx_crc16(data, len - TW31XX_CRC_SIZE);
    const char *match = received == calculated ? "厂家序匹配" :
                        received == swap_u16(calculated) ? "反向序匹配" : "不匹配";
    ESP_LOGI(TAG,
             "🧪 诊断帧%lu %s CRC：收到=0x%04X，计算=0x%04X，结果=%s",
             (unsigned long)index, name, received, calculated, match);
}

static void IRAM_ATTR touch_isr(void *arg)
{
    gx610_touch_handle_t handle = (gx610_touch_handle_t)arg;
    if (handle) {
        handle->irq_count++;
        BaseType_t higher_priority_task_woken = pdFALSE;
        if (handle->worker_task) {
            vTaskNotifyGiveFromISR(handle->worker_task, &higher_priority_task_woken);
        }
        if (handle->callback) {
            handle->callback(handle, handle->user_data);
        }
        if (higher_priority_task_woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }
}

/*
 * 使用与独立 I2C 扫描程序相同的地址事务。该扫描程序已在本板 GPIO28/29
 * 实测发现 0x0C 和 0x34，可避免把新旧 I2C 驱动探测行为差异混入硬件判断。
 */
static esp_err_t tw31xx_probe_address(i2c_port_num_t port, uint8_t address)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    ESP_RETURN_ON_FALSE(cmd, ESP_ERR_NO_MEM, TAG, "❌ 创建 I2C 探测命令失败");

    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (address << 1) | I2C_MASTER_WRITE, true);
    i2c_master_stop(cmd);
    const esp_err_t ret = i2c_master_cmd_begin(
        port, cmd, TW31XX_I2C_PROBE_TIMEOUT_MS / portTICK_PERIOD_MS);
    i2c_cmd_link_delete(cmd);
    return ret;
}

/* 直接移植自用户验证可用的 I2c_device_scan/main/main.c。 */
static uint8_t tw31xx_full_bus_scan(i2c_port_num_t port)
{
    uint8_t address;
    printf("扫描I2C总线...\n");

    uint8_t devices_found = 0;

    for (address = 1; address < 127; address++)
    {
        i2c_cmd_handle_t cmd = i2c_cmd_link_create();
        if (cmd == NULL) {
            ESP_LOGE(TAG, "❌ 完整扫描创建 I2C 命令失败：地址=0x%02X", address);
            break;
        }
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (address << 1) | I2C_MASTER_WRITE, true);
        i2c_master_stop(cmd);

        esp_err_t ret = i2c_master_cmd_begin(
            port, cmd, TW31XX_I2C_PROBE_TIMEOUT_MS / portTICK_PERIOD_MS);
        i2c_cmd_link_delete(cmd);

        if (ret == ESP_OK)
        {
            printf("找到I2C设备，地址: 0x%02x\n", address);
            devices_found++;
        }
    }

    if (devices_found == 0)
    {
        printf("未找到I2C设备\n");
    }
    else
    {
        printf("扫描完成，共找到 %d 个设备\n", devices_found);
    }

    return devices_found;
}

static esp_err_t tw31xx_read(gx610_touch_handle_t handle, uint16_t reg,
                             uint8_t *data, size_t len)
{
    ESP_RETURN_ON_FALSE(handle && data && len > 0, ESP_ERR_INVALID_ARG,
                        TAG, "❌ TW31xx I2C 读取参数无效");

    const uint8_t reg_addr[2] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    ESP_RETURN_ON_FALSE(cmd, ESP_ERR_NO_MEM, TAG, "❌ 创建 I2C 读取命令失败");

    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (handle->i2c_addr << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write(cmd, reg_addr, sizeof(reg_addr), true);
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (handle->i2c_addr << 1) | I2C_MASTER_READ, true);
    if (len > 1) {
        i2c_master_read(cmd, data, len - 1, I2C_MASTER_ACK);
    }
    i2c_master_read_byte(cmd, &data[len - 1], I2C_MASTER_NACK);
    i2c_master_stop(cmd);

    const esp_err_t ret = i2c_master_cmd_begin(
        handle->i2c_port, cmd, pdMS_TO_TICKS(TW31XX_I2C_TIMEOUT_MS));
    i2c_cmd_link_delete(cmd);
    return ret;
}

static esp_err_t tw31xx_read_chip_id_raw(gx610_touch_handle_t handle, uint8_t raw_id[2])
{
    return tw31xx_read(handle, TW31XX_REG_CHIP_ID, raw_id, 2);
}

static bool tw31xx_chip_id_is_valid(uint8_t id)
{
    return id == 0x10 || id == 0x18 || id == 0x06;
}

static esp_err_t tw31xx_write(gx610_touch_handle_t handle, uint16_t reg,
                              const uint8_t *data, size_t len)
{
    ESP_RETURN_ON_FALSE(len <= GX610_TOUCH_BUF_SIZE - 2, ESP_ERR_INVALID_SIZE,
                        TAG, "写入寄存器 0x%04X 的数据过长", reg);

    uint8_t buffer[GX610_TOUCH_BUF_SIZE] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    memcpy(&buffer[2], data, len);

    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    ESP_RETURN_ON_FALSE(cmd, ESP_ERR_NO_MEM, TAG, "❌ 创建 I2C 写入命令失败");

    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (handle->i2c_addr << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write(cmd, buffer, len + 2, true);
    i2c_master_stop(cmd);

    const esp_err_t ret = i2c_master_cmd_begin(
        handle->i2c_port, cmd, pdMS_TO_TICKS(TW31XX_I2C_TIMEOUT_MS));
    i2c_cmd_link_delete(cmd);
    return ret;
}

static esp_err_t tw31xx_read_crc(gx610_touch_handle_t handle, uint16_t reg,
                                 uint8_t *data, size_t len, int retry_count,
                                 bool log_failure)
{
    ESP_RETURN_ON_FALSE(len >= TW31XX_CRC_SIZE, ESP_ERR_INVALID_SIZE,
                        TAG, "读取寄存器 0x%04X 的长度无效", reg);
    ESP_RETURN_ON_FALSE(retry_count > 0, ESP_ERR_INVALID_ARG,
                        TAG, "读取寄存器 0x%04X 的重试次数无效", reg);

    esp_err_t ret = ESP_FAIL;
    for (int retry = 0; retry < retry_count; ++retry) {
        ret = tw31xx_read(handle, reg, data, len);
        if (ret != ESP_OK) {
            if (retry + 1 < retry_count) {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
            continue;
        }

        const uint16_t received_crc = get_le16(&data[len - TW31XX_CRC_SIZE]);
        const uint16_t calculated_crc = tw31xx_crc16(data, len - TW31XX_CRC_SIZE);
        if (received_crc == calculated_crc) {
            return ESP_OK;
        }

        /*
         * 厂家范例在小端平台上直接把末尾两个字节转换为 u16。部分 TW3118
         * 固件按相反字节序存放 CRC，因此同时接受反序值，但只记录一次。
         */
        if (received_crc == swap_u16(calculated_crc)) {
            if (!handle->reverse_crc_logged) {
                ESP_LOGW(TAG,
                         "⚠️ TW31xx CRC 使用反向字节序（寄存器=0x%04X，收到=0x%04X，厂家序=0x%04X）",
                         reg, received_crc, calculated_crc);
                handle->reverse_crc_logged = true;
            }
            return ESP_OK;
        }
        ret = ESP_ERR_INVALID_CRC;
        if (retry + 1 < retry_count) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    handle->crc_failure_count++;
    if (ret == ESP_ERR_INVALID_CRC && !handle->first_crc_failure_logged) {
        uint8_t diagnostic[16] = {0};
        const size_t diagnostic_len = len < sizeof(diagnostic) ? len : sizeof(diagnostic);
        memcpy(diagnostic, data, diagnostic_len);
        const uint16_t received_crc = get_le16(&data[len - TW31XX_CRC_SIZE]);
        const uint16_t calculated_crc = tw31xx_crc16(data, len - TW31XX_CRC_SIZE);
        ESP_LOGW(TAG,
                 "⚠️ 首个无效 CRC 原始数据（寄存器=0x%04X，长度=%u）："
                 "%02X %02X %02X %02X %02X %02X %02X %02X "
                 "%02X %02X %02X %02X %02X %02X %02X %02X",
                 reg, (unsigned)len,
                 diagnostic[0], diagnostic[1], diagnostic[2], diagnostic[3],
                 diagnostic[4], diagnostic[5], diagnostic[6], diagnostic[7],
                 diagnostic[8], diagnostic[9], diagnostic[10], diagnostic[11],
                 diagnostic[12], diagnostic[13], diagnostic[14], diagnostic[15]);
        ESP_LOGW(TAG,
                 "⚠️ 首个无效 CRC 对比：收到=0x%04X，厂家序=0x%04X，反向序=0x%04X",
                 received_crc, calculated_crc, swap_u16(calculated_crc));
        handle->first_crc_failure_logged = true;
    }

    const TickType_t now = xTaskGetTickCount();
    if (log_failure &&
        (handle->last_crc_warning_tick == 0 ||
         now - handle->last_crc_warning_tick >= pdMS_TO_TICKS(1000))) {
        ESP_LOGW(TAG,
                 "⚠️ 读取寄存器 0x%04X 失败，连续 %d 次无效：%s（累计失败=%lu）",
                 reg, retry_count, esp_err_to_name(ret),
                 (unsigned long)handle->crc_failure_count);
        handle->last_crc_warning_tick = now;
    }
    return ret;
}

static esp_err_t tw31xx_done(gx610_touch_handle_t handle)
{
    const uint8_t done = TW31XX_COMMAND_DONE;
    esp_err_t ret = tw31xx_write(handle, TW31XX_REG_COMMAND, &done, sizeof(done));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 确认 TW31xx 事件失败：%s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t gx610_touch_new(const gx610_touch_config_t *config,
                          gx610_touch_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(config && handle, ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");
    *handle = NULL;
    esp_err_t ret = ESP_OK;

    gx610_touch_handle_t dev = calloc(1, sizeof(struct gx610_touch_dev));
    ESP_RETURN_ON_FALSE(dev, ESP_ERR_NO_MEM, TAG, "❌ 分配触摸驱动内存失败");

    dev->rst_gpio = config->rst_gpio;
    dev->int_gpio = config->int_gpio;
    dev->i2c_port = config->i2c_port;
    dev->x_max = config->x_max > 0 ? config->x_max : GX610_TOUCH_H_RES;
    dev->y_max = config->y_max > 0 ? config->y_max : GX610_TOUCH_V_RES;
    dev->flags.swap_xy = config->flags.swap_xy;
    dev->flags.mirror_x = config->flags.mirror_x;
    dev->flags.mirror_y = config->flags.mirror_y;
    dev->flags.shared_reset = config->flags.shared_reset;

    dev->lock = xSemaphoreCreateMutex();
    if (!dev->lock) {
        free(dev);
        return ESP_ERR_NO_MEM;
    }

    if (dev->rst_gpio >= 0 && !dev->flags.shared_reset) {
        gpio_config_t rst_conf = {
            .pin_bit_mask = 1ULL << dev->rst_gpio,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&rst_conf), fail, TAG, "❌ 配置触摸复位引脚失败");
    } else if (dev->rst_gpio >= 0) {
        ESP_LOGI(TAG, "✅ 共享复位 GPIO%d 已由 LCD 初始化完成，触摸驱动不再操作",
                 dev->rst_gpio);
    } else {
        ESP_LOGW(TAG, "⚠️ TP_RST 未连接，无法执行 TW3118 规格书要求的低电平硬件复位");
    }

    const uint32_t freq = config->i2c_freq_hz > 0 ?
                          config->i2c_freq_hz : GX610_TOUCH_I2C_FREQ_HZ;

    /* 保留范例中的 I2C 使能脚流程；当前范例配置为 GPIO_NUM_NC。 */
    gpio_num_t i2c_en_pin = TW31XX_I2C_EN_PIN;
    if (i2c_en_pin != GPIO_NUM_NC)
    {
        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << (uint32_t)i2c_en_pin),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&io_conf), fail, TAG,
                          "❌ 配置 I2C 使能引脚失败");
        ESP_GOTO_ON_ERROR(gpio_set_level(i2c_en_pin, 1), fail, TAG,
                          "❌ 拉高 I2C 使能引脚失败");
    }

    i2c_config_t bus_cfg = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = config->i2c_sda,
        .scl_io_num = config->i2c_scl,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = freq,
    };
    ESP_GOTO_ON_ERROR(i2c_param_config(dev->i2c_port, &bus_cfg), fail, TAG,
                      "❌ 配置触摸 I2C 总线失败");
    ESP_GOTO_ON_ERROR(i2c_driver_install(dev->i2c_port, I2C_MODE_MASTER, 0, 0, 0),
                      fail, TAG, "❌ 安装触摸 I2C 驱动失败");
    dev->i2c_driver_installed = true;
    ESP_LOGI(TAG, "🔍 完整移植范例 I2C 初始化（端口=%d，SDA=%d，SCL=%d，频率=%luHz）",
             dev->i2c_port, config->i2c_sda, config->i2c_scl, (unsigned long)freq);
    ESP_LOGI(TAG, "🔍 I2C 空闲电平：SDA=%d，SCL=%d（正常应均为 1）",
             gpio_get_level(config->i2c_sda), gpio_get_level(config->i2c_scl));

    if (dev->rst_gpio >= 0 && !dev->flags.shared_reset) {
        ESP_GOTO_ON_ERROR(gx610_touch_reset(dev), fail, TAG, "❌ 复位 TW31xx 失败");
    }

    tw31xx_full_bus_scan(dev->i2c_port);

    /*
     * 厂家范例只定义 7 位地址 0x0C/0x14。当前 AIbox 独立扫描程序实测
     * 发现 0x0C，因此这里复用完全相同的地址事务，再把 0x10FC 读取作为诊断。
     */
    const uint8_t candidates[] = {
        GX610_TOUCH_I2C_ADDR,
        GX610_TOUCH_I2C_ADDR_ALT,
    };
    uint16_t chip_id = 0;
    bool chip_id_valid = false;
    bool found = false;
    bool saw_timeout = false;
    esp_err_t probe_ret = ESP_ERR_NOT_FOUND;
    const TickType_t ready_start = xTaskGetTickCount();
    uint32_t last_report_second = UINT32_MAX;

    ESP_LOGI(TAG, "⏳ 等待 TW31xx 地址 0x0C/0x14 应答，最长 %d ms...",
             TW31XX_READY_TIMEOUT_MS);
    do {
        const uint32_t elapsed_ms =
            (uint32_t)((xTaskGetTickCount() - ready_start) * portTICK_PERIOD_MS);
        const uint32_t elapsed_second = elapsed_ms / 1000;
        if (elapsed_second != last_report_second && elapsed_second > 0) {
            ESP_LOGI(TAG, "⏳ 触摸控制器仍未就绪，已等待 %lu ms",
                     (unsigned long)elapsed_ms);
            last_report_second = elapsed_second;
        }

        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
            probe_ret = tw31xx_probe_address(dev->i2c_port, candidates[i]);
            if (probe_ret != ESP_OK) {
                if (probe_ret == ESP_ERR_TIMEOUT) {
                    saw_timeout = true;
                }
                continue;
            }

            dev->i2c_addr = candidates[i];
            found = true;
            ESP_LOGI(TAG, "✅ 发现触摸控制器地址：0x%02X", dev->i2c_addr);

            uint8_t raw_id[2] = {0};
            const esp_err_t identify_ret = tw31xx_read_chip_id_raw(dev, raw_id);
            if (identify_ret == ESP_OK) {
                chip_id = 0x3100 | raw_id[0];
                if (tw31xx_chip_id_is_valid(raw_id[0])) {
                    ESP_LOGI(TAG, "📌 TW31xx 标识原始值=%02X %02X，型号字节=0x%02X",
                             raw_id[0], raw_id[1], raw_id[0]);
                    chip_id_valid = true;
                } else {
                    ESP_LOGW(TAG,
                             "⚠️ 地址 0x%02X 已应答，但 0x10FC 原始值 %02X %02X 不在已知型号表中；按厂家流程继续挂载",
                             dev->i2c_addr, raw_id[0], raw_id[1]);
                }
            } else {
                ESP_LOGW(TAG,
                         "⚠️ 地址 0x%02X 已应答，但读取 0x10FC 失败：%s；芯片标识仅作诊断，按厂家流程继续挂载",
                         dev->i2c_addr, esp_err_to_name(identify_ret));
            }
            break;
        }

        if (found) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(TW31XX_READY_POLL_MS));
    } while ((uint32_t)((xTaskGetTickCount() - ready_start) * portTICK_PERIOD_MS) <
             TW31XX_READY_TIMEOUT_MS);

    if (!found) {
        ret = saw_timeout ? ESP_ERR_TIMEOUT : ESP_ERR_NOT_FOUND;
        ESP_LOGE(TAG, "❌ 等待 %d ms 后，TW31xx 地址 0x0C/0x14 均未应答：%s",
                 TW31XX_READY_TIMEOUT_MS, esp_err_to_name(ret));
        ESP_LOGE(TAG, "❌ 探测失败后的 I2C 电平：SDA=%d，SCL=%d",
                 gpio_get_level(config->i2c_sda), gpio_get_level(config->i2c_scl));
        goto fail;
    }

    if (dev->int_gpio >= 0) {
        /* 厂家范例 tpIntPullEnable=0；INTN 为低有效，只锁存下降沿。 */
        gpio_config_t int_conf = {
            .pin_bit_mask = 1ULL << dev->int_gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_NEGEDGE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&int_conf), fail, TAG, "❌ 配置触摸中断引脚失败");
        esp_err_t isr_ret = gpio_install_isr_service(0);
        ESP_GOTO_ON_FALSE(isr_ret == ESP_OK || isr_ret == ESP_ERR_INVALID_STATE,
                          isr_ret, fail, TAG, "❌ 安装 GPIO 中断服务失败");
        ESP_GOTO_ON_ERROR(gpio_isr_handler_add(dev->int_gpio, touch_isr, dev),
                          fail, TAG, "❌ 注册触摸内部中断处理失败");
        dev->isr_registered = true;
        ESP_GOTO_ON_ERROR(gpio_intr_enable(dev->int_gpio), fail, TAG,
                          "❌ 启用触摸内部中断失败");
        ESP_LOGI(TAG, "✅ 触摸地址确认后配置 INT=GPIO%d（无内部上下拉，低有效下降沿）",
                 dev->int_gpio);
        ESP_LOGI(TAG, "✅ TW31xx 下降沿中断捕获已启用");
        const int initial_int_level = gpio_get_level(dev->int_gpio);
        ESP_LOGI(TAG, "🔍 TW31xx INT 初始电平：GPIO%d=%d", dev->int_gpio,
                  initial_int_level);
        if (initial_int_level == 0) {
            dev->int_low_latched = true;
            dev->int_level_fallback_pending = true;
            ESP_LOGW(TAG, "⚠️ GPIO%d 启动时已为低电平，事件任务启动后立即读取 0x0000",
                     dev->int_gpio);
        } else {
            ESP_LOGI(TAG, "✅ GPIO%d 为高电平，仅监测 INT，不访问事件寄存器 0x0000",
                     dev->int_gpio);
        }
    }

    dev->flags.inited = 1;
    const BaseType_t task_ret = xTaskCreate(
        tw31xx_event_task, "tw31xx_event", TW31XX_WORKER_STACK_SIZE,
        dev, TW31XX_WORKER_PRIORITY, &dev->worker_task);
    if (task_ret != pdPASS) {
        ret = ESP_ERR_NO_MEM;
        ESP_LOGE(TAG, "❌ 创建 TW31xx 实时事件任务失败");
        goto fail;
    }
    *handle = dev;
    if (chip_id_valid) {
        ESP_LOGI(TAG, "✅ TW31xx 初始化完成（地址=0x%02X，芯片标识=0x%04X，坐标=%ux%u）",
                 dev->i2c_addr, chip_id, dev->x_max, dev->y_max);
    } else {
        ESP_LOGI(TAG,
                 "✅ 触摸控制器已尝试按 TW31xx 协议挂载（地址=0x%02X，坐标=%ux%u，芯片标识读取仅作诊断）",
                 dev->i2c_addr, dev->x_max, dev->y_max);
    }
    return ESP_OK;

fail:
    if (dev->worker_task) {
        dev->worker_stop = true;
        xTaskNotifyGive(dev->worker_task);
        vTaskDelete(dev->worker_task);
        dev->worker_task = NULL;
    }
    if (dev->isr_registered) {
        gpio_isr_handler_remove(dev->int_gpio);
    }
    if (dev->int_gpio >= 0) {
        gpio_reset_pin(dev->int_gpio);
    }
    if (dev->i2c_driver_installed) {
        i2c_driver_delete(dev->i2c_port);
    }
    if (dev->lock) {
        vSemaphoreDelete(dev->lock);
    }
    free(dev);
    return ret;
}

esp_err_t gx610_touch_del(gx610_touch_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "❌ 句柄无效");

    if (handle->isr_registered) {
        gpio_isr_handler_remove(handle->int_gpio);
        handle->isr_registered = false;
    }
    handle->worker_stop = true;
    if (handle->worker_task) {
        xTaskNotifyGive(handle->worker_task);
        const TickType_t stop_start = xTaskGetTickCount();
        while (handle->worker_task &&
               xTaskGetTickCount() - stop_start < pdMS_TO_TICKS(TW31XX_WORKER_STOP_MS)) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (handle->worker_task) {
            ESP_LOGW(TAG, "⚠️ TW31xx 实时事件任务未按时退出，强制停止");
            vTaskDelete(handle->worker_task);
            handle->worker_task = NULL;
        }
    }
    if (handle->int_gpio >= 0) {
        gpio_reset_pin(handle->int_gpio);
    }
    if (handle->rst_gpio >= 0 && !handle->flags.shared_reset) {
        gpio_reset_pin(handle->rst_gpio);
    }
    if (handle->i2c_driver_installed) {
        i2c_driver_delete(handle->i2c_port);
    }
    vSemaphoreDelete(handle->lock);
    free(handle);
    return ESP_OK;
}

esp_err_t gx610_touch_reset(gx610_touch_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "❌ 句柄无效");
    if (handle->rst_gpio < 0) {
        return ESP_OK;
    }
    if (handle->flags.shared_reset) {
        ESP_LOGW(TAG, "⚠️ GPIO%d 是 LCD/触摸共享复位，拒绝单独复位 TW31xx",
                 handle->rst_gpio);
        return ESP_ERR_NOT_SUPPORTED;
    }

    ESP_RETURN_ON_ERROR(gpio_set_level(handle->rst_gpio, 0), TAG,
                        "❌ 拉低 TW31xx 复位引脚失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(gpio_set_level(handle->rst_gpio, 1), TAG,
                        "❌ 释放 TW31xx 复位引脚失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

static esp_err_t tw31xx_process_event(gx610_touch_handle_t handle,
                                      gx610_touch_data_t *data,
                                      bool *touch_event_updated)
{
    ESP_RETURN_ON_FALSE(handle && data && touch_event_updated,
                        ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");
    memset(data, 0, sizeof(*data));
    *touch_event_updated = false;

    /* 事件寄存器只能在 INT 锁存后读取，空闲轮询会使 TW3118 读窗口失步。 */
    const uint32_t pending_irq_count = handle->irq_count;
    const bool irq_signaled = pending_irq_count != handle->handled_irq_count;
    const bool level_signaled = handle->int_level_fallback_pending;
    const bool signaled = irq_signaled || level_signaled;
    if (!signaled) {
        return ESP_OK;
    }
    if (!handle->first_irq_logged && irq_signaled) {
        ESP_LOGI(TAG, "📌 已捕获首个 TW31xx INT 下降沿，计数=%lu",
                  (unsigned long)pending_irq_count);
        handle->first_irq_logged = true;
    }
    if (!handle->first_level_fallback_logged && level_signaled) {
        ESP_LOGW(TAG, "⚠️ GPIO%d 已为低电平但下降沿 ISR 未锁存，使用厂家电平检查兜底",
                 handle->int_gpio);
        handle->first_level_fallback_logged = true;
    }

    if (xSemaphoreTake(handle->lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t header[TW31XX_EVENT_HEADER_SIZE] = {0};
    uint8_t payload[GX610_TOUCH_BUF_SIZE] = {0};
    bool diag_log = false;
    uint32_t diag_index = 0;
    esp_err_t ret = tw31xx_read_crc(
        handle, TW31XX_REG_EVENT, header, sizeof(header),
        TW31XX_I2C_RETRY_COUNT, true);
    bool should_done = true;
    if (ret != ESP_OK) {
        goto finish;
    }

    const uint16_t event = get_le16(&header[0]);
    const uint16_t address = get_le16(&header[2]);
    const uint16_t length = get_le16(&header[4]);
    if (handle->diag_event_count < TW31XX_DIAG_MAX_EVENTS) {
        diag_index = ++handle->diag_event_count;
        diag_log = true;
        tw31xx_log_diag_packet(diag_index, "事件头", header, sizeof(header));
        tw31xx_log_diag_crc(diag_index, "事件头", header, sizeof(header));
        ESP_LOGI(TAG,
                 "🧪 诊断帧%lu 事件：Event=%u，Address=0x%04X，Length=%u，GPIO%d=%d",
                 (unsigned long)diag_index, event, address, length,
                 handle->int_gpio, gpio_get_level(handle->int_gpio));
    }

    if (event == TW31XX_EVENT_PON) {
        ESP_LOGI(TAG, "✅ 已接收 TW31xx PON 事件（地址=0x%04X，长度=%u）",
                 address, length);
    }
    if (event == TW31XX_EVENT_TOUCH) {
        if (length < TW31XX_TOUCH_INFO_SIZE + TW31XX_CRC_SIZE ||
            length > sizeof(payload)) {
            ESP_LOGW(TAG, "⚠️ TW31xx 触摸载荷长度异常：%u", length);
            ret = ESP_ERR_INVALID_SIZE;
        } else {
            ret = tw31xx_read_crc(handle, address, payload, length,
                                  TW31XX_I2C_RETRY_COUNT, true);
        }

        if (ret == ESP_OK) {
            if (diag_log) {
                tw31xx_log_diag_packet(diag_index, "触摸载荷", payload, length);
                tw31xx_log_diag_crc(diag_index, "触摸载荷", payload, length);
            }
            *touch_event_updated = true;
            const uint32_t screen_info = get_le32(&payload[0]);
            uint8_t point_num = (screen_info >> 25) & 0x1F;
            const size_t available_points =
                (length - TW31XX_TOUCH_INFO_SIZE - TW31XX_CRC_SIZE) / TW31XX_POINT_SIZE;
            if (point_num > available_points) {
                point_num = (uint8_t)available_points;
            }
            if (point_num > GX610_TOUCH_MAX_POINTS) {
                point_num = GX610_TOUCH_MAX_POINTS;
            }

            for (uint8_t i = 0; i < point_num; ++i) {
                const uint32_t raw = get_le32(&payload[TW31XX_TOUCH_INFO_SIZE +
                                                       i * TW31XX_POINT_SIZE]);
                const bool pressed = (raw >> 31) != 0;
                const uint16_t raw_x = (raw >> 13) & 0x1FFF;
                const uint16_t raw_y = raw & 0x1FFF;
                const uint8_t id = (raw >> 26) & 0x1F;
                if (diag_log) {
                    ESP_LOGI(TAG,
                             "🖱️ 诊断帧%lu 点%u：Raw=0x%08lX，X=%u，Y=%u，ID=%u，Stat=%u",
                             (unsigned long)diag_index, i,
                             (unsigned long)raw, raw_x, raw_y, id, pressed ? 1 : 0);
                }
                if (!pressed) {
                    continue;
                }

                uint16_t x = raw_x;
                uint16_t y = raw_y;
                if (!handle->first_point_logged) {
                    ESP_LOGI(TAG, "📌 首个原始触摸点：X=%u，Y=%u，ID=%u", x, y, id);
                    handle->first_point_logged = true;
                }

                if (handle->flags.swap_xy) {
                    const uint16_t tmp = x;
                    x = y;
                    y = tmp;
                }
                if (x >= handle->x_max || y >= handle->y_max) {
                    if (!handle->invalid_point_logged) {
                        ESP_LOGW(TAG,
                                 "⚠️ 丢弃首个越界触摸点：X=%u，Y=%u，有效范围=%ux%u",
                                 x, y, handle->x_max, handle->y_max);
                        handle->invalid_point_logged = true;
                    }
                    continue;
                }
                if (handle->flags.mirror_x) {
                    x = handle->x_max - 1 - x;
                }
                if (handle->flags.mirror_y) {
                    y = handle->y_max - 1 - y;
                }

                gx610_touch_point_t *point = &data->points[data->point_num++];
                point->x = x;
                point->y = y;
                point->id = id;
                point->event = GX610_TOUCH_EVT_CONTACT;
                point->weight = 1;
                point->area = 1;
            }
        }
    }

finish:
    if (should_done) {
        const esp_err_t done_ret = tw31xx_done(handle);
        if (diag_log && done_ret == ESP_OK) {
            ESP_LOGI(TAG, "✅ 诊断帧%lu DONE：已写 0x10FF=0x01",
                     (unsigned long)diag_index);
            if (diag_index == TW31XX_DIAG_MAX_EVENTS) {
                ESP_LOGI(TAG, "✅ 已完成前 %d 帧诊断输出，后续事件继续处理但不再打印原始包",
                         TW31XX_DIAG_MAX_EVENTS);
            }
        }
        if (ret == ESP_OK) {
            ret = done_ret;
        }
    }

    /* 每次事件头读取都已写 DONE；合并处理期间锁存的同一 INTN 事件。 */
    handle->handled_irq_count = handle->irq_count;
    handle->int_level_fallback_pending = false;

    xSemaphoreGive(handle->lock);
    return ret;
}

/*
 * 使用任务通知立即响应 INTN 下降沿，并以 1 ms 周期检查 INTN 低电平，
 * 再通过共享样本向上层提供坐标。这里按厂家
 * _tpChkIntActive() 检查实际低电平作为漏中断兜底。INTN 为高时绝不访问
 * 事件寄存器，防止空闲轮询破坏事件读窗口。
 */
static void tw31xx_event_task(void *arg)
{
    gx610_touch_handle_t handle = (gx610_touch_handle_t)arg;
    const TickType_t start_tick = xTaskGetTickCount();
    bool no_irq_logged = false;
    ESP_LOGI(TAG,
             "✅ TW31xx 实时事件任务已启动（GPIO%d 下降沿立即唤醒，1 ms 低电平监测）",
             handle->int_gpio);

    while (!handle->worker_stop) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TW31XX_WORKER_WAIT_MS));
        if (handle->worker_stop) {
            break;
        }

        /*
         * 厂家范例即使启用 ISR 也会检查 INTN 有效电平，处理 GPIO 中断标志
         * 未置位但控制器已拉低 INTN 的情况。只在高到低状态变化时兜底一次，
         * 不会在空闲高电平时读取 0x0000。
         */
        const int int_level = handle->int_gpio >= 0 ?
                              gpio_get_level(handle->int_gpio) : 1;
        if (int_level != 0) {
            handle->int_low_latched = false;
        } else if (!handle->int_low_latched) {
            handle->int_low_latched = true;
            if (handle->irq_count == handle->handled_irq_count) {
                handle->int_level_fallback_pending = true;
            }
        }

        if (!no_irq_logged && handle->irq_count == 0 &&
            !handle->first_level_fallback_logged &&
            xTaskGetTickCount() - start_tick >= pdMS_TO_TICKS(TW31XX_INT_DIAG_TIMEOUT_MS)) {
            ESP_LOGW(TAG,
                     "⚠️ %d ms 内 GPIO%d 无下降沿且当前电平=%d；若已触摸，请检查 INTN 与触摸供电",
                     TW31XX_INT_DIAG_TIMEOUT_MS, handle->int_gpio, int_level);
            no_irq_logged = true;
        }

        gx610_touch_data_t event_data = {0};
        bool touch_event_updated = false;
        const esp_err_t ret = tw31xx_process_event(
            handle, &event_data, &touch_event_updated);
        if (ret == ESP_OK && touch_event_updated) {
            if (xSemaphoreTake(handle->lock, pdMS_TO_TICKS(100)) == pdTRUE) {
                handle->cached_data = event_data;
                xSemaphoreGive(handle->lock);
            }
        }
    }

    handle->worker_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t gx610_touch_read(gx610_touch_handle_t handle, gx610_touch_data_t *data)
{
    ESP_RETURN_ON_FALSE(handle && data, ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");

    if (!handle->first_read_logged) {
        ESP_LOGI(TAG, "✅ LVGL 触摸读取回调已运行（读取实时任务缓存）");
        handle->first_read_logged = true;
    }

    if (xSemaphoreTake(handle->lock, pdMS_TO_TICKS(20)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    *data = handle->cached_data;
    xSemaphoreGive(handle->lock);
    return ESP_OK;
}

esp_err_t gx610_touch_get_chip_id(gx610_touch_handle_t handle, uint16_t *chip_id)
{
    ESP_RETURN_ON_FALSE(handle && chip_id, ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");

    uint8_t raw_id[2] = {0};
    ESP_RETURN_ON_ERROR(tw31xx_read_chip_id_raw(handle, raw_id),
                        TAG, "❌ 读取 TW31xx 芯片标识寄存器失败");

    /* 厂家范例用低字节区分 3110/3118/3106，并固定补 0x3100。 */
    *chip_id = 0x3100 | raw_id[0];
    ESP_LOGI(TAG, "📌 TW31xx 标识原始值=%02X %02X，型号字节=0x%02X",
              raw_id[0], raw_id[1], raw_id[0]);
    ESP_RETURN_ON_FALSE(tw31xx_chip_id_is_valid(raw_id[0]),
                        ESP_ERR_NOT_SUPPORTED, TAG,
                        "❌ 地址 0x%02X 有设备应答，但芯片标识 0x%04X 不符合 TW31xx 协议",
                        handle->i2c_addr, *chip_id);
    return ESP_OK;
}

esp_err_t gx610_touch_register_cb(gx610_touch_handle_t handle,
                                  gx610_touch_cb_t callback, void *user_data)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "❌ 句柄无效");

    handle->callback = callback;
    handle->user_data = user_data;
    return ESP_OK;
}

esp_err_t gx610_touch_set_swap_xy(gx610_touch_handle_t handle,
                                  bool swap_xy, bool mirror_x, bool mirror_y)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "❌ 句柄无效");
    handle->flags.swap_xy = swap_xy;
    handle->flags.mirror_x = mirror_x;
    handle->flags.mirror_y = mirror_y;
    ESP_LOGI(TAG, "🔧 坐标变换：swap_xy=%d，mirror_x=%d，mirror_y=%d",
             swap_xy, mirror_x, mirror_y);
    return ESP_OK;
}

bool gx610_touch_is_pressed(gx610_touch_handle_t handle)
{
    return handle && handle->int_gpio >= 0 && gpio_get_level(handle->int_gpio) == 0;
}
