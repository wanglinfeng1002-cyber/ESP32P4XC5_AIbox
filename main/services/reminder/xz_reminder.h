#pragma once
#ifdef __cplusplus
extern "C" {
#endif
#define XZ_REM_TEXT_MAX 48
void xz_reminder_init(void);
// 到点回调只复制入队，不得阻塞或重入提醒接口；非零返回值保留到期项重试。
void xz_reminder_set_trigger_cb(int (*cb)(const char *text));
int xz_reminder_add_in(int minutes, const char *text);
int xz_reminder_add_in_seconds(int seconds, const char *text);
int xz_reminder_add_at(int hour, int minute, const char *text);
int xz_reminder_add_daily(int hour, int minute, const char *text);
int xz_reminder_count(void);
int xz_reminder_get(int idx, char *text, int text_sz, int *remain_s,
                    int *repeat, int *hour, int *minute);
// 序号按触发时间排序；界面删除须传入所显示文本，防止列表变化后误删。
int xz_reminder_cancel(int idx, const char *expect_text);
void xiaozhi_reminder_alarm_stop(void);
void xz_reminder_show_alert(const char *text);
#ifdef __cplusplus
}
#endif
