// -*- coding: utf-8 -*-
// SC7A20 三轴加速度计驱动 + 串口打印测试任务。
// 寄存器布局与 LIS3DH 一致：多字节连续读需要把子地址最高位置 1（0x80）开启自增。
#include "sc7a20.h"
#include "board_gpio_isr.h"

#include <math.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "SC7A20";

#define SC7A20_ADDR_SA0_LOW     0x18
#define SC7A20_ADDR_SA0_HIGH    0x19
#define SC7A20_I2C_FREQ_HZ      400000
#define SC7A20_I2C_TIMEOUT_MS   100

#define SC7A20_REG_WHO_AM_I     0x0F
#define SC7A20_REG_CTRL1        0x20
#define SC7A20_REG_CTRL4        0x23
#define SC7A20_REG_STATUS       0x27
#define SC7A20_REG_OUT_X_L      0x28
#define SC7A20_REG_AUTO_INC     0x80    // 子地址 bit7：多字节读自增

#define SC7A20_WHO_AM_I_VALUE   0x11
// CTRL1：ODR=100Hz(0101)，正常模式(LPen=0)，XYZ 使能
#define SC7A20_CTRL1_100HZ_XYZ  0x57
// CTRL4：BDU=1（高低字节读取期间不更新），FS=±2g，HR=1（12 位高分辨率）
#define SC7A20_CTRL4_BDU_HR_2G  0x88
#define SC7A20_STATUS_ZYXDA     (1 << 3)

#define SC7A20_TEST_PERIOD_MS   500
#define SC7A20_TEST_TASK_STACK  3072
#define SC7A20_TEST_TASK_PRIO   3

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_dev = NULL;
static uint8_t s_addr = 0;
static const char *IRQ_TAG = "SC7_INT";
static TaskHandle_t s_irq_task;
#ifdef CONFIG_P4_SC7A20_INT_GPIO
#define SC7_INT_GPIO CONFIG_P4_SC7A20_INT_GPIO
#else
#define SC7_INT_GPIO GPIO_NUM_32
#endif

static esp_err_t sc7a20_write_reg(uint8_t reg, uint8_t val)
{
    const uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_dev, buf, sizeof(buf), SC7A20_I2C_TIMEOUT_MS);
}

static esp_err_t sc7a20_read_regs(uint8_t reg, uint8_t *data, size_t len)
{
    const uint8_t sub = (len > 1) ? (reg | SC7A20_REG_AUTO_INC) : reg;
    return i2c_master_transmit_receive(s_dev, &sub, 1, data, len, SC7A20_I2C_TIMEOUT_MS);
}

// 在两个候选地址上找 WHO_AM_I==0x11 的器件，找到后把 s_dev 挂到该地址
static esp_err_t sc7a20_probe(void)
{
    const uint8_t candidates[] = { SC7A20_ADDR_SA0_LOW, SC7A20_ADDR_SA0_HIGH };
    for (size_t i = 0; i < sizeof(candidates); ++i) {
        const uint8_t addr = candidates[i];
        if (i2c_master_probe(s_bus, addr, SC7A20_I2C_TIMEOUT_MS) != ESP_OK) {
            ESP_LOGI(TAG, "地址 0x%02X 无应答", addr);
            continue;
        }
        const i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = SC7A20_I2C_FREQ_HZ,
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev), TAG,
                            "添加 I2C 设备 0x%02X 失败", addr);
        uint8_t who = 0;
        esp_err_t err = sc7a20_read_regs(SC7A20_REG_WHO_AM_I, &who, 1);
        if (err == ESP_OK && who == SC7A20_WHO_AM_I_VALUE) {
            s_addr = addr;
            ESP_LOGI(TAG, "✅ 在 0x%02X 找到 SC7A20，WHO_AM_I=0x%02X", addr, who);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "地址 0x%02X 有应答但 WHO_AM_I=0x%02X（%s），不是 SC7A20",
                 addr, who, esp_err_to_name(err));
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t sc7a20_init(gpio_num_t sda, gpio_num_t scl)
{
    ESP_RETURN_ON_FALSE(s_bus == NULL, ESP_ERR_INVALID_STATE, TAG, "已初始化");

    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,   // 板上应有外部上拉，内部上拉只做兜底
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "创建 I2C0 总线失败");
    ESP_LOGI(TAG, "I2C0 总线已创建：SDA=IO%d SCL=IO%d，%d kHz", sda, scl, SC7A20_I2C_FREQ_HZ / 1000);

    esp_err_t err = sc7a20_probe();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "❌ 未找到 SC7A20：0x18/0x19 均无有效应答，检查供电、SA0 和 I2C 走线");
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
        return err;
    }

    ESP_RETURN_ON_ERROR(sc7a20_write_reg(SC7A20_REG_CTRL4, SC7A20_CTRL4_BDU_HR_2G), TAG, "写 CTRL4 失败");
    ESP_RETURN_ON_ERROR(sc7a20_write_reg(SC7A20_REG_CTRL1, SC7A20_CTRL1_100HZ_XYZ), TAG, "写 CTRL1 失败");
    // 回读确认配置真的写进去了（区分“总线通但器件不接受写”的情况）
    uint8_t ctrl[2] = {0};
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(SC7A20_REG_CTRL1, &ctrl[0], 1), TAG, "回读 CTRL1 失败");
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(SC7A20_REG_CTRL4, &ctrl[1], 1), TAG, "回读 CTRL4 失败");
    ESP_LOGI(TAG, "配置完成：CTRL1=0x%02X CTRL4=0x%02X（100 Hz，±2g，高分辨率，BDU）", ctrl[0], ctrl[1]);
    vTaskDelay(pdMS_TO_TICKS(20));   // 等首个采样周期
    return ESP_OK;
}

esp_err_t sc7a20_read(sc7a20_sample_t *out)
{
    ESP_RETURN_ON_FALSE(out, ESP_ERR_INVALID_ARG, TAG, "out 为空");
    ESP_RETURN_ON_FALSE(s_dev, ESP_ERR_INVALID_STATE, TAG, "未初始化");

    uint8_t raw[6] = {0};
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(SC7A20_REG_OUT_X_L, raw, sizeof(raw)), TAG, "读 OUT_X..Z 失败");
    // 12 位数据左对齐在 16 位里：先按 int16 拼，再算术右移 4 位；±2g HR 下 1 LSB = 1 mg
    out->x_mg = (int16_t)((int16_t)((raw[1] << 8) | raw[0]) >> 4);
    out->y_mg = (int16_t)((int16_t)((raw[3] << 8) | raw[2]) >> 4);
    out->z_mg = (int16_t)((int16_t)((raw[5] << 8) | raw[4]) >> 4);
    return ESP_OK;
}

uint8_t sc7a20_get_addr(void)
{
    return s_addr;
}

i2c_master_bus_handle_t sc7a20_get_i2c_bus(void)
{
    return s_bus;
}


static void sc7a20_irq_isr(void *arg)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR((TaskHandle_t)arg, &woken);
    portYIELD_FROM_ISR(woken);
}

static esp_err_t sc7a20_irq_init(void)
{
    // 士兰 SC7A20 说明书 0.4 第12节：HPIS1=1，仅对中断去除重力直流分量，保留原始三轴输出。
    // INT1_CFG=0x2A 仅启用三轴高事件，256mg/10ms；LIR_INT1 锁存，INT1 高有效。
    // 当前板卡实测 0x3F 在静止时持续产生 0x55 低事件，不能用于晃动验收。
    // 原理图：U5 第5脚 INT1 -> SC7_INT -> P4 IO32；INT2 未连接。
    const uint8_t config[][2] = {
        {0x22, 0x00}, {0x30, 0x00}, {0x21, 0x01}, {0x24, 0x08},
        {0x25, 0x00}, {0x32, 0x10}, {0x33, 0x01},
    };
    for (size_t i = 0; i < sizeof(config) / sizeof(config[0]); ++i) {
        uint8_t actual = 0;
        ESP_RETURN_ON_ERROR(sc7a20_write_reg(config[i][0], config[i][1]), IRQ_TAG, "写中断配置失败");
        ESP_RETURN_ON_ERROR(sc7a20_read_regs(config[i][0], &actual, 1), IRQ_TAG, "读中断配置失败");
        ESP_RETURN_ON_FALSE(actual == config[i][1], ESP_ERR_INVALID_RESPONSE, IRQ_TAG, "中断配置回读不一致");
    }
    uint8_t ignored;
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(0x26, &ignored, 1), IRQ_TAG, "复位高通参考失败");
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(0x31, &ignored, 1), IRQ_TAG, "清除旧中断失败");
    const gpio_config_t gpio_cfg = {
        .pin_bit_mask = 1ULL << SC7_INT_GPIO, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&gpio_cfg), IRQ_TAG, "配置中断输入失败");
    ESP_RETURN_ON_ERROR(board_gpio_isr_ensure(), IRQ_TAG, "安装 GPIO 中断服务失败");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(SC7_INT_GPIO, sc7a20_irq_isr, s_irq_task), IRQ_TAG, "注册中断回调失败");
    ESP_RETURN_ON_ERROR(sc7a20_write_reg(0x30, 0x2A), IRQ_TAG, "开启运动中断失败");
    ESP_RETURN_ON_ERROR(sc7a20_write_reg(0x22, 0x40), IRQ_TAG, "路由运动中断到 INT1 失败");
    uint8_t route = 0, events = 0;
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(0x22, &route, 1), IRQ_TAG, "回读 INT1 路由失败");
    ESP_RETURN_ON_ERROR(sc7a20_read_regs(0x30, &events, 1), IRQ_TAG, "回读运动事件配置失败");
    ESP_RETURN_ON_FALSE(route == 0x40 && events == 0x2A, ESP_ERR_INVALID_RESPONSE, IRQ_TAG, "运动中断路由回读不一致");
    ESP_LOGI(IRQ_TAG, "中断测试就绪：INT1 -> IO%d，高有效；请晃动后停稳，重复两次", SC7_INT_GPIO);
    return ESP_OK;
}

static void sc7a20_irq_observe(bool notified, uint32_t *sequence)
{
    const int before = gpio_get_level(SC7_INT_GPIO);
    // 超时也读状态用于诊断断线，但轮询证据绝不能当作 GPIO ISR 证据。
    uint8_t source = 0;
    esp_err_t err = sc7a20_read_regs(0x31, &source, 1);
    if (err != ESP_OK) {
        ESP_LOGE(IRQ_TAG, "读取并清除中断状态失败：%s", esp_err_to_name(err));
        return;
    }
    if (!notified && !before && !(source & 0x40)) return;
    vTaskDelay(pdMS_TO_TICKS(10));
    const int after = gpio_get_level(SC7_INT_GPIO);
    ESP_LOGI(IRQ_TAG, "事件 #%lu：来源=%s，GPIO=%d，INT1_SRC=0x%02X，触发电平=%d，清除后电平=%d",
             (unsigned long)++*sequence, notified ? "GPIO中断" : "轮询", SC7_INT_GPIO, source, before, after);
    // 持续运动可能立即重触发，不把清除后仍高直接判成硬件故障。
    if (after) ESP_LOGW(IRQ_TAG, "中断尚未恢复低电平，请停稳后再晃动；持续异常需检查引脚");
}

static void sc7a20_test_task(void *arg)
{
    (void)arg;
    uint32_t fail = 0;
    uint32_t sequence = 0;
    s_irq_task = xTaskGetCurrentTaskHandle();
    const bool irq_ready = sc7a20_irq_init() == ESP_OK;
    if (!irq_ready) {
        gpio_intr_disable(SC7_INT_GPIO);
        gpio_isr_handler_remove(SC7_INT_GPIO);
        esp_err_t cleanup = sc7a20_write_reg(0x22, 0);
        ESP_LOGE(IRQ_TAG, "中断测试初始化失败，继续三轴采样；关闭路由结果=%s", esp_err_to_name(cleanup));
    }
    TickType_t last_sample = xTaskGetTickCount() - pdMS_TO_TICKS(SC7A20_TEST_PERIOD_MS);
    while (true) {
        const bool notified = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SC7A20_TEST_PERIOD_MS)) > 0;
        if (irq_ready) sc7a20_irq_observe(notified, &sequence);
        if (xTaskGetTickCount() - last_sample < pdMS_TO_TICKS(SC7A20_TEST_PERIOD_MS)) continue;
        last_sample = xTaskGetTickCount();
        sc7a20_sample_t s;
        esp_err_t err = sc7a20_read(&s);
        if (err == ESP_OK) {
            const float g = sqrtf((float)s.x_mg * s.x_mg + (float)s.y_mg * s.y_mg +
                                  (float)s.z_mg * s.z_mg) / 1000.0f;
            // 静止平放时应接近 X≈0 Y≈0 Z≈±1000 mg，|a|≈1.00 g
            ESP_LOGI(TAG, "X=%6d mg  Y=%6d mg  Z=%6d mg  |a|=%.2f g", s.x_mg, s.y_mg, s.z_mg, g);
            fail = 0;
        } else if (++fail <= 3 || fail % 20 == 0) {
            ESP_LOGE(TAG, "读取失败：%s（连续 %lu 次）", esp_err_to_name(err), (unsigned long)fail);
        }
    }
}

esp_err_t sc7a20_test_start(gpio_num_t sda, gpio_num_t scl)
{
    esp_err_t err = sc7a20_init(sda, scl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SC7A20 初始化失败：%s，测试任务不启动", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(sc7a20_test_task, "sc7a20_test", SC7A20_TEST_TASK_STACK, NULL,
                    SC7A20_TEST_TASK_PRIO, NULL) != pdPASS) {
        ESP_LOGE(TAG, "创建 SC7A20 测试任务失败");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "📊 SC7A20 测试任务已启动，每 %d ms 打印三轴加速度，同时检测 INT1 中断", SC7A20_TEST_PERIOD_MS);
    return ESP_OK;
}
