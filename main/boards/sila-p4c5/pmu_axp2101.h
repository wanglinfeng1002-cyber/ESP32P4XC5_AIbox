/**
 * @file pmu_axp2101.h
 * @brief ⚡ AXP2101 PMU C 接口，内部使用 XPowersLib
 */

#ifndef _PMU_AXP2101_H_
#define _PMU_AXP2101_H_

#include "esp_err.h"
#include <driver/i2c_master.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief ⚡ 挂载 AXP2101 并开启摄像头电源（ALDO2=1.8V，ALDO3/ALDO4=2.8V）
 * @param i2c_bus I2C 总线句柄
 * @return ESP_OK 成功
 */
esp_err_t axp2101_init(i2c_master_bus_handle_t i2c_bus);

/**
 * @brief ⚡ 认出摄像头型号后把 ALDO3/ALDO4 调到该型号的标称电压
 *
 * axp2101_init() 只会给探测用的安全欠压，必须在 SCCB 认板之后调用本函数，
 * 否则摄像头一直工作在欠压状态。
 *
 * @param aldo3_mv ALDO3(C1V5 网络) 目标电压，单位 mV，须为 100 的整数倍
 * @param aldo4_mv ALDO4(C3V3 网络) 目标电压，单位 mV，须为 100 的整数倍
 * @return ESP_OK 成功
 */
esp_err_t axp2101_set_camera_rails(uint16_t aldo3_mv, uint16_t aldo4_mv);

/**
 * @brief ⚡ 获取电池电量百分比
 * @return 0~100, 负数表示错误
 */
int pmu_get_battery_percent(void);

/**
 * @brief 🔌 是否正在充电
 */
bool pmu_is_charging(void);

/**
 * @brief ⚡ 获取电池电压 (mV)
 */
uint16_t pmu_get_batt_voltage(void);

/**
 * @brief ⚡ 获取 VBUS 电压 (mV)
 */
uint16_t pmu_get_vbus_voltage(void);

/**
 * @brief 📊 获取电池温度 (°C, 通过 TS/NTC)
 */
float pmu_get_batt_temperature(void);

/**
 * @brief 📊 获取 PMU 芯片内部温度 (°C)
 */
float pmu_get_die_temperature(void);

#ifdef __cplusplus
}
#endif

#endif /* _PMU_AXP2101_H_ */
