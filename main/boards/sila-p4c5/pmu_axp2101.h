// -*- coding: utf-8 -*-
#ifndef _SILA_P4C5_PMU_AXP2101_H_
#define _SILA_P4C5_PMU_AXP2101_H_

#include "esp_err.h"
#include <driver/i2c_master.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t pmu_axp2101_init(i2c_master_bus_handle_t i2c_bus);
bool pmu_axp2101_is_ready(void);

int pmu_axp2101_get_battery_percent(void);
bool pmu_axp2101_is_charging(void);
uint16_t pmu_axp2101_get_battery_voltage_mv(void);
uint16_t pmu_axp2101_get_vbus_voltage_mv(void);
float pmu_axp2101_get_battery_temperature_c(void);
float pmu_axp2101_get_die_temperature_c(void);
esp_err_t pmu_axp2101_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif // _SILA_P4C5_PMU_AXP2101_H_
