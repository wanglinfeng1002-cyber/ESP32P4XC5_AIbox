// -*- coding: utf-8 -*-
#include "pmu_axp2101.h"

#include "config.h"

#include "REG/AXP2101Constants.h"
#include "XPowersLib.h"
#include "XPowersParams.hpp"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <math.h>
#include <string.h>

#define TAG "PmuAxp2101"
#define PMU_I2C_TIMEOUT_MS 100
#define PMU_MONITOR_INTERVAL_MS 30000

static i2c_master_dev_handle_t s_dev = nullptr;
static XPowersAXP2101* s_pmu = nullptr;
static bool s_ready = false;
static TaskHandle_t s_monitor_task = nullptr;

static int pmu_component_read(uint8_t dev_addr, uint8_t reg_addr, uint8_t* data, uint8_t len)
{
    (void)dev_addr;
    if (s_dev == nullptr || data == nullptr || len == 0) {
        return -1;
    }

    esp_err_t ret = i2c_master_transmit_receive(s_dev, &reg_addr, 1, data, len, PMU_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 寄存器读取失败：reg=0x%02X len=%u err=%s",
                 reg_addr, len, esp_err_to_name(ret));
        return -1;
    }

    return 0;
}

static int pmu_component_write(uint8_t dev_addr, uint8_t reg_addr, uint8_t* data, uint8_t len)
{
    (void)dev_addr;
    if (s_dev == nullptr || data == nullptr || len == 0) {
        return -1;
    }

    uint8_t buffer[17] = {0};
    if (len + 1 > sizeof(buffer)) {
        ESP_LOGE(TAG, "AXP2101 寄存器写入失败：动作=检查写入长度，原因=长度过大 reg=0x%02X len=%u",
                 reg_addr, len);
        return -1;
    }

    buffer[0] = reg_addr;
    memcpy(&buffer[1], data, len);

    esp_err_t ret = i2c_master_transmit(s_dev, buffer, len + 1, PMU_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 寄存器写入失败：reg=0x%02X len=%u err=%s",
                 reg_addr, len, esp_err_to_name(ret));
        return -1;
    }

    return 0;
}

static esp_err_t pmu_expect(bool ok, const char* step)
{
    if (!ok) {
        ESP_LOGE(TAG, "AXP2101 组件调用失败：动作=%s，原因=组件返回失败", step);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t pmu_write_reg_checked(uint8_t reg, uint8_t value, const char* step)
{
    if (s_pmu == nullptr || s_pmu->writeRegister(reg, value) != 0) {
        ESP_LOGE(TAG, "AXP2101 寄存器写入失败：动作=%s，原因=writeRegister返回失败 reg=0x%02X value=0x%02X",
                 step, reg, value);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static float pmu_raw_ts_to_celsius(uint16_t raw)
{
    // AXP2101 TS ADC 分辨率为 0.5mV/LSB；按常见 10K B3950 NTC 做保守换算。
    const float voltage_mv = raw * 0.5f;
    const float r_ntc = voltage_mv / 0.04f;

    if (r_ntc < 100.0f || r_ntc > 500000.0f) {
        return -999.0f;
    }

    const float ln_r = logf(r_ntc / 10000.0f);
    const float inv_t = (1.0f / 298.15f) + (1.0f / 3950.0f) * ln_r;
    return (1.0f / inv_t) - 273.15f;
}

static float pmu_validate_batt_temperature(float temp_c)
{
    if (temp_c < -20.0f || temp_c > 80.0f) {
        return -999.0f;
    }
    return temp_c;
}

static esp_err_t pmu_configure_irq_gpio(void)
{
    if (PMU_IRQ_PIN == GPIO_NUM_NC) {
        ESP_LOGI(TAG, "AXP2101 IRQ 引脚未配置，跳过 GPIO 初始化");
        return ESP_OK;
    }

    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = 1ULL << PMU_IRQ_PIN;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&io_conf), TAG, "AXP2101 IRQ GPIO 配置失败");

    ESP_LOGI(TAG, "AXP2101 IRQ 已配置为输入上拉：GPIO%d", PMU_IRQ_PIN);
    return ESP_OK;
}

static esp_err_t pmu_configure_ldo(void)
{
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->setALDO2Voltage(PMU_ALDO2_MV), "设置 ALDO2 电压"),
                        TAG, "AXP2101 ALDO2 电压配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableALDO2(), "使能 ALDO2"),
                        TAG, "AXP2101 ALDO2 使能失败");

    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->setALDO3Voltage(PMU_ALDO3_MV), "设置 ALDO3 电压"),
                        TAG, "AXP2101 ALDO3 电压配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableALDO3(), "使能 ALDO3"),
                        TAG, "AXP2101 ALDO3 使能失败");

    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->setALDO4Voltage(PMU_ALDO4_MV), "设置 ALDO4 电压"),
                        TAG, "AXP2101 ALDO4 电压配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableALDO4(), "使能 ALDO4"),
                        TAG, "AXP2101 ALDO4 使能失败");

    ESP_LOGI(TAG, "AXP2101 LDO 配置完成：ALDO2=%umV ALDO3=%umV ALDO4=%umV",
             s_pmu->getALDO2Voltage(), s_pmu->getALDO3Voltage(), s_pmu->getALDO4Voltage());
    return ESP_OK;
}

static esp_err_t pmu_configure_adc(void)
{
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableBattVoltageMeasure(), "启用电池电压 ADC"),
                        TAG, "AXP2101 ADC 配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableVbusVoltageMeasure(), "启用 VBUS 电压 ADC"),
                        TAG, "AXP2101 ADC 配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableSystemVoltageMeasure(), "启用系统电压 ADC"),
                        TAG, "AXP2101 ADC 配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableTemperatureMeasure(), "启用芯片温度 ADC"),
                        TAG, "AXP2101 ADC 配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableTSPinMeasure(), "启用 TS 引脚 ADC"),
                        TAG, "AXP2101 ADC 配置失败");
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->enableBattDetection(), "启用电池检测"),
                        TAG, "AXP2101 电池检测配置失败");

    int ts_ctrl = s_pmu->readRegister(XPOWERS_AXP2101_TS_PIN_CTRL);
    if (ts_ctrl < 0) {
        ESP_LOGE(TAG, "AXP2101 ADC 配置失败：动作=读取TS引脚配置，原因=寄存器读取失败");
        return ESP_FAIL;
    }

    ts_ctrl |= 0x01;
    ts_ctrl &= ~0x30;
    ts_ctrl |= 0x20;
    ESP_RETURN_ON_ERROR(pmu_write_reg_checked(XPOWERS_AXP2101_TS_PIN_CTRL,
                                              static_cast<uint8_t>(ts_ctrl),
                                              "配置 TS 电流源 40uA"),
                        TAG, "AXP2101 TS 引脚配置失败");

    ESP_LOGI(TAG, "AXP2101 ADC 与电池检测配置完成");
    return ESP_OK;
}

static esp_err_t pmu_configure_irq(void)
{
    s_pmu->clearIrqStatus();
    ESP_RETURN_ON_ERROR(pmu_expect(s_pmu->disableIRQ(XPOWERS_AXP2101_ALL_IRQ), "禁用 PMU 中断"),
                        TAG, "AXP2101 中断配置失败");
    ESP_LOGI(TAG, "AXP2101 中断状态已清除，芯片中断源已禁用");
    return ESP_OK;
}

static void pmu_log_power_snapshot(const char* prefix, esp_log_level_t level)
{
    const int percent = pmu_axp2101_get_battery_percent();
    const uint16_t vbat = pmu_axp2101_get_battery_voltage_mv();
    const uint16_t vbus = pmu_axp2101_get_vbus_voltage_mv();
    const bool charging = pmu_axp2101_is_charging();
    const float batt_temp = pmu_axp2101_get_battery_temperature_c();
    const float die_temp = pmu_axp2101_get_die_temperature_c();
    const int irq_level = (PMU_IRQ_PIN == GPIO_NUM_NC) ? -1 : gpio_get_level(PMU_IRQ_PIN);

    ESP_LOG_LEVEL(level, TAG,
                  "%s：电量=%d%% 电池=%umV VBUS=%umV 状态=%s 电池温度=%.1fC 芯片温度=%.1fC IRQ=%d",
                  prefix, percent, vbat, vbus, charging ? "充电中" : "未充电",
                  batt_temp, die_temp, irq_level);
}

static void pmu_axp2101_monitor_task(void* arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(PMU_MONITOR_INTERVAL_MS));
        if (pmu_axp2101_is_ready()) {
            pmu_log_power_snapshot("AXP2101 周期电源状态", ESP_LOG_DEBUG);
        }
    }
}

extern "C" esp_err_t pmu_axp2101_init(i2c_master_bus_handle_t i2c_bus)
{
    if (i2c_bus == nullptr) {
        ESP_LOGE(TAG, "AXP2101 初始化失败：原因=I2C总线为空");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ready) {
        ESP_LOGI(TAG, "AXP2101 已初始化，跳过重复初始化");
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(pmu_configure_irq_gpio(), TAG, "AXP2101 IRQ GPIO 初始化失败");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PMU_I2C_ADDR,
        .scl_speed_hz = PMU_I2C_FREQ_HZ,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = false,
        },
    };

    esp_err_t ret = i2c_master_bus_add_device(i2c_bus, &dev_cfg, &s_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AXP2101 I2C 设备挂载失败：动作=添加I2C设备 addr=0x%02X，原因=%s",
                 PMU_I2C_ADDR, esp_err_to_name(ret));
        return ret;
    }

    vTaskDelay(pdMS_TO_TICKS(50));

    if (s_pmu == nullptr) {
        s_pmu = new XPowersAXP2101(PMU_I2C_ADDR, pmu_component_read, pmu_component_write);
    }
    if (s_pmu == nullptr || !s_pmu->init()) {
        ESP_LOGE(TAG, "AXP2101 初始化失败：动作=XPowersLib初始化，原因=芯片未响应");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "AXP2101 芯片 ID：0x%02X", s_pmu->getChipID());
    ESP_RETURN_ON_ERROR(pmu_configure_ldo(), TAG, "AXP2101 LDO 初始化失败");
    ESP_RETURN_ON_ERROR(pmu_configure_adc(), TAG, "AXP2101 检测功能初始化失败");
    ESP_RETURN_ON_ERROR(pmu_configure_irq(), TAG, "AXP2101 中断初始化失败");

    s_ready = true;
    ESP_LOGI(TAG, "AXP2101 初始化完成：检测模式，充电参数保持芯片默认值");
    pmu_log_power_snapshot("AXP2101 初始电源状态", ESP_LOG_INFO);

    if (s_monitor_task == nullptr) {
        BaseType_t task_ok = xTaskCreate(pmu_axp2101_monitor_task, "pmu_mon", 3072, nullptr, 5, &s_monitor_task);
        if (task_ok == pdPASS) {
            ESP_LOGI(TAG, "AXP2101 电源状态监控已启动：周期=%d ms", PMU_MONITOR_INTERVAL_MS);
        } else {
            s_monitor_task = nullptr;
            ESP_LOGW(TAG, "AXP2101 电源状态监控启动失败：动作=创建监控任务，原因=任务创建失败");
        }
    }
    return ESP_OK;
}

extern "C" bool pmu_axp2101_is_ready(void)
{
    return s_ready && s_pmu != nullptr;
}

extern "C" int pmu_axp2101_get_battery_percent(void)
{
    if (!pmu_axp2101_is_ready()) {
        return -1;
    }

    const int percent = s_pmu->getBatteryPercent();
    if (percent < 0 || percent > 100) {
        return -1;
    }
    return percent;
}

extern "C" bool pmu_axp2101_is_charging(void)
{
    if (!pmu_axp2101_is_ready()) {
        return false;
    }
    return s_pmu->isCharging();
}

extern "C" uint16_t pmu_axp2101_get_battery_voltage_mv(void)
{
    if (!pmu_axp2101_is_ready()) {
        return 0;
    }
    return s_pmu->getBattVoltage();
}

extern "C" uint16_t pmu_axp2101_get_vbus_voltage_mv(void)
{
    if (!pmu_axp2101_is_ready()) {
        return 0;
    }
    return s_pmu->getVbusVoltage();
}

extern "C" float pmu_axp2101_get_battery_temperature_c(void)
{
    if (!pmu_axp2101_is_ready()) {
        return -999.0f;
    }

    const uint16_t raw = s_pmu->getTsTemperature();
    if (raw == 0) {
        return -999.0f;
    }
    return pmu_validate_batt_temperature(pmu_raw_ts_to_celsius(raw));
}

extern "C" float pmu_axp2101_get_die_temperature_c(void)
{
    if (!pmu_axp2101_is_ready()) {
        return -999.0f;
    }
    return s_pmu->getTemperature();
}

extern "C" esp_err_t pmu_axp2101_shutdown(void)
{
    if (!pmu_axp2101_is_ready()) {
        ESP_LOGE(TAG, "AXP2101 软件关机失败：原因=PMU未就绪");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGW(TAG, "正在触发 AXP2101 软件关机");
    s_pmu->shutdown();
    return ESP_OK;
}
