// -*- coding: utf-8 -*-
/**
 * @file esp_lcd_touch_gx610.h
 * @brief GX610 模组内置 Techwin TW31xx 触摸控制器接口
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/i2c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GX610_TOUCH_I2C_ADDR         0x0C
#define GX610_TOUCH_I2C_ADDR_ALT     0x14
/*
 * TW31xx 支持 400 kHz。每个触摸事件要跑「16 字节事件头 + 18 字节载荷 + DONE 写」，
 * 100 kHz 下单帧就要约 4.5 ms，是拖动手感发滞的主要来源；400 kHz 可压到 ~1.2 ms。
 * 若 FPC 过长导致 CRC 失败率升高，把这里改回 100000 即可。
 */
#define GX610_TOUCH_I2C_FREQ_HZ      400000

#define GX610_TOUCH_MAX_POINTS       10
#define GX610_TOUCH_BUF_SIZE         64

#define GX610_TOUCH_H_RES            140
#define GX610_TOUCH_V_RES            1920

typedef enum {
    GX610_TOUCH_EVT_DOWN = 0,
    GX610_TOUCH_EVT_UP = 1,
    GX610_TOUCH_EVT_CONTACT = 2,
} gx610_touch_event_t;

typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t id;
    uint8_t event;
    uint8_t weight;
    uint8_t area;
} gx610_touch_point_t;

typedef struct {
    uint8_t point_num;
    uint8_t gesture_id;
    gx610_touch_point_t points[GX610_TOUCH_MAX_POINTS];
} gx610_touch_data_t;

typedef struct {
    gpio_num_t i2c_sda;
    gpio_num_t i2c_scl;
    gpio_num_t rst_gpio;
    gpio_num_t int_gpio;
    i2c_port_num_t i2c_port;
    uint32_t i2c_freq_hz;
    uint16_t x_max;
    uint16_t y_max;
    struct {
        uint8_t swap_xy: 1;
        uint8_t mirror_x: 1;
        uint8_t mirror_y: 1;
        /* RST 与 LCD 共用时，触摸驱动不得再次配置、拉低或释放该 GPIO。 */
        uint8_t shared_reset: 1;
    } flags;
} gx610_touch_config_t;

typedef struct gx610_touch_dev *gx610_touch_handle_t;
/* 回调在 GPIO ISR 中执行，只能调用 ISR-safe API，禁止直接调用 LVGL 或阻塞函数。 */
typedef void (*gx610_touch_cb_t)(gx610_touch_handle_t handle, void *user_data);
/*
 * 完整多点数据回调：每个触摸帧调用一次（point_num=0 表示全部抬起）。
 * 在驱动实时事件任务上下文执行（非 ISR），可用队列/互斥量，但阻塞会推迟
 * 下一帧触摸事件的读取，不要做耗时操作。
 */
typedef void (*gx610_touch_data_cb_t)(const gx610_touch_data_t *data, void *user_data);

esp_err_t gx610_touch_new(const gx610_touch_config_t *config,
                          gx610_touch_handle_t *handle);
esp_err_t gx610_touch_del(gx610_touch_handle_t handle);
esp_err_t gx610_touch_reset(gx610_touch_handle_t handle);
esp_err_t gx610_touch_read(gx610_touch_handle_t handle, gx610_touch_data_t *data);
esp_err_t gx610_touch_get_chip_id(gx610_touch_handle_t handle, uint16_t *chip_id);
esp_err_t gx610_touch_register_cb(gx610_touch_handle_t handle,
                                  gx610_touch_cb_t callback, void *user_data);
esp_err_t gx610_touch_register_data_cb(gx610_touch_handle_t handle,
                                       gx610_touch_data_cb_t callback,
                                       void *user_data);
/* 逐帧逐点打印 Length/ScrNum/每点 ID·X·Y·Stat（纯驱动多点验证用，日志量大） */
esp_err_t gx610_touch_set_verbose(gx610_touch_handle_t handle, bool enable);
/* 自上电以来同帧解析到的最大触点数 */
uint8_t gx610_touch_get_max_points_seen(gx610_touch_handle_t handle);
esp_err_t gx610_touch_set_swap_xy(gx610_touch_handle_t handle,
                                  bool swap_xy, bool mirror_x, bool mirror_y);
bool gx610_touch_is_pressed(gx610_touch_handle_t handle);

#ifdef __cplusplus
}
#endif
