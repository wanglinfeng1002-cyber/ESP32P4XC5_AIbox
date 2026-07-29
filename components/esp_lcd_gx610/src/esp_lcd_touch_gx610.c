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

/*
 * PON 事件的载荷就是厂家 techwin_get_info() 读的设备信息块（RAM2_DEV，240 字节）。
 * 字段偏移取自厂家范例 tw31xx_raw.c:733-747。这里只读一次用于开机自报：
 * 控制器自报的 max_x/max_y 是校核坐标范围的唯一权威依据；型号与固件/参数版本
 * 是向屏厂反馈"这颗 TP 参数被配成单指"时必须附上的凭据。
 */
#define TW31XX_DEV_INFO_MIN_LEN     200
#define TW31XX_DEV_INFO_OFF_IC_ID     0
#define TW31XX_DEV_INFO_OFF_FW_VER    8
#define TW31XX_DEV_INFO_OFF_PARAM_VER 12
#define TW31XX_DEV_INFO_OFF_MAX_X    20
#define TW31XX_DEV_INFO_OFF_MAX_Y    22
#define TW31XX_DEV_INFO_OFF_MODEL    64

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
/*
 * INTN 空闲（高电平）时只做兜底轮询：下降沿 ISR 会立刻用任务通知唤醒本任务，
 * 20 ms 的超时仅用于补偿极小概率的漏中断，把空闲唤醒从 1000 次/秒降到 50 次/秒。
 * INTN 仍为低时按 1 ms 连续取事件，保证拖动期间的最小延迟。
 */
#define TW31XX_IDLE_WAIT_MS         20
#define TW31XX_BUSY_WAIT_MS          1
/* 超时未收到新触摸事件且 INTN 已释放，判定为抬手，避免丢包导致的“卡按下”。 */
#define TW31XX_RELEASE_TIMEOUT_MS   80
#define TW31XX_INT_DIAG_TIMEOUT_MS 3000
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
    gx610_touch_data_cb_t data_cb;      // 事件任务上下文的完整多点回调
    void *data_cb_user;
    /* bus_lock 只保护 I2C 事务；坐标缓存改用自旋锁，LVGL 读取不会被 I2C 阻塞。 */
    SemaphoreHandle_t lock;
    portMUX_TYPE data_spinlock;
    TaskHandle_t worker_task;
    gx610_touch_data_t cached_data;
    TickType_t last_event_tick;
    volatile bool worker_stop;
    bool first_point_logged;
    bool invalid_point_logged;
    bool i2c_driver_installed;
    bool isr_registered;
    bool first_crc_failure_logged;
    bool reverse_crc_logged;
    bool multi_point_logged;
    bool int_low_latched;
    bool int_level_fallback_pending;
    volatile uint32_t irq_count;
    uint32_t handled_irq_count;
    uint32_t crc_failure_count;
    uint16_t last_event_code;
    uint16_t last_report_len;      // 上报形态诊断：上一帧的载荷长度
    uint8_t last_report_id;        // 上报形态诊断：上一帧的首点 ID
    uint8_t max_points_seen;       // 历史最大同帧触点数
    volatile bool verbose;         // 逐帧逐点打印（纯驱动验证用）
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

/* 坐标缓存的读写都在自旋锁内完成：拷贝不到 1 us，绝不会让 LVGL 等待 I2C。 */
static void tw31xx_store_points(gx610_touch_handle_t handle,
                                const gx610_touch_data_t *data)
{
    const TickType_t now = xTaskGetTickCount();

    taskENTER_CRITICAL(&handle->data_spinlock);
    handle->cached_data = *data;
    handle->last_event_tick = now;
    taskEXIT_CRITICAL(&handle->data_spinlock);
}

/*
 * 抬手事件正常会由控制器上报 point_num=0；但若该帧 CRC 连续失败被丢弃，
 * 缓存会一直停在按下状态。这里在 INTN 已释放且超时无新事件时兜底清零。
 * 返回 true 表示确实清掉了残留按压（调用方需向数据回调补发一帧空数据）。
 */
static bool tw31xx_expire_stale_press(gx610_touch_handle_t handle)
{
    if (handle->int_gpio >= 0 && gpio_get_level(handle->int_gpio) == 0) {
        return false;
    }

    const TickType_t now = xTaskGetTickCount();
    bool cleared = false;
    taskENTER_CRITICAL(&handle->data_spinlock);
    if (handle->cached_data.point_num > 0 &&
        now - handle->last_event_tick >= pdMS_TO_TICKS(TW31XX_RELEASE_TIMEOUT_MS)) {
        memset(&handle->cached_data, 0, sizeof(handle->cached_data));
        cleared = true;
    }
    taskEXIT_CRITICAL(&handle->data_spinlock);
    return cleared;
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

/*
 * 解析并打印 PON 载荷里的设备信息块。开机只发生一次，失败不影响触摸工作。
 * 厂家范例把这块信息用在 techwin_get_info()（校验固件 checksum），我们只做自报。
 */
static void tw31xx_log_device_info(gx610_touch_handle_t handle,
                                   uint16_t address, uint16_t length)
{
    if (length < TW31XX_DEV_INFO_MIN_LEN + TW31XX_CRC_SIZE) {
        return;
    }

    uint8_t *info = calloc(1, length);
    if (!info) {
        return;
    }

    if (tw31xx_read_crc(handle, address, info, length,
                        TW31XX_I2C_RETRY_COUNT, false) == ESP_OK) {
        /* 型号名是 127 字节定长区，非 ASCII 处截断，避免把二进制打进日志 */
        char model[40] = {0};
        for (size_t i = 0; i + 1 < sizeof(model); ++i) {
            const uint8_t c = info[TW31XX_DEV_INFO_OFF_MODEL + i];
            if (c < 0x20 || c > 0x7E) {
                break;
            }
            model[i] = (char)c;
        }

        ESP_LOGI(TAG,
                 "📋 TW31xx 设备信息：型号=\"%s\"，IC=0x%08lX，固件版本=0x%08lX，参数版本=0x%08lX",
                 model,
                 (unsigned long)get_le32(&info[TW31XX_DEV_INFO_OFF_IC_ID]),
                 (unsigned long)get_le32(&info[TW31XX_DEV_INFO_OFF_FW_VER]),
                 (unsigned long)get_le32(&info[TW31XX_DEV_INFO_OFF_PARAM_VER]));
        /*
         * 控制器自报的是「变换前」的原生坐标上限，驱动的 x_max/y_max 是
         * 「变换后」的面板坐标上限。swap_xy=1 时两者应交叉相等，直接判定给出
         * 结论，避免把正常的交叉关系误读成配置不符。
         */
        const uint16_t dev_max_x = get_le16(&info[TW31XX_DEV_INFO_OFF_MAX_X]);
        const uint16_t dev_max_y = get_le16(&info[TW31XX_DEV_INFO_OFF_MAX_Y]);
        const bool consistent = handle->flags.swap_xy ?
            (dev_max_x == handle->y_max && dev_max_y == handle->x_max) :
            (dev_max_x == handle->x_max && dev_max_y == handle->y_max);
        ESP_LOGI(TAG,
                 "📋 控制器自报原生坐标上限：%ux%u；驱动输出范围：%ux%u（swap_xy=%d）→ %s",
                 dev_max_x, dev_max_y, handle->x_max, handle->y_max,
                 handle->flags.swap_xy, consistent ? "一致" : "⚠️ 不一致，请检查配置");
    }

    free(info);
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

    portMUX_TYPE data_spinlock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    dev->data_spinlock = data_spinlock;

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

    if (dev->rst_gpio >= 0 && !dev->flags.shared_reset) {
        ESP_GOTO_ON_ERROR(gx610_touch_reset(dev), fail, TAG, "❌ 复位 TW31xx 失败");
    }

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
        if (gpio_get_level(dev->int_gpio) == 0) {
            dev->int_low_latched = true;
            dev->int_level_fallback_pending = true;
            ESP_LOGW(TAG, "⚠️ GPIO%d 启动时已为低电平，事件任务启动后立即读取 0x0000",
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
    handle->last_event_code = TW31XX_EVENT_NONE;

    /* 事件寄存器只能在 INT 锁存后读取，空闲轮询会使 TW3118 读窗口失步。 */
    const bool irq_signaled = handle->irq_count != handle->handled_irq_count;
    const bool signaled = irq_signaled || handle->int_level_fallback_pending;
    if (!signaled) {
        return ESP_OK;
    }

    if (xSemaphoreTake(handle->lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t header[TW31XX_EVENT_HEADER_SIZE] = {0};
    uint8_t payload[GX610_TOUCH_BUF_SIZE] = {0};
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
    handle->last_event_code = event;

    /*
     * INTN 低电平兜底路径有可能在控制器还没把新事件写进 0x0000 时抢先读到，
     * 此时事件号为 NONE。若照旧写 DONE，会把紧随其后的真实事件一起确认掉，
     * 表现为拖动过程中偶发丢点，因此空事件必须直接返回。
     */
    if (event == TW31XX_EVENT_NONE) {
        should_done = false;
        goto finish;
    }

    if (event == TW31XX_EVENT_PON) {
        tw31xx_log_device_info(handle, address, length);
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
            *touch_event_updated = true;
            const uint32_t screen_info = get_le32(&payload[0]);
            const uint8_t scr_num = (screen_info >> 25) & 0x1F;

            /*
             * 点数以「报文长度」为准，不用 ScrInfo.ScrNum 裁剪。
             * Length 是控制器自己写进事件头的，是报文里唯一无歧义的点数依据；
             * 而 ScrNum 的语义（触点数 or 屏编号）厂家范例从未使用过——若它其实
             * 是屏编号，拿它裁剪会把真实上报的第 2 点直接丢掉。每个触点自带的
             * Stat 位已经能过滤未按下的点，不需要额外裁剪。
             */
            size_t point_num =
                (length - TW31XX_TOUCH_INFO_SIZE - TW31XX_CRC_SIZE) / TW31XX_POINT_SIZE;
            if (point_num > GX610_TOUCH_MAX_POINTS) {
                point_num = GX610_TOUCH_MAX_POINTS;
            }
            if (point_num > 1 && !handle->multi_point_logged) {
                ESP_LOGI(TAG, "📌 控制器首次上报多点：%u 点（载荷长度=%u，ScrNum=%u）",
                         (unsigned)point_num, length, scr_num);
                handle->multi_point_logged = true;
            }
            if (point_num > handle->max_points_seen) {
                handle->max_points_seen = (uint8_t)point_num;
            }
            if (handle->verbose) {
                ESP_LOGI(TAG, "🧪 帧：Length=%u，ScrNum=%u，解析点数=%u",
                         length, scr_num, (unsigned)point_num);
            }

            /*
             * 上报形态诊断：只在「报文长度」或「首点 ID」变化时打一行。
             * 单指稳定按压不刷屏；双指若同帧上报则长度变化（18→22），
             * 若分帧交替上报则首点 ID 变化——两种多点形态都能捕获。
             */
            const uint8_t first_id = point_num ?
                (uint8_t)((get_le32(&payload[TW31XX_TOUCH_INFO_SIZE]) >> 26) & 0x1F) : 0xFF;
            if (length != handle->last_report_len || first_id != handle->last_report_id) {
                ESP_LOGI(TAG, "📐 上报形态：长度=%u → %u 点，ScrNum=%u，首点ID=%u",
                         length, (unsigned)point_num, scr_num, first_id);
                handle->last_report_len = length;
                handle->last_report_id = first_id;
            }

            for (uint8_t i = 0; i < point_num; ++i) {
                const uint32_t raw = get_le32(&payload[TW31XX_TOUCH_INFO_SIZE +
                                                       i * TW31XX_POINT_SIZE]);
                const bool pressed = (raw >> 31) != 0;
                const uint16_t raw_x = (raw >> 13) & 0x1FFF;
                const uint16_t raw_y = raw & 0x1FFF;
                const uint8_t id = (raw >> 26) & 0x1F;
                /* 未按下的点也打印：抬起的第 2 指会以 Stat=0 出现，同样是信息 */
                if (handle->verbose) {
                    ESP_LOGI(TAG, "🧪   点%u：Raw=0x%08lX，ID=%u，X=%u，Y=%u，Stat=%u",
                             i, (unsigned long)raw, id, raw_x, raw_y, pressed ? 1 : 0);
                }
                if (!pressed) {
                    continue;
                }

                uint16_t x = raw_x;
                uint16_t y = raw_y;
                if (handle->flags.swap_xy) {
                    const uint16_t tmp = x;
                    x = y;
                    y = tmp;
                }

                /*
                 * 控制器上报分辨率与面板可能有 ±1 或整体缩放的偏差，边缘点直接丢弃
                 * 会让屏幕四周变成死区。这里只在首次越界时告警（提示 swap/mirror
                 * 配置可能不对），坐标一律夹紧到有效范围内继续上报。
                 */
                if (x >= handle->x_max || y >= handle->y_max) {
                    if (!handle->invalid_point_logged) {
                        ESP_LOGW(TAG,
                                 "⚠️ 触摸点越界已夹紧：X=%u，Y=%u，有效范围=%ux%u（若持续出现请检查 swap_xy/分辨率配置）",
                                 x, y, handle->x_max, handle->y_max);
                        handle->invalid_point_logged = true;
                    }
                    if (x >= handle->x_max) {
                        x = handle->x_max - 1;
                    }
                    if (y >= handle->y_max) {
                        y = handle->y_max - 1;
                    }
                }

                if (handle->flags.mirror_x) {
                    x = handle->x_max - 1 - x;
                }
                if (handle->flags.mirror_y) {
                    y = handle->y_max - 1 - y;
                }

                if (!handle->first_point_logged) {
                    ESP_LOGI(TAG,
                             "📌 首个触摸点：原始 X=%u/Y=%u → 输出 X=%u/Y=%u（ID=%u，swap=%d，mirror=%d/%d，范围=%ux%u）",
                             raw_x, raw_y, x, y, id, handle->flags.swap_xy,
                             handle->flags.mirror_x, handle->flags.mirror_y,
                             handle->x_max, handle->y_max);
                    handle->first_point_logged = true;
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
 * 事件驱动：INTN 下降沿 ISR 用任务通知立即唤醒本任务，空闲时长时间阻塞，
 * 只有 INTN 仍为低（或已有未处理的中断计数）时才进入 1 ms 连续取事件节奏。
 * 这里按厂家 _tpChkIntActive() 以实际低电平作为漏中断兜底。
 * INTN 为高时绝不访问事件寄存器，防止空闲轮询破坏事件读窗口。
 */
static void tw31xx_event_task(void *arg)
{
    gx610_touch_handle_t handle = (gx610_touch_handle_t)arg;
    const TickType_t start_tick = xTaskGetTickCount();
    bool no_irq_logged = false;
    uint32_t empty_streak = 0;

    while (!handle->worker_stop) {
        const int int_level = handle->int_gpio >= 0 ?
                              gpio_get_level(handle->int_gpio) : 0;
        const bool int_active = int_level == 0;
        const bool irq_pending = handle->irq_count != handle->handled_irq_count;

        if (!no_irq_logged && handle->irq_count == 0 &&
            xTaskGetTickCount() - start_tick >= pdMS_TO_TICKS(TW31XX_INT_DIAG_TIMEOUT_MS)) {
            ESP_LOGW(TAG,
                     "⚠️ %d ms 内 GPIO%d 无下降沿且当前电平=%d；若已触摸，请检查 INTN 与触摸供电",
                     TW31XX_INT_DIAG_TIMEOUT_MS, handle->int_gpio, int_level);
            no_irq_logged = true;
        }

        if (!int_active && !irq_pending) {
            /* INTN 空闲：阻塞等待 ISR 通知，不再每毫秒空转唤醒。 */
            handle->int_low_latched = false;
            empty_streak = 0;
            if (tw31xx_expire_stale_press(handle) && handle->data_cb) {
                /* 兜底清掉的残留按压也要通知监听者，否则和弦会有音符卡住不放 */
                const gx610_touch_data_t empty = {0};
                handle->data_cb(&empty, handle->data_cb_user);
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TW31XX_IDLE_WAIT_MS));
            continue;
        }

        /* 控制器在连续事件之间可能不再产生新的下降沿，以电平为准补读一次。 */
        if (int_active && !irq_pending) {
            handle->int_level_fallback_pending = true;
        }
        handle->int_low_latched = int_active;

        gx610_touch_data_t event_data = {0};
        bool touch_event_updated = false;
        const esp_err_t ret = tw31xx_process_event(
            handle, &event_data, &touch_event_updated);
        if (ret == ESP_OK && touch_event_updated) {
            tw31xx_store_points(handle, &event_data);
            if (handle->data_cb) {
                handle->data_cb(&event_data, handle->data_cb_user);
            }
        }

        /*
         * INTN 若因硬件异常长期为低，控制器会一直回空事件；连续几次空读后
         * 退回空闲节奏，避免把 I2C 总线和 CPU 全部占满。
         */
        if (handle->last_event_code == TW31XX_EVENT_NONE) {
            empty_streak++;
        } else {
            empty_streak = 0;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(empty_streak >= 3 ?
                                               TW31XX_IDLE_WAIT_MS :
                                               TW31XX_BUSY_WAIT_MS));
    }

    handle->worker_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t gx610_touch_read(gx610_touch_handle_t handle, gx610_touch_data_t *data)
{
    ESP_RETURN_ON_FALSE(handle && data, ESP_ERR_INVALID_ARG, TAG, "❌ 参数无效");

    /*
     * 只取自旋锁，不与 I2C 事务共用互斥量：拖动期间事件任务持锁做 I2C 读写，
     * 旧实现会让 LVGL 读回调超时返回 ESP_ERR_TIMEOUT，被上层当成抬手而断触。
     */
    taskENTER_CRITICAL(&handle->data_spinlock);
    *data = handle->cached_data;
    taskEXIT_CRITICAL(&handle->data_spinlock);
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

esp_err_t gx610_touch_set_verbose(gx610_touch_handle_t handle, bool enable)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "❌ 句柄无效");
    handle->verbose = enable;
    return ESP_OK;
}

uint8_t gx610_touch_get_max_points_seen(gx610_touch_handle_t handle)
{
    return handle ? handle->max_points_seen : 0;
}

esp_err_t gx610_touch_register_data_cb(gx610_touch_handle_t handle,
                                       gx610_touch_data_cb_t callback,
                                       void *user_data)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "❌ 句柄无效");

    /* 先写 user_data 再写函数指针：事件任务无锁读取，保证不会拿到半初始化的组合 */
    handle->data_cb_user = user_data;
    handle->data_cb = callback;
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
