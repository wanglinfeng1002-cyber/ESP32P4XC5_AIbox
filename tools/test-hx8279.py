# -*- coding: utf-8 -*-
"""离线核对 GX076F 厂家参数，并对实际命令发送函数逐条注入失败。"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import uuid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=shutil.which('gcc'), help='主机 GCC 路径')
    parser.add_argument('--vendor-params', type=Path, help='厂家原始 1200x1200 otp(1).txt')
    args = parser.parse_args()
    if not args.cc:
        parser.error('请通过 --cc 指定主机 GCC')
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
    assert [int(definitions[name]) for name in ['HX8279_HSA', 'HX8279_HBP', 'HX8279_HFP',
            'HX8279_VSA', 'HX8279_VBP', 'HX8279_VFP']] == [44, 148, 88, 10, 467, 3]
    pixel_mhz = int(definitions['HX8279_DPI_CLK_MHZ'])
    lane_mbps = int(definitions['HX8279_LANE_MBPS'])
    assert pixel_mhz == 80 and lane_mbps == 1000 and pixel_mhz*24/2 < lane_mbps
    assert 1200*1200*3 % 128 == 0
    start = source.index('typedef struct {\n    uint8_t cmd;')
    end = source.index('static void hx8279_log_dsi_errors(')
    implementation = source[start:end]
    harness = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
typedef int esp_err_t;
typedef void *esp_lcd_panel_io_handle_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE -2
#define ESP_ERR_TIMEOUT -3
#define MIPI_DSI_DT_GENERIC_SHORT_WRITE_2 0x23
#define LCD_CMD_SLPOUT 0x11
#define LCD_CMD_DISPON 0x29
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_RETURN_ON_ERROR(call,tag,...) do { int result=(call); if (result) return result; } while(0)
#define ESP_RETURN_ON_FALSE(condition,error,tag,...) do { if (!(condition)) return error; } while(0)
#define ESP_LOGI(...) ((void)0)
static unsigned calls, fail_at, waited;
static unsigned generic_calls;
static int64_t now_us = 12000;
static void *s_dsi_hal=(void *)1;
static uint8_t observed_cmd[97], observed_value[97];
static size_t observed_bytes[97];
static unsigned sent_at[97];
static int64_t esp_timer_get_time(void) { return now_us; }
static esp_err_t esp_lcd_panel_io_tx_param(void *io, int cmd, const void *data, size_t size)
{
    (void)io;
    assert(calls<97);
    observed_cmd[calls]=(uint8_t)cmd;
    observed_value[calls]=size ? *(const uint8_t *)data : 0;
    observed_bytes[calls]=size;
    sent_at[calls]=waited;
    ++calls;
    return calls==fail_at ? ESP_FAIL : ESP_OK;
}
static void vTaskDelay(unsigned ms) { waited+=ms; now_us += (int64_t)ms * 1000; }
static void mipi_dsi_hal_host_gen_write_short_packet(void *hal, unsigned vc, unsigned type, uint16_t data)
{
    assert(hal==s_dsi_hal && vc==0 && type==0x23);
    uint8_t value=data>>8;
    ++generic_calls;
    assert(esp_lcd_panel_io_tx_param(NULL,data&255,&value,1)==ESP_OK);
}
/* IMPLEMENTATION */
int main(void)
{
    assert(hx8279_send_init(NULL, 0)==ESP_OK && calls==97);
    assert(generic_calls==(HX8279_GENERIC_PARAM_TEST ? 95 : 0));
    for (size_t i=0; i<93; ++i) {
        assert(observed_cmd[i]==lcd_init_cmds[i].cmd);
        assert(observed_value[i]==lcd_init_cmds[i].value && observed_bytes[i]==1);
    }
    assert(observed_cmd[93]==0xB0 && observed_value[93]==0);
    assert(observed_cmd[94]==0xB8 && observed_value[94]==2 && observed_bytes[94]==1);
    assert(observed_cmd[95]==LCD_CMD_SLPOUT && observed_bytes[95]==0);
    assert(observed_cmd[96]==LCD_CMD_DISPON && observed_bytes[96]==0);
    assert(sent_at[95]>=108 && sent_at[96]-sent_at[95]>=130 && waited-sent_at[96]>=50);
    calls=0; waited=0; fail_at=0; now_us=50000;
    assert(hx8279_send_init(NULL, 0)==ESP_ERR_TIMEOUT);
    for (unsigned i=1; i<=97; ++i) {
        if (HX8279_GENERIC_PARAM_TEST && i<=95) continue;
        calls=0; waited=0; fail_at=i; now_us=12000;
        assert(hx8279_send_init(NULL, 0)==ESP_FAIL && calls==i);
    }
    puts("通过：93 条原参数、Page0 B8=02（无 Page1 B7）、50ms 窗口检查、DCS 开屏、120/130/50ms 延时及错误上报");
    return 0;
}
'''
    output = root/'.cache'/('hx8279-test-'+uuid.uuid4().hex[:8])
    output.mkdir(parents=True)
    test = output/'test.c'
    test.write_text(harness.replace('/* IMPLEMENTATION */', implementation), encoding='utf-8')
    environment = os.environ.copy()
    environment['PATH'] = str(Path(args.cc).resolve().parent)+os.pathsep+environment.get('PATH', '')
    for generic in (0, 1):
        binary = output/(f'test-{generic}.exe' if os.name == 'nt' else f'test-{generic}')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-function', '-Wno-unused-variable',
                        f'-DHX8279_GENERIC_PARAM_TEST={generic}', str(test), '-o', str(binary)],
                       check=True, env=environment)
        subprocess.run([str(binary)], check=True, timeout=15, env=environment)
        print(f'通过：含 Page0/B8=02 的寄存器传输 Generic={generic}')
    print(f'通过：1480×1680 总时序，{pixel_mhz}MHz，计算刷新率 {pixel_mhz*1e6/1480/1680:.2f}Hz')


if __name__ == '__main__':
    main()
