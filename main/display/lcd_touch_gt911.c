// -*- coding: utf-8 -*-
#include "lcd_touch_gt911.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "touch_recovery.h"

static const char *TAG = "gt911_attach";

#define GT911_I2C_ADDR_PRIMARY 0x5D
#define GT911_I2C_ADDR_BACKUP  0x14
#define GT911_I2C_HZ           400000
#define GT911_I2C_PROBE_MS     50
#define GT911_I2C_TIMEOUT_MS   20

#define GT911_REG_CONFIG_START 0x8047
#define GT911_REG_INFO_START   0x8140
#define GT911_REG_STATUS       0x814E
#define GT911_REG_POINT0       0x814F
#define GT911_MAX_POINTS       10 // GT9271 可报告 10 点；LVGL 指针仍取首个触点。

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;
    uint32_t h_res;
    uint32_t v_res;
    uint32_t tp_x;
    uint32_t tp_y;
    bool mirror_x;
    bool mirror_y;
    int32_t last_x;
    int32_t last_y;
    bool pressed;
    uint32_t err_count;
    lcd_touch_recovery_t recovery;
} gt911_ctx_t;

static gt911_ctx_t s_gt911;

static esp_err_t gt911_reg_read(i2c_master_dev_handle_t dev, uint16_t reg, void *buf, size_t len)
{
    const uint8_t addr[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF)};
    return i2c_master_transmit_receive(dev, addr, sizeof(addr), buf, len, GT911_I2C_TIMEOUT_MS);
}

static esp_err_t gt911_reg_write_u8(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t val)
{
    const uint8_t frame[3] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF), val};
    return i2c_master_transmit(dev, frame, sizeof(frame), GT911_I2C_TIMEOUT_MS);
}

static int32_t gt911_scale_coord(uint16_t raw, uint32_t tp_max, uint32_t disp_max)
{
    if (disp_max <= 1) {
        return 0;
    }
    uint32_t mapped = raw;
    if (tp_max > 0 && tp_max != disp_max) {
        mapped = ((uint32_t)raw * disp_max + (tp_max / 2)) / tp_max;
    }
    if (mapped >= disp_max) {
        mapped = disp_max - 1;
    }
    return (int32_t)mapped;
}

static void gt911_handle_i2c_error(gt911_ctx_t *ctx, const char *action, esp_err_t err)
{
    lcd_touch_recovery_mark_error(&ctx->recovery);
    if (lcd_touch_recovery_expired(&ctx->recovery)) {
        ctx->pressed = false;
    }
    if (++ctx->err_count <= 5) {
        ESP_LOGW(TAG, "⚠️ GT911 %s失败（%lu/5）：%s",
                 action, (unsigned long)ctx->err_count, esp_err_to_name(err));
    }
}

// 轮询状态机：仅在 buffer_status(bit7)==1 时清零 0x814E。
// 规避官方组件 esp_lcd_touch_gt911 在 bit7==0 时仍写 0x814E 覆盖抬手帧导致“假长按”，
// 同时规避 esp_lvgl_port_touch 轮询时对单次 I2C 错误调用 ESP_ERROR_CHECK 触发整机复位。
static void gt911_poll_once(gt911_ctx_t *ctx)
{
    uint8_t status = 0;
    esp_err_t err = gt911_reg_read(ctx->dev, GT911_REG_STATUS, &status, 1);
    if (err != ESP_OK) {
        gt911_handle_i2c_error(ctx, "读取状态寄存器", err);
        return;
    }

    if ((status & 0x80) == 0) {
        ctx->err_count = 0;
        lcd_touch_recovery_mark_valid(&ctx->recovery);
        return;
    }

    const uint8_t count = status & 0x0F;
    if (count == 0) {
        ctx->pressed = false;
        err = gt911_reg_write_u8(ctx->dev, GT911_REG_STATUS, 0);
        if (err != ESP_OK) {
            gt911_handle_i2c_error(ctx, "清零抬手状态", err);
            return;
        }
        ctx->err_count = 0;
        lcd_touch_recovery_mark_valid(&ctx->recovery);
        return;
    }

    if (count > GT911_MAX_POINTS) {
        (void)gt911_reg_write_u8(ctx->dev, GT911_REG_STATUS, 0);
        gt911_handle_i2c_error(ctx, "校验触点数", ESP_ERR_INVALID_RESPONSE);
        return;
    }

    uint8_t pt[8] = {0};
    err = gt911_reg_read(ctx->dev, GT911_REG_POINT0, pt, sizeof(pt));
    if (err != ESP_OK) {
        gt911_handle_i2c_error(ctx, "读取触点坐标", err);
        return;
    }

    err = gt911_reg_write_u8(ctx->dev, GT911_REG_STATUS, 0);
    if (err != ESP_OK) {
        gt911_handle_i2c_error(ctx, "清零坐标状态", err);
        return;
    }

    const uint16_t raw_x = (uint16_t)pt[1] | ((uint16_t)pt[2] << 8);
    const uint16_t raw_y = (uint16_t)pt[3] | ((uint16_t)pt[4] << 8);
    // 先在面板物理坐标中镜像，再交由 LVGL 按显示方向旋转。
    int32_t x = gt911_scale_coord(raw_x, ctx->tp_x, ctx->h_res);
    int32_t y = gt911_scale_coord(raw_y, ctx->tp_y, ctx->v_res);
    if (ctx->mirror_x && ctx->h_res > 0) {
        x = (int32_t)(ctx->h_res - 1) - x;
    }
    if (ctx->mirror_y && ctx->v_res > 0) {
        y = (int32_t)(ctx->v_res - 1) - y;
    }
    ctx->last_x = x;
    ctx->last_y = y;
    ctx->pressed = true;
    ctx->err_count = 0;
    lcd_touch_recovery_mark_valid(&ctx->recovery);
}

static void gt911_indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    gt911_ctx_t *ctx = (gt911_ctx_t *)lv_indev_get_user_data(indev);
    if (!ctx || !ctx->dev) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    gt911_poll_once(ctx);
    data->point.x = ctx->last_x;
    data->point.y = ctx->last_y;
    data->state = ctx->pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void lcd_touch_gt911_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                            uint32_t h_res, uint32_t v_res)
{
    lcd_touch_gt911_attach_ex(disp, pins, h_res, v_res, false, false);
}

void lcd_touch_gt911_attach_ex(lv_display_t *disp, const lcd_touch_pins_t *pins,
                               uint32_t h_res, uint32_t v_res, bool mirror_x, bool mirror_y)
{
    if (!disp || !pins || h_res == 0 || v_res == 0) {
        ESP_LOGW(TAG, "⚠️ GT911 挂载参数无效");
        return;
    }
    if (s_gt911.bus) {
        ESP_LOGW(TAG, "⚠️ GT911 已挂载，忽略重复调用");
        return;
    }

    i2c_master_bus_handle_t bus = NULL;
    i2c_master_dev_handle_t dev = NULL;
    uint8_t dev_addr = GT911_I2C_ADDR_PRIMARY;
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = pins->sda,
        .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &bus);
    if (ret != ESP_OK) {
        goto fail;
    }

    // GPIO26 共享复位时若未固定 INT 电平，GT911 可能锁存 0x5D 或备选 0x14，依次探测兼容两种地址。
    ret = i2c_master_probe(bus, GT911_I2C_ADDR_PRIMARY, GT911_I2C_PROBE_MS);
    if (ret != ESP_OK) {
        if (i2c_master_probe(bus, GT911_I2C_ADDR_BACKUP, GT911_I2C_PROBE_MS) == ESP_OK) {
            dev_addr = GT911_I2C_ADDR_BACKUP;
            ret = ESP_OK;
        } else {
            goto fail;
        }
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = dev_addr,
        .scl_speed_hz = GT911_I2C_HZ,
    };
    ret = i2c_master_bus_add_device(bus, &dev_cfg, &dev);
    if (ret != ESP_OK) {
        goto fail;
    }

    uint8_t info_buf[11] = {0};
    ret = gt911_reg_read(dev, GT911_REG_INFO_START, info_buf, sizeof(info_buf));
    if (ret != ESP_OK) {
        goto fail;
    }

    uint8_t cfg_buf[7] = {0};
    uint16_t cfg_x = 0;
    uint16_t cfg_y = 0;
    if (gt911_reg_read(dev, GT911_REG_CONFIG_START, cfg_buf, sizeof(cfg_buf)) == ESP_OK) {
        cfg_x = (uint16_t)cfg_buf[1] | ((uint16_t)cfg_buf[2] << 8);
        cfg_y = (uint16_t)cfg_buf[3] | ((uint16_t)cfg_buf[4] << 8);
    }
    const uint16_t info_x = (uint16_t)info_buf[6] | ((uint16_t)info_buf[7] << 8);
    const uint16_t info_y = (uint16_t)info_buf[8] | ((uint16_t)info_buf[9] << 8);
    const uint32_t tp_x = info_x ? info_x : (cfg_x ? cfg_x : h_res);
    const uint32_t tp_y = info_y ? info_y : (cfg_y ? cfg_y : v_res);
    char product_id[5] = {0};
    for (size_t i = 0; i < sizeof(product_id) - 1 && info_buf[i] != 0; ++i) {
        product_id[i] = info_buf[i] >= 0x20 && info_buf[i] <= 0x7E ? (char)info_buf[i] : '?';
    }
    ESP_LOGI(TAG, "🔍 GT9xx@0x%02X 原生参数：ID=%s，CFG=%ux%u（SW1=0x%02X, Ver=%u），INFO=%ux%u",
             dev_addr, product_id, cfg_x, cfg_y, cfg_buf[6], cfg_buf[0], info_x, info_y);

    (void)gt911_reg_write_u8(dev, GT911_REG_STATUS, 0);

    s_gt911 = (gt911_ctx_t){
        .bus = bus,
        .dev = dev,
        .h_res = h_res,
        .v_res = v_res,
        .tp_x = tp_x,
        .tp_y = tp_y,
        .mirror_x = mirror_x,
        .mirror_y = mirror_y,
    };

    lv_indev_t *indev = NULL;
    if (lvgl_port_lock(0)) {
        indev = lv_indev_create();
        if (indev) {
            lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_user_data(indev, &s_gt911);
            lv_indev_set_read_cb(indev, gt911_indev_read_cb);
            lv_indev_set_display(indev, disp);
        }
        lvgl_port_unlock();
    }
    if (!indev) {
        s_gt911 = (gt911_ctx_t){0};
        ret = ESP_FAIL;
        goto fail;
    }

    ESP_LOGI(TAG, "✅ GT9xx 已连接到 LVGL（ID=%s，轮询容错模式，地址=0x%02X，I2C=%u kHz，超时=%dms，镜像=X:%d/Y:%d），分辨率=%lux%lu",
             product_id, dev_addr, GT911_I2C_HZ / 1000U, GT911_I2C_TIMEOUT_MS,
             mirror_x, mirror_y, (unsigned long)h_res, (unsigned long)v_res);
    return;

fail:
    ESP_LOGW(TAG, "⚠️ GT911 挂载失败，SDA=%d/SCL=%d/INT=%d，原因=%s",
             pins->sda, pins->scl, pins->irq, esp_err_to_name(ret));
    if (dev) {
        i2c_master_bus_rm_device(dev);
    }
    if (bus) {
        i2c_del_master_bus(bus);
    }
}
