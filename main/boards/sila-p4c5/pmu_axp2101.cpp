/**
 * @file pmu_axp2101.cpp
 * @brief AXP2101 PMU 组件封装，基于 XPowersLib
 *
 * 保留原有 C 接口，为 SC2336 摄像头开启 ALDO2/3/4 三路电源，并读取芯片与电池状态。
 * 充电、DCDC、ADC、燃料计和中断配置保持芯片当前状态。
 */

#include "pmu_axp2101.h"

#include <math.h>
#include <string.h>

#include "REG/AXP2101Constants.h"
#include "XPowersLib.h"
#include "config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "PMU"
#define PMU_I2C_ADDR 0x34
#define PMU_I2C_TIMEOUT_MS 100

static i2c_master_dev_handle_t s_dev = NULL;
static bool s_ready = false;
static XPowersAXP2101 *s_pmu = nullptr;

static int pmu_component_read(uint8_t dev_addr, uint8_t reg_addr, uint8_t *data, uint8_t len)
{
    if (s_dev == NULL || data == NULL || len == 0) {
        return -1;
    }

    esp_err_t ret = i2c_master_transmit_receive(s_dev, &reg_addr, 1, data, len, PMU_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ PMU 寄存器读取失败 addr=0x%02X reg=0x%02X len=%u err=%s",
                 dev_addr, reg_addr, len, esp_err_to_name(ret));
        return -1;
    }

    return 0;
}

static int pmu_component_write(uint8_t dev_addr, uint8_t reg_addr, uint8_t *data, uint8_t len)
{
    if (s_dev == NULL || data == NULL || len == 0) {
        return -1;
    }

    uint8_t buffer[17] = {0};
    if (len + 1 > sizeof(buffer)) {
        ESP_LOGE(TAG, "❌ PMU 寄存器写入长度过大 addr=0x%02X reg=0x%02X len=%u",
                 dev_addr, reg_addr, len);
        return -1;
    }

    buffer[0] = reg_addr;
    memcpy(&buffer[1], data, len);
    esp_err_t ret = i2c_master_transmit(s_dev, buffer, len + 1, PMU_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ PMU 寄存器写入失败 addr=0x%02X reg=0x%02X len=%u err=%s",
                 dev_addr, reg_addr, len, esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

static esp_err_t pmu_expect(bool ok, const char *step)
{
    if (!ok) {
        ESP_LOGE(TAG, "❌ AXP2101 LDO 配置失败：动作=%s", step);
        return ESP_FAIL;
    }
    return ESP_OK;
}

// 初始上电只给探测用的安全电压，认出摄像头型号后再由
// axp2101_set_camera_rails() 调到标称值。见 config.h 的顺序说明。
static esp_err_t pmu_configure_ldo(void)
{
    // 先设电压再使能，避免上电瞬间输出到上一次残留的电压值。
    if (pmu_expect(s_pmu->setALDO2Voltage(PMU_ALDO2_MV), "设置ALDO2电压") != ESP_OK ||
        pmu_expect(s_pmu->setALDO3Voltage(PMU_CAM_PROBE_ALDO3_MV), "设置ALDO3探测电压") != ESP_OK ||
        pmu_expect(s_pmu->setALDO4Voltage(PMU_CAM_PROBE_ALDO4_MV), "设置ALDO4探测电压") != ESP_OK ||
        pmu_expect(s_pmu->enableALDO2(), "使能ALDO2") != ESP_OK ||
        pmu_expect(s_pmu->enableALDO3(), "使能ALDO3") != ESP_OK ||
        pmu_expect(s_pmu->enableALDO4(), "使能ALDO4") != ESP_OK) {
        return ESP_FAIL;
    }

    // 摄像头上电后需要一段稳定时间，之后 sensor 才会应答 SCCB 探测。
    vTaskDelay(pdMS_TO_TICKS(PMU_CAM_POWER_SETTLE_MS));

    ESP_LOGI(TAG, "⚡ AXP2101 摄像头探测电压已就绪：ALDO2=%umV ALDO3=%umV ALDO4=%umV（安全欠压，待认板后调整）",
             s_pmu->getALDO2Voltage(),
             s_pmu->getALDO3Voltage(),
             s_pmu->getALDO4Voltage());
    return ESP_OK;
}

extern "C" esp_err_t axp2101_set_camera_rails(uint16_t aldo3_mv, uint16_t aldo4_mv)
{
    if (!s_ready || s_pmu == nullptr) {
        ESP_LOGE(TAG, "❌ AXP2101 未就绪，无法调整摄像头电源");
        return ESP_ERR_INVALID_STATE;
    }

    if (pmu_expect(s_pmu->setALDO3Voltage(aldo3_mv), "调整ALDO3电压") != ESP_OK ||
        pmu_expect(s_pmu->setALDO4Voltage(aldo4_mv), "调整ALDO4电压") != ESP_OK) {
        return ESP_FAIL;
    }

    vTaskDelay(pdMS_TO_TICKS(PMU_CAM_POWER_SETTLE_MS));

    ESP_LOGI(TAG, "⚡ 摄像头电源已切到标称值：ALDO3=%umV ALDO4=%umV",
             s_pmu->getALDO3Voltage(), s_pmu->getALDO4Voltage());
    return ESP_OK;
}

static float pmu_raw_ts_to_celsius(uint16_t raw)
{
    // AXP2101 TS ADC 分辨率为 0.5mV/LSB，当前板级热敏为 10K B3950。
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
    // 先做保守保护，异常值不向上层透出。
    if (temp_c < 0.0f || temp_c > 60.0f) {
        return -999.0f;
    }
    return temp_c;
}

static void pmu_dump_status(void)
{
    ESP_LOGI(TAG, "📊 ===== AXP2101 电源状态摘要 =====");
    ESP_LOGI(TAG, "📊 DCDC1=%s %umV | DCDC3=%s %umV",
             s_pmu->isEnableDC1() ? "开" : "关", s_pmu->getDC1Voltage(),
             s_pmu->isEnableDC3() ? "开" : "关", s_pmu->getDC3Voltage());
    ESP_LOGI(TAG, "📊 ALDO2=%s %umV | ALDO3=%s %umV | ALDO4=%s %umV",
             s_pmu->isEnableALDO2() ? "开" : "关", s_pmu->getALDO2Voltage(),
             s_pmu->isEnableALDO3() ? "开" : "关", s_pmu->getALDO3Voltage(),
             s_pmu->isEnableALDO4() ? "开" : "关", s_pmu->getALDO4Voltage());
    ESP_LOGI(TAG, "📊 低电量告警=%u%% | 关机阈值=%u%%",
             s_pmu->getLowBatWarnThreshold(), s_pmu->getLowBatShutdownThreshold());
    ESP_LOGI(TAG, "📊 ========================");
}

static void pmu_monitor_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "⏰ PMU 监控任务启动，每 10 秒刷新一次");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));

        const int percent = pmu_get_battery_percent();
        const uint16_t vbat = pmu_get_batt_voltage();
        const uint16_t vbus = pmu_get_vbus_voltage();
        const bool charging = pmu_is_charging();
        const float batt_temp = pmu_get_batt_temperature();
        const float die_temp = pmu_get_die_temperature();

        ESP_LOGI(TAG, "⚡ 电量: %d%% | 电池: %umV | VBUS: %umV | %s",
                 percent, vbat, vbus, charging ? "🔌 充电中" : "⚡ 放电中");
        ESP_LOGI(TAG, "📊 电池温度: %.1f°C | 芯片温度: %.1f°C", batt_temp, die_temp);
    }
}

extern "C" esp_err_t axp2101_init(i2c_master_bus_handle_t i2c_bus)
{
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
        ESP_LOGE(TAG, "❌ I2C 设备添加失败: %s", esp_err_to_name(ret));
        return ret;
    }

    vTaskDelay(pdMS_TO_TICKS(50));

    if (s_pmu == nullptr) {
        s_pmu = new XPowersAXP2101(PMU_I2C_ADDR, pmu_component_read, pmu_component_write);
    }
    if (s_pmu == nullptr) {
        ESP_LOGE(TAG, "❌ AXP2101 对象创建失败");
        return ESP_FAIL;
    }

    // XPowersLib::init() 会额外关闭 TS 测量；这里只读芯片 ID，再单独配置板级 LDO。
    const uint8_t chip_id = s_pmu->getChipID();
    if (chip_id != XPOWERS_AXP2101_CHIP_ID && chip_id != XPOWERS_AXP2101_CHIP_ID_2) {
        ESP_LOGE(TAG, "❌ AXP2101 芯片识别失败，读取ID=0x%02X", chip_id);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "🔧 AXP2101 芯片 ID: 0x%02X", chip_id);

    if (pmu_configure_ldo() != ESP_OK) {
        return ESP_FAIL;
    }

    s_ready = true;
    ESP_LOGI(TAG, "✅ AXP2101 初始化完成：ALDO2/3/4 已按摄像头需求开启，其余功能保持默认");
    pmu_dump_status();

    BaseType_t task_ok = xTaskCreate(pmu_monitor_task, "pmu_mon", 3072, NULL, 5, NULL);
    if (task_ok != pdPASS) {
        ESP_LOGE(TAG, "❌ PMU 监控任务创建失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

extern "C" int pmu_get_battery_percent(void)
{
    if (!s_ready || s_pmu == nullptr) {
        return -1;
    }
    const int percent = s_pmu->getBatteryPercent();
    if (percent < 0 || percent > 100) {
        return -1;
    }
    return percent;
}

extern "C" bool pmu_is_charging(void)
{
    if (!s_ready || s_pmu == nullptr) {
        return false;
    }
    return s_pmu->isCharging();
}

extern "C" uint16_t pmu_get_batt_voltage(void)
{
    if (!s_ready || s_pmu == nullptr) {
        return 0;
    }
    return s_pmu->getBattVoltage();
}

extern "C" uint16_t pmu_get_vbus_voltage(void)
{
    if (!s_ready || s_pmu == nullptr) {
        return 0;
    }
    return s_pmu->getVbusVoltage();
}

extern "C" float pmu_get_batt_temperature(void)
{
    if (!s_ready || s_pmu == nullptr) {
        return -999.0f;
    }

    const uint16_t raw = s_pmu->getTsTemperature();
    if (raw == 0) {
        return -999.0f;
    }

    return pmu_validate_batt_temperature(pmu_raw_ts_to_celsius(raw));
}

extern "C" float pmu_get_die_temperature(void)
{
    if (!s_ready || s_pmu == nullptr) {
        return -999.0f;
    }
    return s_pmu->getTemperature();
}
