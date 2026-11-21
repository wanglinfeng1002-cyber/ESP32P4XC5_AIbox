# -*- coding: utf-8 -*-
"""离线核对 GX076F 厂家参数、HX8279 时序/双芯约束，并对命令发送与 GT911 轮询状态机注入故障。"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import uuid


def without_includes(path: Path) -> str:
    return '\n'.join(
        line for line in path.read_text(encoding='utf-8').splitlines()
        if not line.lstrip().startswith(('#include', '#pragma once'))
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=shutil.which('gcc'), help='主机 GCC/Clang 路径')
    parser.add_argument('--vendor-params', type=Path, help='厂家原始 1200x1200 otp(1).txt')
    args = parser.parse_args()
    if not args.cc:
        parser.error('请通过 --cc 指定主机 GCC/Clang')
    root = Path(__file__).resolve().parents[1]
    source = (root/'main/display/panels/hx8279_7_6in_lcd.c').read_text(encoding='utf-8')
    table = re.search(r'static const hx8279_init_cmd_t lcd_init_cmds\[\] = \{(.*?)\n};', source, re.S)
    commands = [(int(cmd, 16), int(value, 16)) for cmd, value in
                re.findall(r'\{(0x[0-9A-F]+), (0x[0-9A-F]+)\}', table[1])]
    assert len(commands) == 93
    if args.vendor_params:
        vendor = args.vendor_params.read_text(encoding='utf-8-sig')
        rows = re.findall(r'code BYTE dcs(\d+)\[\] = \{(.*?)\};', vendor)
        expected = []
        for i, (number, raw) in enumerate(rows):
            packet = [int(value.strip(), 16) for value in raw.split(',')]
            assert int(number) == i and len(packet) == 3 and packet[0] == 0x15
            expected.append(tuple(packet[1:]))
        assert commands == expected, '厂家参数发生丢失、重排或数值变化'
        print('通过：93 条参数与厂家原文件逐字节一致')

    definitions = dict(re.findall(r'^#define (HX8279_\w+)\s+(\d+)', source, re.M))
    hsa, hbp, hfp, vsa, vbp, vfp = [
        int(definitions[name]) for name in
        ['HX8279_HSA', 'HX8279_HBP', 'HX8279_HFP', 'HX8279_VSA', 'HX8279_VBP', 'HX8279_VFP']
    ]
    assert [hsa, hbp, hfp, vsa, vbp, vfp] == [44, 148, 88, 10, 434, 36]
    assert 1200 + hsa + hbp + hfp == 1480 and 1200 + vsa + vbp + vfp == 1680
    # 核对 Page 3 GOA 12 相位与 CKV_DUMMY=2 的硬件场消隐约束：VFP > 2 * 12 = 24，且 VSA+VBP > STV_LEAD(7)
    assert vfp > 2 * 12 and vsa + vbp > 7
    pixel_mhz = int(definitions['HX8279_DPI_CLK_MHZ'])
    lane_mbps = int(definitions['HX8279_LANE_MBPS'])
    assert pixel_mhz == 80 and lane_mbps == 1000 and pixel_mhz*24/2 < lane_mbps
    assert 1200*1200*3 % 128 == 0
    assert '.disable_lp = true' in source and '.disable_frame_ack = true' in source
    assert 'mipi_dsi_host_ll_enable_cmd_ack(s_dsi_hal->host, false)' in source
    assert 'mipi_dsi_host_ll_enable_bta(s_dsi_hal->host, false)' in source
    assert 'mipi_dsi_host_ll_enable_tx_eotp(s_dsi_hal->host, false, false)' in source
    assert 'vTaskDelay(pdMS_TO_TICKS(250))' in source

    start = source.index('typedef struct {\n    uint8_t cmd;')
    end = source.index('static void hx8279_log_dsi_errors(')
    implementation = source[start:end]
    gt911_impl = (
        without_includes(root/'main/display/touch_recovery.h')
        + '\n#define TAG gt911_test_tag\n'
        + without_includes(root/'main/display/lcd_touch_gt911.c')
        + '\n#undef TAG\n'
    )
    harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
typedef void *esp_lcd_panel_io_handle_t;
typedef uint32_t TickType_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE -2
#define ESP_ERR_TIMEOUT -3
#define ESP_ERR_INVALID_RESPONSE -4
#define MIPI_DSI_DT_GENERIC_SHORT_WRITE_2 0x23
#define LCD_CMD_SLPOUT 0x11
#define LCD_CMD_DISPON 0x29
#define pdMS_TO_TICKS(ms) ((uint32_t)(ms))
#define ESP_RETURN_ON_ERROR(call,tag,...) do { int result=(call); if (result) return result; } while(0)
#define ESP_RETURN_ON_FALSE(condition,error,tag,...) do { if (!(condition)) return error; } while(0)
static unsigned warn_logs, error_logs;
static void mock_log(unsigned *counter, const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
    if (counter) ++(*counter);
}
#define ESP_LOGI(t, ...) mock_log(NULL, t, __VA_ARGS__)
#define ESP_LOGW(t, ...) mock_log(&warn_logs, t, __VA_ARGS__)
#define ESP_LOGE(t, ...) mock_log(&error_logs, t, __VA_ARGS__)
static const char *esp_err_to_name(esp_err_t err) { (void)err; return "mock_err"; }

typedef struct { int dummy; } dsi_host_dev_t;
typedef struct { dsi_host_dev_t *host; } mock_dsi_hal_t;
static dsi_host_dev_t mock_host;
static mock_dsi_hal_t mock_hal = {.host = &mock_host};
static mock_dsi_hal_t *s_dsi_hal = &mock_hal;
static const char *TAG = "hx8279_test";

static unsigned calls, fail_at, waited, fifo_checks;
static unsigned generic_calls;
static bool fifo_stuck;
static int64_t now_us = 12000;
static TickType_t mock_ticks;
static uint8_t observed_cmd[99], observed_value[99];
static size_t observed_bytes[99];
static unsigned sent_at[99];

static TickType_t xTaskGetTickCount(void) { return mock_ticks; }
static int64_t esp_timer_get_time(void) { return now_us; }
static void esp_rom_delay_us(uint32_t us) { now_us += us; }
static bool mipi_dsi_host_ll_gen_is_cmd_fifo_empty(dsi_host_dev_t *dev)
{
    assert(dev == &mock_host);
    ++fifo_checks;
    return !fifo_stuck;
}
static esp_err_t esp_lcd_panel_io_tx_param(void *io, int cmd, const void *data, size_t size)
{
    (void)io;
    assert(calls < 99);
    observed_cmd[calls] = (uint8_t)cmd;
    observed_value[calls] = size ? *(const uint8_t *)data : 0;
    observed_bytes[calls] = size;
    sent_at[calls] = waited;
    ++calls;
    return calls == fail_at ? ESP_FAIL : ESP_OK;
}
static void vTaskDelay(unsigned ms) { waited += ms; mock_ticks += ms; now_us += (int64_t)ms * 1000; }
static void mipi_dsi_hal_host_gen_write_short_packet(void *hal, unsigned vc, unsigned type, uint16_t data)
{
    assert(hal == s_dsi_hal && vc == 0 && type == 0x23);
    uint8_t value = data >> 8;
    ++generic_calls;
    assert(esp_lcd_panel_io_tx_param(NULL, data & 255, &value, 1) == ESP_OK);
}
/* IMPLEMENTATION */

typedef int gpio_num_t;
typedef struct { gpio_num_t sda, scl, irq, rst; } lcd_touch_pins_t;
typedef void lv_display_t;
typedef struct { int32_t x, y; } lv_point_t;
enum { LV_INDEV_TYPE_POINTER = 1, LV_INDEV_STATE_RELEASED = 0, LV_INDEV_STATE_PRESSED = 1 };
typedef struct { lv_point_t point; int state; } lv_indev_data_t;
typedef struct lv_indev_t {
    int type;
    void *user_data;
    lv_display_t *disp;
    void (*read_cb)(struct lv_indev_t *, lv_indev_data_t *);
} lv_indev_t;
static lv_indev_t mock_indev;
static bool mock_indev_fail;
static bool lvgl_port_lock(uint32_t timeout_ms) { (void)timeout_ms; return !mock_indev_fail; }
static void lvgl_port_unlock(void) {}
static lv_indev_t *lv_indev_create(void) { memset(&mock_indev, 0, sizeof(mock_indev)); return &mock_indev; }
static void lv_indev_set_type(lv_indev_t *indev, int type) { indev->type = type; }
static void lv_indev_set_user_data(lv_indev_t *indev, void *user) { indev->user_data = user; }
static void *lv_indev_get_user_data(lv_indev_t *indev) { return indev->user_data; }
static void lv_indev_set_read_cb(lv_indev_t *indev, void (*cb)(lv_indev_t *, lv_indev_data_t *)) { indev->read_cb = cb; }
static void lv_indev_set_display(lv_indev_t *indev, lv_display_t *disp) { indev->disp = disp; }

typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
enum { I2C_NUM_0 = 0, I2C_CLK_SRC_DEFAULT = 0, I2C_ADDR_BIT_LEN_7 = 0 };
typedef struct {
    int i2c_port, sda_io_num, scl_io_num, clk_source, glitch_ignore_cnt;
    struct { bool enable_internal_pullup; } flags;
} i2c_master_bus_config_t;
typedef struct { int dev_addr_length; uint16_t device_address; uint32_t scl_speed_hz; } i2c_device_config_t;

static int mock_i2c_stage_fail, mock_buses, mock_devs, mock_last_timeout;
static uint8_t mock_active_addr, mock_added_addr;
static uint8_t mock_gt_status;
static uint8_t mock_gt_pt[8];
static unsigned mock_status_clears;
static bool mock_rx_fail, mock_tx_fail;

static esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *bus)
{
    (void)cfg;
    if (mock_i2c_stage_fail == 1) return ESP_FAIL;
    ++mock_buses;
    *bus = (void *)(uintptr_t)0x100;
    return ESP_OK;
}
static esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus) { assert(bus); --mock_buses; return ESP_OK; }
static esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t addr, int timeout_ms)
{
    assert(bus && timeout_ms > 0);
    if (mock_i2c_stage_fail == 2) return ESP_FAIL;
    return addr == mock_active_addr ? ESP_OK : ESP_FAIL;
}
static esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
                                           i2c_master_dev_handle_t *dev)
{
    assert(bus);
    if (mock_i2c_stage_fail == 3) return ESP_FAIL;
    mock_added_addr = (uint8_t)cfg->device_address;
    ++mock_devs;
    *dev = (void *)(uintptr_t)0x200;
    return ESP_OK;
}
static esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev) { assert(dev); --mock_devs; return ESP_OK; }
static esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t * wr, size_t wr_len,
                                             uint8_t *rd, size_t rd_len, int timeout_ms)
{
    assert(dev && wr_len == 2);
    mock_last_timeout = timeout_ms;
    if (mock_rx_fail || mock_i2c_stage_fail == 4) return ESP_FAIL;
    const uint16_t reg = ((uint16_t)wr[0] << 8) | wr[1];
    memset(rd, 0, rd_len);
    if (reg == 0x8140 && rd_len == 11) {
        rd[0] = '9'; rd[1] = '1'; rd[2] = '1';
        rd[6] = 600 & 0xFF; rd[7] = 600 >> 8;
        rd[8] = 600 & 0xFF; rd[9] = 600 >> 8;
    } else if (reg == 0x8047 && rd_len == 7) {
        rd[0] = 67;
        rd[1] = 600 & 0xFF; rd[2] = 600 >> 8;
        rd[3] = 600 & 0xFF; rd[4] = 600 >> 8;
        rd[6] = 0x05;
    } else if (reg == 0x814E && rd_len == 1) {
        rd[0] = mock_gt_status;
    } else if (reg == 0x814F && rd_len == 8) {
        memcpy(rd, mock_gt_pt, 8);
    }
    return ESP_OK;
}
static esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *wr, size_t wr_len, int timeout_ms)
{
    assert(dev && wr_len == 3);
    mock_last_timeout = timeout_ms;
    if (mock_tx_fail) return ESP_FAIL;
    const uint16_t reg = ((uint16_t)wr[0] << 8) | wr[1];
    if (reg == 0x814E && wr[2] == 0) {
        ++mock_status_clears;
    }
    return ESP_OK;
}
/* GT911_IMPLEMENTATION */

static void test_gt911(void)
{
    const lcd_touch_pins_t pins = {.sda = 28, .scl = 29, .irq = 27, .rst = 26};
    int dummy_disp = 1;

    // 1. 各阶段挂载失败时资源无泄漏
    mock_active_addr = 0x5D;
    for (int stage = 1; stage <= 5; ++stage) {
        s_gt911 = (gt911_ctx_t){0};
        mock_i2c_stage_fail = (stage <= 4) ? stage : 0;
        mock_indev_fail = (stage == 5);
        lcd_touch_gt911_attach(&dummy_disp, &pins, 1200, 1200);
        assert(mock_buses == 0 && mock_devs == 0 && s_gt911.bus == NULL);
    }
    mock_i2c_stage_fail = 0;
    mock_indev_fail = false;

    // 2. 主地址 0x5D 无应答时自动回退 0x14 挂载成功
    mock_active_addr = 0x14;
    mock_status_clears = 0;
    lcd_touch_gt911_attach(&dummy_disp, &pins, 1200, 1200);
    assert(mock_buses == 1 && mock_devs == 1 && mock_added_addr == 0x14);
    assert(mock_last_timeout <= 20 && mock_status_clears == 1);
    assert(mock_indev.read_cb != NULL);

    // 3. 按下帧 (600x600 -> 1200x1200 映射与边界钳位)
    mock_gt_status = 0x81;
    mock_gt_pt[1] = 600 & 0xFF; mock_gt_pt[2] = 600 >> 8; // 超上界钳位到 1199
    mock_gt_pt[3] = 150 & 0xFF; mock_gt_pt[4] = 150 >> 8; // 映射为 300
    lv_indev_data_t data = {0};
    mock_indev.read_cb(&mock_indev, &data);
    assert(data.state == LV_INDEV_STATE_PRESSED && data.point.x == 1199 && data.point.y == 300);
    assert(mock_status_clears == 2);

    // 4. 关键回归：status=0x00（扫描未就绪）时绝不写 0x814E，并保持按下状态
    mock_gt_status = 0x00;
    mock_indev.read_cb(&mock_indev, &data);
    assert(mock_status_clears == 2);
    assert(data.state == LV_INDEV_STATE_PRESSED && data.point.x == 1199 && data.point.y == 300);

    // 5. 抬手帧 status=0x80 (count=0) 正常清零 0x814E 并立即释放，无假长按
    mock_gt_status = 0x80;
    mock_indev.read_cb(&mock_indev, &data);
    assert(mock_status_clears == 3 && data.state == LV_INDEV_STATE_RELEASED);

    // 6. 轮询期间瞬态 I2C 错误不触发 abort，保持至 300ms 后自动释放
    mock_gt_status = 0x81;
    mock_indev.read_cb(&mock_indev, &data);
    assert(data.state == LV_INDEV_STATE_PRESSED);
    mock_rx_fail = true;
    mock_ticks = 1000;
    mock_indev.read_cb(&mock_indev, &data);
    assert(data.state == LV_INDEV_STATE_PRESSED);
    mock_ticks += 299;
    mock_indev.read_cb(&mock_indev, &data);
    assert(data.state == LV_INDEV_STATE_PRESSED);
    mock_ticks += 1;
    mock_indev.read_cb(&mock_indev, &data);
    assert(data.state == LV_INDEV_STATE_RELEASED);
    mock_rx_fail = false;
}

int main(void)
{
    assert(hx8279_send_init(NULL, 0) == ESP_OK && calls == 99 && fifo_checks == 3);
    assert(generic_calls == (HX8279_GENERIC_PARAM_TEST ? 97 : 0));
    assert(observed_cmd[0] == 0xB0 && observed_value[0] == 0x00 && observed_bytes[0] == 1);
    assert(observed_cmd[1] == 0xB8 && observed_value[1] == 0x02 && observed_bytes[1] == 1);
    for (size_t i = 0; i < 93; ++i) {
        assert(observed_cmd[i + 2] == lcd_init_cmds[i].cmd);
        assert(observed_value[i + 2] == lcd_init_cmds[i].value && observed_bytes[i + 2] == 1);
    }
    assert(observed_cmd[95] == 0xB0 && observed_value[95] == 0x00);
    assert(observed_cmd[96] == 0xB8 && observed_value[96] == 0x02 && observed_bytes[96] == 1);
    assert(observed_cmd[97] == LCD_CMD_SLPOUT && observed_bytes[97] == 0);
    assert(observed_cmd[98] == LCD_CMD_DISPON && observed_bytes[98] == 0);
    assert(sent_at[97] >= 108 && sent_at[98] - sent_at[97] >= 130 && waited - sent_at[98] >= 50);

    // 超出 50ms 建议窗口时记录告警但继续完成开屏，不断电黑屏
    calls = 0; waited = 0; fail_at = 0; warn_logs = 0; now_us = 50000;
    assert(hx8279_send_init(NULL, 0) == ESP_OK && warn_logs == 1 && calls == 99);

    // DSI 命令 FIFO 卡死时返回超时错误
    calls = 0; waited = 0; fail_at = 0; error_logs = 0; now_us = 12000; fifo_stuck = true;
    assert(hx8279_send_init(NULL, 0) == ESP_ERR_TIMEOUT && error_logs == 1);
    fifo_stuck = false;

    // 逐条注入发送失败
    for (unsigned i = 1; i <= 99; ++i) {
        if (HX8279_GENERIC_PARAM_TEST && i <= 97) continue;
        calls = 0; waited = 0; fail_at = i; now_us = 12000;
        assert(hx8279_send_init(NULL, 0) == ESP_FAIL && calls == i);
    }

    test_gt911();
    puts("通过：93 条原参数、前后双写 B8=02、GOA VFP=36 约束、FIFO 排空、50ms 告警容错、GT911 轮询防假长按与 I2C 容错恢复");
    return 0;
}
'''
    output = root/'.cache'/('hx8279-test-'+uuid.uuid4().hex[:8])
    output.mkdir(parents=True)
    test = output/'test.c'
    rendered = (harness
                .replace('/* IMPLEMENTATION */', implementation)
                .replace('/* GT911_IMPLEMENTATION */', gt911_impl))
    test.write_text(rendered, encoding='utf-8')
    environment = os.environ.copy()
    environment['PATH'] = str(Path(args.cc).resolve().parent)+os.pathsep+environment.get('PATH', '')
    for generic in (0, 1):
        binary = output/(f'test-{generic}.exe' if os.name == 'nt' else f'test-{generic}')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-function', '-Wno-unused-variable',
                        f'-DHX8279_GENERIC_PARAM_TEST={generic}', str(test), '-o', str(binary)],
                       check=True, env=environment)
        subprocess.run([str(binary)], check=True, timeout=15, env=environment)
        print(f'通过：含 Page0/B8=02 与 GT911 状态机的离线验证 Generic={generic}')
    print(f'通过：1480×1680 总时序（VFP={vfp}>24），{pixel_mhz}MHz，计算刷新率 {pixel_mhz*1e6/1480/1680:.2f}Hz')


if __name__ == '__main__':
    main()
