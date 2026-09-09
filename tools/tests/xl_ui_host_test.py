"""使用真实 LVGL 9.5 源码离屏验证 XL 首页、聊天页与配网叠加层。"""
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / '.cache/xl-ui-preview'
OUT.mkdir(parents=True, exist_ok=True)

def write(name, text):
    path = OUT / name
    if not path.exists() or path.read_text(encoding='utf-8') != text:
        path.write_text(text, encoding='utf-8')

write('lv_conf.h', '''#pragma once
#define LV_CONF_H
#include <stdint.h>
#define LV_COLOR_DEPTH 16
#define LV_USE_OS 0
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_FONT_FMT_TXT_LARGE 1
#define LV_USE_FONT_COMPRESSED 1
#define LV_USE_LOG 0
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1
#define LV_USE_ASSERT_OBJ 1
#define LV_DRAW_BUF_ALIGN 4
#define LV_DRAW_SW_DRAW_UNIT_CNT 1
#define LV_DRAW_SW_SUPPORT_RGB888 1
#define LV_DRAW_SW_SUPPORT_RGB565A8 1
#define LV_DRAW_SW_SUPPORT_ARGB8888 1
#define LV_DRAW_SW_SUPPORT_A8 1
''')
write('esp_err.h', '''#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_STATE 0x103
''')
write('esp_heap_caps.h', '''#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define heap_caps_malloc(size,caps) malloc(size)
''')
write('esp_log.h', '''#pragma once
#include <stdio.h>
#define ESP_LOGI(tag,fmt,...) printf(fmt "\\n", ##__VA_ARGS__)
#define ESP_LOGW(tag,fmt,...) printf(fmt "\\n", ##__VA_ARGS__)
#define ESP_LOGE(tag,fmt,...) printf(fmt "\\n", ##__VA_ARGS__)
''')
write('preview.c', r'''
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <windows.h>
#include "lvgl.h"
#include "weather_service.h"
#include "app_assets.h"
static time_t s_test_time = 1788927000;
static time_t preview_time(time_t *out) { if (out) *out = s_test_time; return s_test_time; }
static struct tm *preview_localtime(const time_t *t, struct tm *out) { *out = *gmtime(t); return out; }
#define time preview_time
#define localtime_r preview_localtime
#include "ui/clock_home/flip_clock.c"
#include "ui/shell/xz_shell.c"
#include "ui/provision/xz_provision.c"
LV_FONT_DECLARE(app_font_dingtalk_20);
const lv_font_t *app_assets_font_ui_25(void) { return &app_font_dingtalk_20; }
const lv_font_t *app_assets_get_font_20(void) { return &app_font_dingtalk_20; }
static weather_info_t wx = { .city="深圳", .weather="晴", .temperature="28", .valid=true };
static calendar_info_t cal = { .date_str="2026年09月09日", .weekday_str="星期三", .valid=true };
esp_err_t weather_service_copy_weather(weather_info_t *out) { *out = wx; return ESP_OK; }
esp_err_t weather_service_copy_calendar(calendar_info_t *out) { *out = cal; return ESP_OK; }
static unsigned char buffer[1280 * 452 * 3];
static int wakes, scans;
static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels) {
    (void)area; (void)pixels; lv_display_flush_ready(display);
}
static void render(const char *name) {
    lv_obj_update_layout(lv_screen_active());
    lv_refr_now(lv_display_get_default());
    FILE *file = fopen(name, "wb"); assert(file);
    fwrite(buffer, sizeof(buffer), 1, file); fclose(file);
}
static void action(flip_action_t action, int value) {
    (void)value;
    if (action == FLIP_ACTION_CHAT) {
        ++wakes; xz_shell_set_status(XZ_SHELL_LISTENING, "聆听中…");
    } else if (action == FLIP_ACTION_WIFI) xz_provision_open();
}
static void wifi_request(const char *ssid, const char *password) { (void)password; if (!ssid) ++scans; }
static void ticks(int ms) { for (int i=0;i<ms;i+=20) { lv_tick_inc(20); lv_timer_handler(); } }
static LONG WINAPI report_exception(EXCEPTION_POINTERS *e) {
    printf("EXCEPTION at %p code=%lx\n", (void *)e->ContextRecord->Rip, e->ExceptionRecord->ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetUnhandledExceptionFilter(report_exception);
    puts("INIT");
    lv_init();
    lv_display_t *display = lv_display_create(1280, 452);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display, buffer, NULL, sizeof(buffer), LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush);
    flip_clock_set_action_cb(action);
    flip_clock_set_wifi_level(4);
    xz_provision_set_request_cb(wifi_request);
    int init_result = xz_shell_create();
    assert(init_result == ESP_OK);
    puts("CREATED");
    assert(xz_shell_in_standby());
    assert(xz_shell_state_from_status("小智正在回答") == XZ_SHELL_SPEAKING);
    assert(xz_shell_state_from_status("小智回答结束，语音唤醒待机") == XZ_SHELL_IDLE);
    assert(xz_shell_state_from_status("小智回答结束，继续聆听") == XZ_SHELL_LISTENING);
    assert(xz_shell_state_from_status("开始聆听失败") == XZ_SHELL_ERROR);
    assert(xz_shell_state_from_status("小智 MQTT 已连接，正在准备语音唤醒") == XZ_SHELL_CONNECTING);
    render("home.rgb");
    lv_obj_send_event(s_home_layer, LV_EVENT_CLICKED, NULL);
    assert(xz_shell_in_standby() && wakes == 0);
    lv_obj_send_event(s_clock->btn_mic, LV_EVENT_CLICKED, NULL);
    assert(!xz_shell_in_standby() && wakes == 1);
    xz_shell_set_clock("10:50");
    xz_shell_add_message(XZ_ROLE_USER, "你好小智，介绍一下这个桌面时钟。");
    xz_shell_set_status(XZ_SHELL_SPEAKING, "回答中…");
    xz_shell_set_emotion("happy");
    xz_shell_add_message(XZ_ROLE_ASSISTANT, "你好！左侧是翻页时钟，右侧是本月日历。");
    xz_shell_add_message(XZ_ROLE_ASSISTANT, "你可以查看天气、调整音量和亮度，也可以随时叫“你好小智”开始对话。");
    assert(lv_obj_get_child_count(s_chat_panel) == 2);
    assert(strstr(lv_label_get_text(s_bot_label), "随时叫"));
    lv_obj_update_layout(s_chat_panel);
    lv_obj_t *user_bubble = lv_obj_get_child(lv_obj_get_child(s_chat_panel, 0), 0);
    lv_obj_t *bot_bubble = lv_obj_get_child(lv_obj_get_child(s_chat_panel, 1), 0);
    assert(lv_obj_get_x(user_bubble) > lv_obj_get_x(bot_bubble));
    assert(lv_obj_get_height(lv_obj_get_parent(bot_bubble)) >= lv_obj_get_height(bot_bubble));
    render("chat.rgb");
    ticks(21000);
    assert(!xz_shell_in_standby());
    xz_shell_end_bot_turn();
    xz_shell_add_message(XZ_ROLE_ASSISTANT, "这是新一轮回复。");
    assert(lv_obj_get_child_count(s_chat_panel) == 3);
    for (int i = 0; i < 60; ++i) xz_shell_add_message(XZ_ROLE_USER, "历史记录上限测试");
    assert(lv_obj_get_child_count(s_chat_panel) == XZ_MAX_MESSAGES);
    assert(xz_emoji_get("unknown") == xz_emoji_get("neutral"));
    xz_shell_set_status(XZ_SHELL_IDLE, "待机中");
    assert(xz_shell_in_standby());
    lv_obj_send_event(s_clock->btn_bright, LV_EVENT_CLICKED, NULL);
    assert(s_popup && s_popup_slider);
    render("settings.rgb");
    lv_obj_send_event(s_theme_buttons[2], LV_EVENT_CLICKED, NULL);
    ticks(4500);
    assert(s_clock->rebake_val == -1 && flip_clock_get_theme(s_clock) == 2);
    popup_close(); render("home_blue.rgb");
    lv_obj_send_event(s_clock->wifi_hit, LV_EVENT_CLICKED, NULL);
    assert(scans == 1 && s_panel);
    wifi_scanner_scan_result_t scan = {.count=2};
    strcpy(scan.aps[0].ssid, "AIbox-Test"); scan.aps[0].auth_mode=3;
    strcpy(scan.aps[1].ssid, "Guest");
    xz_provision_update(WIFI_SCANNER_EVT_SCAN_DONE, &scan);
    lv_obj_send_event(lv_obj_get_child(s_list, 0), LV_EVENT_CLICKED, NULL);
    render("wifi.rgb");
    assert(lv_obj_get_y(s_keyboard) == 180);
    assert(lv_obj_get_y(s_keyboard) + lv_obj_get_height(s_keyboard) <= 452);
    xz_provision_close();
    for (int i=0;i<12;i++) { xz_shell_exit_standby(); ticks(20); xz_shell_enter_standby(); ticks(20); }
    s_test_time += 60; ticks(1200); render("home_next_minute.rgb");
    puts("PASS: home/chat/provision/theme/history/wake/return");
    return 0;
}
''')
# 不修改 managed_components，单独构建同一份 LVGL 和产品 UI 源码。
write('CMakeLists.txt', f'''cmake_minimum_required(VERSION 3.16)
project(xl_ui_preview C)
file(GLOB_RECURSE LV_SOURCES "{ROOT.as_posix()}/managed_components/lvgl__lvgl/src/*.c")
file(GLOB EMOJIS "{ROOT.as_posix()}/main/ui/emoji/*.c")
add_executable(xl_ui_preview preview.c ${{LV_SOURCES}} ${{EMOJIS}}
    "{ROOT.as_posix()}/main/ui/clock_home/flip_clock_weather_icons.c"
    "{ROOT.as_posix()}/main/ui/flip_clock/fonts/lv_font_segoeui_260.c"
    "{ROOT.as_posix()}/main/app/generated_assets/app_font_dingtalk_20.c")
target_include_directories(xl_ui_preview PRIVATE . "{ROOT.as_posix()}/managed_components/lvgl__lvgl"
    "{ROOT.as_posix()}/main" "{ROOT.as_posix()}/main/app"
    "{ROOT.as_posix()}/main/ui/clock_home" "{ROOT.as_posix()}/main/ui/emoji"
    "{ROOT.as_posix()}/main/ui/shell" "{ROOT.as_posix()}/main/ui/provision"
    "{ROOT.as_posix()}/main/services/weather" "{ROOT.as_posix()}/main/services/wifi")
target_compile_definitions(xl_ui_preview PRIVATE LV_CONF_INCLUDE_SIMPLE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(xl_ui_preview PRIVATE -O1 -g -Wno-unused-function)
''')
zig = ROOT / '.cache/xl-ui-host/ziglang/zig.exe'
write('zigcc.cmd', f'@"{zig}" cc -target x86_64-windows-gnu %*\n')
cmake = Path(r'C:\Espressif\tools\cmake\3.30.2\bin\cmake.exe')
ninja = next(Path(r'C:\Espressif\tools\ninja').glob('*/ninja.exe'))
subprocess.run([str(cmake), '-S', str(OUT), '-B', str(OUT/'build'), '-G', 'Ninja',
    f'-DCMAKE_C_COMPILER={OUT / "zigcc.cmd"}', f'-DCMAKE_MAKE_PROGRAM={ninja}',
    '-DCMAKE_BUILD_TYPE=Debug'], check=True)
subprocess.run([str(cmake), '--build', str(OUT/'build'), '-j', '6'], check=True)
subprocess.run([str(OUT/'build/xl_ui_preview.exe')], cwd=OUT, check=True)
print(f'离屏像素与验证日志：{OUT}')
