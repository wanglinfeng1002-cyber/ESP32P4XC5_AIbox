# -*- coding: utf-8 -*-
"""使用主机 C 编译器，对实际显示实现进行离线故障注入。"""
import argparse
import os
import re
from pathlib import Path
import shutil
import subprocess
import uuid


def without_includes(path):
    return '\n'.join(line for line in path.read_text(encoding='utf-8').splitlines()
                     if not line.lstrip().startswith(('#include', '#pragma once')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=shutil.which('gcc'), help='主机 GCC 编译器路径')
    args = parser.parse_args()
    if not args.cc:
        parser.error('请通过 --cc 指定主机 GCC 编译器')
    root = Path(__file__).resolve().parents[1]
    output = root/'.cache'/('lcd-recovery-'+uuid.uuid4().hex[:8])
    output.mkdir(parents=True)
    template = (root/'tools/test-lcd-recovery.c').read_text(encoding='utf-8')
    implementation = without_includes(root/'main/display/lcd_display.c')+'\n'+without_includes(root/'main/display/touch_recovery.h')
    axs = (root/'components/esp_lcd_axs15260/src/esp_lcd_axs15260.c').read_text(encoding='utf-8')
    arrays = '\n'.join(re.findall(r'static const uint8_t cmd_\w+\[\] = \{.*?\};', axs, re.S))
    start = axs.index('static esp_err_t axs15260_send_init_cmds(')
    end = axs.index('\nesp_err_t esp_lcd_new_panel_axs15260(', start)
    implementation += '\n'+arrays+'\n'+axs[start:end]
    ft_header = without_includes(root/'components/esp_lcd_touch_ft6336u/include/esp_lcd_touch_ft6336u.h')
    ft_source = without_includes(root/'components/esp_lcd_touch_ft6336u/esp_lcd_touch_ft6336u.c')
    implementation += '\n#define TAG ft_tag\n#define calloc mock_ft_calloc\n#define free mock_ft_free\n'
    implementation += ft_header+'\n'+ft_source+'\n#undef free\n#undef calloc\n#undef TAG\n'
    source = output/'test.c'
    source.write_text(template.replace('/* ACTUAL_IMPLEMENTATION */', implementation), encoding='utf-8')
    binary = output/('test.exe' if os.name == 'nt' else 'test')
    environment = os.environ.copy()
    environment['PATH'] = str(Path(args.cc).resolve().parent)+os.pathsep+environment.get('PATH', '')
    subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', str(source), '-o', str(binary)],
                   check=True, env=environment)
    subprocess.run([str(binary)], check=True, timeout=15, env=environment)


if __name__ == '__main__':
    main()
