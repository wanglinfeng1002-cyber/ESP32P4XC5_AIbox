// -*- coding: utf-8 -*-
// SC7A20 三轴加速度计驱动 + 串口打印测试任务。
// 寄存器布局与 LIS3DH 一致：多字节连续读需要把子地址最高位置 1（0x80）开启自增。
#include "sc7a20.h"

#include <math.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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


static void sc7a20_test_task(void *arg)
{
    (void)arg;
    uint32_t fail = 0;
    while (true) {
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
        vTaskDelay(pdMS_TO_TICKS(SC7A20_TEST_PERIOD_MS));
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
    ESP_LOGI(TAG, "🧭 SC7A20 测试任务已启动，每 %d ms 打印一次三轴加速度", SC7A20_TEST_PERIOD_MS);
    return ESP_OK;
}
