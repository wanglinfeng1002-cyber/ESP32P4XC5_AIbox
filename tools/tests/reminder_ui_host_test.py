"""用实际 LVGL 和 XL 首页验证提醒入口、角标、列表删除及离线停止按钮。"""
from pathlib import Path
import argparse
import subprocess
import shutil

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('--draw-units', type=int, choices=[1, 2], default=1)
args = parser.parse_args()
out = root / ('.cache/reminder-ui-host-dual' if args.draw_units == 2 else '.cache/reminder-ui-host')
out.mkdir(parents=True, exist_ok=True)
base = root / '.cache/xl-ui-preview'
for name in ['lv_conf.h', 'esp_heap_caps.h', 'esp_err.h', 'esp_log.h', 'zigcc.cmd']:
    shutil.copyfile(base / name, out / name)
with (out / 'lv_conf.h').open('a', encoding='utf-8') as f:
    f.write('\n#define LV_FONT_MONTSERRAT_24 1\n')
    if args.draw_units == 2:
        f.write('\n#undef LV_USE_OS\n#define LV_USE_OS LV_OS_WINDOWS\n'
                '#undef LV_DRAW_SW_DRAW_UNIT_CNT\n#define LV_DRAW_SW_DRAW_UNIT_CNT 2\n')
(out / 'esp_timer.h').write_text('#include <stdint.h>\nstatic inline int64_t esp_timer_get_time(void) { return 0; }\n', encoding='utf-8')
cmake = (base / 'CMakeLists.txt').read_text(encoding='utf-8')
cmake = cmake.replace('preview.c', 'reminder_preview.c')
cmake += f'\ntarget_include_directories(xl_ui_preview PRIVATE "{root.as_posix()}/main/services/reminder")\n'
(out / 'CMakeLists.txt').write_text(cmake, encoding='utf-8')
prefix = (base / 'preview.c').read_text(encoding='utf-8').split('int main(void) {')[0]
prefix = prefix.replace('#include "ui/provision/xz_provision.c"', 'void xz_provision_open(void);')
code = prefix + r'''
static int tasks=2, cancels, stopped;
int xz_reminder_count(void) { return tasks; }
int xz_reminder_get(int idx,char *text,int size,int *remain,int *repeat,int *hour,int *minute) {
    if(idx<0 || idx>=tasks) return -1;
    if(text) snprintf(text,size,"%s",idx ? "起床" : "喝水");
    if(remain) *remain=idx ? 3600 : 30;
    if(repeat) *repeat=idx;
    if(hour) *hour=7;
    if(minute) *minute=0;
    return 0;
}
int xz_reminder_cancel(int idx,const char *text) { assert(idx==0 && !strcmp(text,"喝水")); ++cancels; tasks=0; return 0; }
void xiaozhi_reminder_alarm_stop(void) { ++stopped; }
void xz_provision_open(void) {}
esp_err_t weather_service_fetch_almanac_async(int y,int m,int d,almanac_result_cb_t cb,void *ctx) { return ESP_OK; }
int main(void) {
    lv_init();
    lv_display_t *display=lv_display_create(1280,452);
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display,buffer,NULL,sizeof(buffer),LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display,flush);
    assert(xz_shell_create()==ESP_OK);
    assert(s_clock->rem_icon && s_clock->alarm_icon);
    clock_tick_cb(s_clock->tick_timer);
    assert(!strcmp(lv_label_get_text(s_clock->rem_badge),"1"));
    assert(!strcmp(lv_label_get_text(s_clock->alarm_badge),"1"));
    render("reminder-home.rgb");
    flip_clock_set_notice("激活码：680063", "请前往 xiaozhi.me 激活设备");
    assert(!lv_obj_has_flag(s_notice_bar, LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_label_get_text(s_notice_title), "激活码：680063"));
    render("reminder-activation.rgb");
    lv_area_t notice_area, wifi_area, alarm_area;
    lv_obj_get_coords(s_notice_bar, &notice_area);
    lv_obj_get_coords(s_clock->wifi_hit, &wifi_area);
    lv_obj_get_coords(lv_obj_get_parent(s_clock->alarm_icon), &alarm_area);
    assert(alarm_area.x2 < notice_area.x1 && notice_area.x2 < wifi_area.x1);
    lv_obj_send_event(s_notice_bar, LV_EVENT_CLICKED, NULL);
    assert(s_notice_popup && s_popup_card);
    render("reminder-activation-details.rgb");
    flip_clock_set_notice("", "");
    assert(lv_obj_has_flag(s_notice_bar, LV_OBJ_FLAG_HIDDEN) && !s_popup);
    flip_clock_set_notice("等待配网", "点击 Wi-Fi 信号选择网络");
    render("reminder-provision-notice.rgb");
    flip_clock_set_notice("", "");
    lv_obj_send_event(lv_obj_get_parent(s_clock->rem_icon),LV_EVENT_CLICKED,NULL);
    ticks(100);
    assert(s_rem_list && lv_obj_get_child_count(s_rem_list)==2);
    render("reminder-list.rgb");
    lv_obj_t *row=lv_obj_get_child(s_rem_list,0);
    lv_obj_send_event(lv_obj_get_child(row,2),LV_EVENT_CLICKED,NULL);
    ticks(100);
    assert(cancels==1 && lv_obj_get_child_count(s_rem_list)==1);
    popup_close();
    assert(!s_rem_poll && !s_rem_list);
    lv_obj_send_event(lv_obj_get_parent(s_clock->alarm_icon),LV_EVENT_CLICKED,NULL);
    ticks(100);
    assert(s_rem_list);
    popup_close();
    flip_clock_show_reminder_alert("喝水");
    render("reminder-alert.rgb");
    assert(!strcmp(lv_label_get_text(lv_obj_get_child(s_popup_close,0)),"知道了"));
    lv_obj_send_event(s_popup_close,LV_EVENT_CLICKED,NULL);
    assert(stopped==1 && !s_popup && !s_rem_alert);
    puts("提醒界面回归通过：两个入口、分类角标、列表删除、定时器释放和离线停止按钮");
}
'''
(out / 'reminder_preview.c').write_text(code, encoding='utf-8')
cmake_exe = 'C:/Espressif/tools/cmake/3.30.2/bin/cmake.exe'
subprocess.run([cmake_exe, '-S', str(out), '-B', str(out/'build'), '-G', 'Ninja',
                '-DCMAKE_C_COMPILER='+str(out/'zigcc.cmd'),
                '-DCMAKE_MAKE_PROGRAM=C:/Espressif/tools/ninja/1.12.1/ninja.exe'], check=True)
subprocess.run([cmake_exe, '--build', str(out/'build'), '-j', '12'], check=True)
subprocess.run([str(out/'build/xl_ui_preview.exe')], cwd=out, check=True)
try:
    from PIL import Image
    for path in out.glob('reminder-*.rgb'):
        Image.frombytes('RGB',(1280,452),path.read_bytes()).save(path.with_suffix('.png'))
except ImportError:
    pass
