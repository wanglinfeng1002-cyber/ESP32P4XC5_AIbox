# -*- coding: utf-8 -*-
"""将实际初始化发送结果与厂家 7.5_initial.txt 比较，并注入短包发送失败。"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import uuid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    parser.add_argument('--vendor-params', required=True, type=Path)
    args = parser.parse_args()
    expected = []
    for line in args.vendor_params.read_bytes().decode('latin1').splitlines():
        match = re.search(r'\{DSC_SETTING_00,\s*LP_CMD_LPDT,\s*(0x[\da-fA-F]+),\s*(\d+),\s*\{([^}]+)\}', line)
        if match:
            kind = int(match[1], 16)
            data = [int(v.strip(), 16) for v in match[3].split(',') if v.strip()]
            assert len(data) == int(match[2])
            expected.append([kind, data[:1] if kind == 0x05 else data, 0])
            if data == [0xFF, 0x98, 0x81, 1]:
                expected.append([0x15, [0xB7, 3], 0])
        elif '{DELAY' in line:
            expected[-1][2] = int(re.search(r'\{DELAY,\s*(\d+)', line)[1])
    assert len(expected) == 198
    root = Path(__file__).resolve().parents[1]
    source = (root/'main/display/panels/ili9881c_7_6in_lcd.c').read_text(encoding='utf-8')
    implementation = source[source.index('typedef struct {\n    uint8_t data_type;'):
                            source.index('static esp_err_t ili9881c_lcd_init(')]
    wire_rows = '\n'.join('    {%d, %d, {%s}, %d},' %
                          (kind, len(data), ','.join(map(str, data)), delay)
                          for kind, data, delay in expected)
    harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
typedef int esp_err_t;
typedef void *esp_lcd_panel_io_handle_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE -2
#define ESP_ERR_INVALID_ARG -3
#define MIPI_DSI_DT_GENERIC_LONG_WRITE 0x29
#define MIPI_DSI_DT_DCS_SHORT_WRITE_0 0x05
#define MIPI_DSI_DT_DCS_SHORT_WRITE_1 0x15
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGI(...) ((void)0)
#define ESP_RETURN_ON_ERROR(call,tag,...) do { int r=(call); if(r) return r; } while(0)
#define ESP_RETURN_ON_FALSE(cond,error,tag,...) do { if(!(cond)) return error; } while(0)
static void *s_dsi_hal=(void *)1;
static unsigned calls, fail_at, waited;
static struct { unsigned kind, size; uint8_t data[4]; unsigned delay; } expected[] = {
/* WIRE */
};
static void check(unsigned type, const void *data, size_t size)
{
    assert(calls<198 && expected[calls].kind==type && expected[calls].size==size);
    assert(memcmp(data,expected[calls].data,size)==0);
    unsigned prior=0;
    for(unsigned i=0;i<calls;++i) prior+=expected[i].delay;
    assert(waited==prior);
    ++calls;
}
static esp_err_t esp_lcd_panel_io_tx_param(void *io, int cmd, const void *data, size_t size)
{
    (void)io;
    assert(size<=1 && (size ? data!=NULL : data==NULL));
    uint8_t packet[2]={(uint8_t)cmd,size ? *(const uint8_t *)data : 0};
    check(size ? 0x15 : 0x05,packet,size+1);
    return calls==fail_at ? ESP_FAIL : ESP_OK;
}
static void mipi_dsi_hal_host_gen_write_long_packet(void *hal, unsigned vc, unsigned type,
                                                   const void *data, uint16_t size)
{
    assert(hal==s_dsi_hal && vc==0 && size==4);
    check(type,data,size);
}
static void vTaskDelay(unsigned ms) { waited+=ms; }
/* IMPLEMENTATION */
int main(void)
{
    assert(ili9881c_send_init(NULL)==ESP_OK && calls==198 && waited==240);
    for(unsigned i=1;i<=198;++i) {
        if(expected[i-1].kind==0x29) continue; /* HAL 没有错误返回。 */
        calls=0; waited=0; fail_at=i;
        assert(ili9881c_send_init(NULL)==ESP_FAIL && calls==i);
    }
    calls=0; s_dsi_hal=NULL;
    assert(ili9881c_send_init(NULL)==ESP_ERR_INVALID_STATE && calls==0);
    puts("通过：197 个厂家包与 2 Lane 补充命令的类型、内容、顺序、延时及短包故障上报");
}
'''
    output = root/'.cache'/('ili9881c-test-'+uuid.uuid4().hex[:8])
    output.mkdir(parents=True)
    test = output/'test.c'
    test.write_text(harness.replace('/* WIRE */', wire_rows).replace('/* IMPLEMENTATION */', implementation), encoding='utf-8')
    binary = output/('test.exe' if os.name == 'nt' else 'test')
    environment = os.environ.copy()
    environment['PATH'] = str(Path(args.cc).resolve().parent)+os.pathsep+environment.get('PATH', '')
    subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', str(test), '-o', str(binary)],
                   check=True, env=environment)
    subprocess.run([str(binary)], check=True, timeout=15, env=environment)


if __name__ == '__main__':
    main()
