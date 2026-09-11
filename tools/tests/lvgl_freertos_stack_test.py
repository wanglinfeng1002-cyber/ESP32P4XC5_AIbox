"""验证实际构建副本向 ESP-IDF 传递字节栈大小，并保留任务创建错误处理。"""
from pathlib import Path
import re
import subprocess

root = Path(__file__).resolve().parents[2]
source = root / 'build/esp-idf/main/lv_freertos_idf.c'
text = source.read_text(encoding='utf-8')
match = re.search(r'lv_result_t lv_thread_init\(.*?^\}', text, re.M | re.S)
assert match, '构建副本缺少 lv_thread_init'
out = root / '.cache/lvgl-stack-test'
out.mkdir(parents=True, exist_ok=True)
harness = r'''
#include <cassert>
#include <cstddef>
#include <cstdio>
using BaseType_t = int;
using configSTACK_DEPTH_TYPE = unsigned;
using lv_thread_prio_t = unsigned;
using lv_result_t = int;
constexpr int pdPASS = 1, LV_RESULT_OK = 0, LV_RESULT_INVALID = 1;
constexpr unsigned tskIDLE_PRIORITY = 0;
#define LV_LOG_ERROR(...) ((void)0)
struct lv_thread_t {
    void* pTaskArg;
    void (*pvStartRoutine)(void*);
    void* xTaskHandle;
};
static unsigned received_bytes;
static bool fail_create;
static void prvRunThread(void*) {}
static int xTaskCreate(void (*)(void*), const char*, unsigned bytes,
                       void*, unsigned, void**) {
    received_bytes = bytes;
    return fail_create ? 0 : pdPASS;
}
'''
harness += match.group(0)
harness += r'''
int main() {
    lv_thread_t thread{};
    for (unsigned bytes = 4096; bytes <= 32768; bytes *= 2) {
        assert(lv_thread_init(&thread, "swdraw", 3, nullptr, bytes, nullptr) == LV_RESULT_OK);
        assert(received_bytes == bytes);
    }
    fail_create = true;
    assert(lv_thread_init(&thread, "swdraw", 3, nullptr, 8192, nullptr) == LV_RESULT_INVALID);
    puts("LVGL 任务栈回归通过：4/8/16/32 KiB 均按字节传递，创建失败正确返回");
}
'''
cpp = out / 'stack_test.cc'
cpp.write_text(harness, encoding='utf-8')
exe = out / 'stack_test.exe'
subprocess.run([str(root / '.cache/xl-ui-host/ziglang/zig.exe'), 'c++',
                '-std=c++17', str(cpp), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
