"""运行完整提醒核心和原始 MCP 回调，验证计时、恢复及参数契约。"""
from pathlib import Path
import subprocess
import shutil

root = Path(__file__).resolve().parents[2]
out = root / '.cache/reminder-host-test'
(out / 'freertos').mkdir(parents=True, exist_ok=True)
(out / 'freertos/FreeRTOS.h').write_text('#include <assert.h>\n#define configASSERT assert\n#define portMAX_DELAY 0\n', encoding='utf-8')
(out / 'freertos/semphr.h').write_text('typedef int SemaphoreHandle_t;\nstatic inline int xSemaphoreCreateMutex(void) { return 1; }\nstatic inline int xSemaphoreTake(int m,int t) { return 1; }\nstatic inline int xSemaphoreGive(int m) { return 1; }\n', encoding='utf-8')
code = r'''
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reminder_platform.h"
#include "xz_reminder.c"
#include "reminder_tools.c"
static struct sys_time clock_value = {2026,9,10,12,0,0};
static unsigned char saved[sizeof(s_rem)];
static int synced=1, writes, notified, announcing, rejected, fires;
static char last_fired[48];
int xiaozhi_time_get(struct sys_time *st) { *st=clock_value; return synced ? 0 : -1; }
int syscfg_write(int id,const void *data,int length) { memcpy(saved,data,length); ++writes; return length; }
int syscfg_read(int id,void *data,int length) { if (!writes) return -1; memcpy(data,saved,length); return length; }
int sys_timer_add(void *arg,void (*callback)(void *),int milliseconds) { assert(milliseconds==1000); return 1; }
void xiaozhi_reminder_set_notify(void) { ++notified; }
int xiaozhi_reminder_announcing(void) { return announcing; }
int xiaozhi_reminder_get_due(char *text,int size) { snprintf(text,size,"%s",announcing ? "喝水" : ""); return announcing; }
static int fire(const char *text) { if(rejected) return -1; ++fires; snprintf(last_fired,48,"%s",text); return 0; }
static cJSON *call(const char *name,const char *args) {
    int count; const xz_reminder_tool_t *tools=xz_reminder_tools(&count);
    assert(count==5);
    for(int i=0;i<count;++i) if(!strcmp(name,tools[i].name)) {
        cJSON *arg=cJSON_Parse(args); assert(arg);
        char *text=tools[i].call(arg); assert(text);
        cJSON *result=cJSON_Parse(text); assert(result);
        free(text); cJSON_Delete(arg); return result;
    }
    assert(0); return NULL;
}
static void ok(const char *name,const char *args,int expected) {
    cJSON *r=call(name,args); assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))==expected); cJSON_Delete(r);
}
static void clear(void) { memset(s_rem,0,sizeof(s_rem)); synced=1; }
int main(void) {
    xz_reminder_set_trigger_cb(fire); xz_reminder_init();
    synced=0; ok("self.reminder.set","{\"seconds\":30,\"content\":\"喝水\"}",0);
    synced=1;
    ok("self.reminder.set","{\"minutes\":0.5,\"content\":\"喝水\"}",1);
    int remain; char text[48];
    assert(xz_reminder_get(0,text,48,&remain,NULL,NULL,NULL)==0 && remain==30);
    memset(s_rem,0,sizeof(s_rem)); rem_load();
    assert(xz_reminder_count()==1 && xz_reminder_get(0,text,48,&remain,NULL,NULL,NULL)==0 && remain==30);
    clock_value.sec=30; rejected=1; rem_check_cb(NULL); assert(xz_reminder_count()==1 && fires==0);
    rejected=0; rem_check_cb(NULL); assert(xz_reminder_count()==0 && fires==1 && !strcmp(last_fired,"喝水"));
    ok("self.reminder.set","{\"seconds\":0,\"content\":\"喝水\"}",0);
    ok("self.reminder.set","{\"seconds\":0.5,\"content\":\"喝水\"}",0);
    ok("self.reminder.set","{\"minutes\":0.001,\"content\":\"喝水\"}",0);
    ok("self.reminder.set","{\"seconds\":604801,\"content\":\"喝水\"}",0);
    ok("self.reminder.set","{\"seconds\":30,\"minutes\":1,\"content\":\"喝水\"}",0);
    ok("self.reminder.set","{\"time\":\"7:00\",\"content\":\"起床\"}",0);
    ok("self.reminder.set","{\"time\":\"24:00\",\"content\":\"起床\"}",0);
    ok("self.reminder.set","{\"seconds\":30,\"content\":\"\"}",0);
    ok("self.reminder.set","{\"seconds\":30,\"content\":\"一二三四五六七八九十一二三四五六\"}",0);
    clock_value=(struct sys_time){2028,2,28,23,59,50};
    ok("self.reminder.set","{\"time\":\"00:00\",\"content\":\"睡觉\"}",1);
    xz_reminder_get(0,text,48,&remain,NULL,NULL,NULL); assert(remain==10);
    clock_value=(struct sys_time){2028,2,29,0,0,0}; rem_check_cb(NULL); assert(xz_reminder_count()==0);
    ok("self.alarm.set_daily","{\"time\":\"00:00\"}",1);
    int repeat,hour,minute;
    xz_reminder_get(0,text,48,&remain,&repeat,&hour,&minute); assert(repeat==1 && remain==86400 && !strcmp(text,"闹钟"));
    clock_value.day=29; clock_value.month=3; rem_check_cb(NULL);
    xz_reminder_get(0,text,48,&remain,&repeat,NULL,NULL); assert(xz_reminder_count()==1 && remain==86400);
    clear();
    assert(xz_reminder_add_in_seconds(10,"第一条")==0);
    assert(xz_reminder_add_in_seconds(20,"第二条")==0);
    clock_value.sec=10; rem_check_cb(NULL);
    assert(xz_reminder_cancel(0,"第一条")==-2 && xz_reminder_count()==1);
    ok("self.reminder.cancel","{\"index\":0,\"content\":\"第二条\"}",1);
    for(int i=0;i<8;++i) assert(xz_reminder_add_in_seconds(30,"测试")==0);
    ok("self.reminder.set","{\"seconds\":30,\"content\":\"满表\"}",0);
    cJSON *r=call("self.reminder.list","{}");
    assert(cJSON_GetArraySize(cJSON_GetObjectItem(r,"reminders"))==8); cJSON_Delete(r);
    clear(); announcing=1;
    ok("self.reminder.set","{\"seconds\":30,\"content\":\"喝水\"}",0);
    ok("self.alarm.set_daily","{\"time\":\"07:00\"}",0);
    r=call("self.reminder.get_due","{}");
    assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"due")));
    assert(!strcmp(cJSON_GetObjectItem(r,"speech")->valuestring,"小智提醒你：你该喝水了。\n小智提醒你：你该喝水了。"));
    cJSON_Delete(r);
    puts("提醒核心与 MCP 回归通过：秒级/小数分钟、互斥参数、容量、跨日闰年、每日续期、重启恢复、回调重试、删除校验、两遍播报及防重复设置");
}
'''
(out / 'test.c').write_text(code, encoding='utf-8')
cjson = Path('C:/Espressif/frameworks/esp-idf-v5.5.4/components/json/cJSON')
zig = root / '.cache/xl-ui-host/ziglang/zig.exe'
exe = out / 'test.exe'
subprocess.run([str(zig), 'cc', '-target', 'x86_64-windows-gnu', '-std=c11',
                '-I'+str(out), '-I'+str(root / 'main/services/reminder'), '-I'+str(cjson),
                str(out / 'test.c'), str(cjson / 'cJSON.c'), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
