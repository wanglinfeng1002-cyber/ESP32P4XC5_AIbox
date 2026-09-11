"""验证激活码持久显示、通知优先级和联网状态恢复。"""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
out = root / '.cache/home-notice-test'
out.mkdir(parents=True, exist_ok=True)
source = out / 'notice_test.cc'
source.write_text(r'''
#include <cassert>
#include <cstdio>
#include "boards/sila-p4c5-6.2in/home_notice.h"
int main() {
    HomeNotice notice;
    notice.SetStatus(kDeviceStateActivating, "检查新版本");
    assert(notice.Get(true, false, 0).title == "检查新版本");
    notice.SetStatus(kDeviceStateActivating, "激活设备");
    notice.SetMessage("xiaozhi.me\n680063", 0);
    assert(notice.Get(true, false, 0).title == "激活码：680063");
    assert(notice.Get(true, false, 0).detail == "请前往 xiaozhi.me 激活设备");
    notice.Notify("正在连接网络", 1000, 0);
    assert(notice.Get(true, false, 500).title == "激活码：680063");
    notice.SetMessage("", 1000);
    notice.SetStatus(kDeviceStateActivating, "检查新版本");
    assert(notice.Get(true, false, 600000).title == "激活码：680063");
    assert(notice.Get(true, true, 0).title == "等待配网");
    notice.SetState(kDeviceStateIdle);
    assert(notice.Get(true, false, 600000).title.empty());
    assert(notice.Get(false, false, 600000).title == "未联网");
    notice.Notify("连接失败，请检查网络", 3000, 0);
    assert(notice.Get(true, false, 2999).detail == "连接失败，请检查网络");
    assert(notice.Get(true, false, 3000).title.empty());
    notice.SetStatus(kDeviceStateActivating, "激活设备");
    notice.SetMessage("https://xiaozhi.me/1234567\n000123", 0);
    assert(notice.Get(true, false, 0).title == "激活码：000123");
    puts("首页提示回归通过：六位激活码、通知优先级、重复查询、清空分句、配网状态和自动消退");
}
''', encoding='utf-8')
exe = out / 'notice_test.exe'
subprocess.run([str(root / '.cache/xl-ui-host/ziglang/zig.exe'), 'c++',
                '-std=c++17', '-I'+str(root/'main'), str(source), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
