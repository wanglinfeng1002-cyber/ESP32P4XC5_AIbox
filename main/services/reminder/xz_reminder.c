// 移植自 AC792N-XiaoZhi-XL，保留原定时、排序和重复规则，仅替换平台接口。
/**
 * @file xz_reminder.c
 * @brief  倒计时提醒任务(存 VM,断电不丢;时基 = 小智服务器时间)
 */

#include "xz_reminder.h"
#include "reminder_platform.h"

#include <string.h>
#include <stdio.h>

#define XZREM_LOG(fmt, ...)  printf("[xz_rem] " fmt "\n", ##__VA_ARGS__)

#define XZ_REM_MAX   8

/*  这个结构直接 memcpy 进 VM。改动它会让旧记录长度不匹配,
 *    rem_load() 检测到就整表清空 —— 升级固件后旧提醒会丢,这是有意的
 *    (总比按错位的字节解释出一堆乱七八糟的提醒好)。 */
typedef struct {
    u32  fire_ts;                    /* 触发时刻:2000-01-01 起秒数(本地时区),0=空槽 */
    char text[XZ_REM_TEXT_MAX];
    u8   repeat;                     /* 0=单次(响完即销) 1=每天循环(闹钟) */
    u8   hour;                       /* 每天闹钟的时刻,只在 repeat=1 时有意义 */
    u8   min;
    u8   pad;
} xz_rem_t;

static xz_rem_t  s_rem[XZ_REM_MAX];
static OS_MUTEX  s_lock;
static u8        s_inited;
static u16       s_check_timer;
static int (*s_trigger_cb)(const char *text);

/*   时间换算:sys_time → 2000-01-01 起秒数 
 *
 * 本板 RTC 不工作(见 flip_clock.c 文件头),时间只能信 xiaozhi_time
 * (小智 OTA 的 server_time,已含时区)。这里做个轻量 mktime,
 * 不依赖 newlib 的坏时基。 */
static int rem_is_leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static u32 rem_mktime(const struct sys_time *st)
{
    static const int cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    int y = st->year, m = st->month, d = st->day;
    if (y < 2000 || m < 1 || m > 12 || d < 1) {
        return 0;
    }
    /* f(x)=x/4-x/100+x/400 数闰年;f(1999)=484 */
    long days = (long)(y - 2000) * 365
                + ((y - 1) / 4 - (y - 1) / 100 + (y - 1) / 400 - 484)
                + cum[m - 1] + ((m > 2 && rem_is_leap(y)) ? 1 : 0)
                + (d - 1);
    return (u32)days * 86400u + (u32)st->hour * 3600u + (u32)st->min * 60u + st->sec;
}

/* 当前时刻;0 = 时间还没校准(NTP/OTA 都没到) */
static u32 rem_now(void)
{
    struct sys_time st;
    if (xiaozhi_time_get(&st) != 0) {
        return 0;
    }
    return rem_mktime(&st);
}

/*   VM 持久化  */
static void rem_store_locked(void)
{
    syscfg_write(CFG_XZ_REMINDERS, s_rem, sizeof(s_rem));
}

static void rem_load(void)
{
    if (syscfg_read(CFG_XZ_REMINDERS, s_rem, sizeof(s_rem)) != sizeof(s_rem)) {
        memset(s_rem, 0, sizeof(s_rem));
        return;
    }
    for (int i = 0; i < XZ_REM_MAX; i++) {
        s_rem[i].text[XZ_REM_TEXT_MAX - 1] = '\0';   /* 防脏数据越界 */
    }
}

/*  内部工具(持锁调用)  */
static int rem_count_locked(void)
{
    int n = 0;
    for (int i = 0; i < XZ_REM_MAX; i++) {
        if (s_rem[i].fire_ts) {
            n++;
        }
    }
    return n;
}

/* 排序序号 idx(按 fire_ts 从近到远)→ 槽号;找不到返回 -1(持锁调用) */
static int rem_sorted_slot(int idx)
{
    int used[XZ_REM_MAX] = { 0 };
    for (int k = 0; ; k++) {
        u32 best = 0xFFFFFFFF;
        int slot = -1;
        for (int i = 0; i < XZ_REM_MAX; i++) {
            if (!s_rem[i].fire_ts || used[i]) {
                continue;
            }
            if (s_rem[i].fire_ts < best) {
                best = s_rem[i].fire_ts;
                slot = i;
            }
        }
        if (slot < 0) {
            return -1;               /* 活动条目不够 idx 个 */
        }
        if (k == idx) {
            return slot;
        }
        used[slot] = 1;
    }
}

/*  对外 API  */
static int rem_add_ts(u32 fire_ts, const char *text, u8 repeat, u8 hour, u8 min)
{
    if (!s_inited || !text || !text[0] || strlen(text) >= XZ_REM_TEXT_MAX || !fire_ts) {
        return -1;
    }
    int ret = -1;
    os_mutex_pend(&s_lock, 0);
    for (int i = 0; i < XZ_REM_MAX; i++) {
        if (!s_rem[i].fire_ts) {
            s_rem[i].fire_ts = fire_ts;
            snprintf(s_rem[i].text, sizeof(s_rem[i].text), "%s", text);
            s_rem[i].repeat = repeat;
            s_rem[i].hour = hour;
            s_rem[i].min = min;
            s_rem[i].pad = 0;
            rem_store_locked();
            ret = 0;
            break;
        }
    }
    os_mutex_post(&s_lock);
    return ret;
}

int xz_reminder_add_in(int minutes, const char *text)
{
    if (minutes <= 0 || minutes > 7 * 24 * 60) {
        return -1;
    }
    return xz_reminder_add_in_seconds(minutes * 60, text);
}

int xz_reminder_add_in_seconds(int seconds, const char *text)
{
    if (seconds <= 0 || seconds > 7 * 24 * 60 * 60) {
        return -1;
    }
    u32 now = rem_now();
    if (!now) {
        return -2;
    }
    int rc = rem_add_ts(now + (u32)seconds, text, 0, 0, 0);
    if (rc == 0) {
        XZREM_LOG(" %d 秒后提醒:%s(现有 %d 条)", seconds, text, xz_reminder_count());
    }
    return rc;
}

/* 算出"今天或明天的 hour:minute"对应的时间戳。返回 0 = 时间没校准 */
static u32 rem_next_daily_ts(int hour, int minute, u32 *out_now)
{
    struct sys_time st;
    u32 now, midnight, fire;

    if (xiaozhi_time_get(&st) != 0) {
        return 0;
    }
    now = rem_mktime(&st);
    midnight = now - (u32)st.hour * 3600u - (u32)st.min * 60u - st.sec;
    fire = midnight + (u32)hour * 3600u + (u32)minute * 60u;
    if (fire <= now) {
        fire += 86400u;              /* 时刻已过:算明天 */
    }
    if (out_now) {
        *out_now = now;
    }
    return fire;
}

int xz_reminder_add_at(int hour, int minute, const char *text)
{
    u32 now = 0, fire;

    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return -1;
    }
    fire = rem_next_daily_ts(hour, minute, &now);
    if (!fire) {
        return -2;
    }
    int rc = rem_add_ts(fire, text, 0, (u8)hour, (u8)minute);
    if (rc == 0) {
        XZREM_LOG(" %02d:%02d 提醒:%s(%s)", hour, minute, text,
                  fire - now > 43200 ? "明天" : "今天");
    }
    return rc;
}

int xz_reminder_add_daily(int hour, int minute, const char *text)
{
    u32 fire;

    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return -1;
    }
    fire = rem_next_daily_ts(hour, minute, NULL);
    if (!fire) {
        return -2;
    }
    int rc = rem_add_ts(fire, text, 1, (u8)hour, (u8)minute);
    if (rc == 0) {
        XZREM_LOG(" 每天 %02d:%02d 闹钟:%s", hour, minute, text);
    }
    return rc;
}

int xz_reminder_count(void)
{
    if (!s_inited) {
        return 0;
    }
    os_mutex_pend(&s_lock, 0);
    int n = rem_count_locked();
    os_mutex_post(&s_lock);
    return n;
}

int xz_reminder_get(int idx, char *text, int text_sz, int *remain_s,
                    int *repeat, int *hour, int *minute)
{
    if (!s_inited || idx < 0) {
        return -1;
    }
    int ret = -1;
    u32 now = rem_now();
    os_mutex_pend(&s_lock, 0);
    int slot = rem_sorted_slot(idx);
    if (slot >= 0) {
        if (text && text_sz > 0) {
            snprintf(text, (size_t)text_sz, "%s", s_rem[slot].text);
        }
        if (remain_s) {
            *remain_s = (now && s_rem[slot].fire_ts > now)
                        ? (int)(s_rem[slot].fire_ts - now) : 0;
        }
        if (repeat) {
            *repeat = s_rem[slot].repeat;
        }
        if (hour) {
            *hour = s_rem[slot].hour;
        }
        if (minute) {
            *minute = s_rem[slot].min;
        }
        ret = 0;
    }
    os_mutex_post(&s_lock);
    return ret;
}

int xz_reminder_cancel(int idx, const char *expect_text)
{
    if (!s_inited) {
        return -1;
    }
    int ret = -1;
    os_mutex_pend(&s_lock, 0);
    int slot = rem_sorted_slot(idx);
    if (slot < 0) {
        ret = -1;
    } else if (expect_text && strcmp(expect_text, s_rem[slot].text) != 0) {
        /* 名次已经变了(期间有提醒到点被清掉),这个 idx 现在指的是别人 */
        XZREM_LOG(" 删除已取消:第 %d 条现在是「%s」,不是「%s」",
                  idx, s_rem[slot].text, expect_text);
        ret = -2;
    } else {
        XZREM_LOG(" 删除提醒:%s", s_rem[slot].text);
        memset(&s_rem[slot], 0, sizeof(s_rem[slot]));
        rem_store_locked();
        ret = 0;
    }
    os_mutex_post(&s_lock);
    return ret;
}

void xz_reminder_set_trigger_cb(int (*cb)(const char *text))
{
    s_trigger_cb = cb;
}

/*   1 秒检查(sys_timer 任务上下文)  */
static void rem_check_cb(void *p)
{
    (void)p;
    u32 now = rem_now();
    if (!now) {
        return;                      /* 时间没校准前不触发(也不误删) */
    }

    char fired_text[XZ_REM_TEXT_MAX];
    int  fired;
    int  was_daily = 0;

    /* 一次 tick 只触发一条(多条同时到点就下一秒再报下一条,别叠着说) */
    do {
        fired = 0;
        os_mutex_pend(&s_lock, 0);
        for (int i = 0; i < XZ_REM_MAX; i++) {
            if (s_rem[i].fire_ts && now >= s_rem[i].fire_ts) {
                snprintf(fired_text, sizeof(fired_text), "%s", s_rem[i].text);
                /* 成功交给播报队列才消费到期项，队列满时保留，避免静默丢提醒。 */
                if (!s_trigger_cb || s_trigger_cb(fired_text) != 0) break;
                if (s_rem[i].repeat) {
                    /*  每天闹钟:不销毁,推到下一个还没到的同一时刻。
                     *     必须用 while 而不是加一次 —— 设备关机几天再开机时,
                     *    fire_ts 已落后 now 好几天,只加一天仍在过去,
                     *    会连着好几秒每秒响一次。 */
                    do {
                        s_rem[i].fire_ts += 86400u;
                    } while (s_rem[i].fire_ts <= now);
                    was_daily = 1;
                } else {
                    memset(&s_rem[i], 0, sizeof(s_rem[i]));
                }
                rem_store_locked();
                fired = 1;
                break;
            }
        }
        os_mutex_post(&s_lock);

        if (fired) {
            XZREM_LOG(" %s到点:%s", was_daily ? "每天闹钟" : "提醒", fired_text);
            break;                   /* 本 tick 只报一条 */
        }
    } while (0);
}

void xz_reminder_init(void)
{
    if (s_inited) {
        return;
    }
    os_mutex_create(&s_lock);
    rem_load();
    s_inited = 1;

    int n = xz_reminder_count();
    if (n) {
        XZREM_LOG(" 恢复 %d 条提醒任务", n);
    }
    s_check_timer = sys_timer_add(NULL, rem_check_cb, 1000);
    (void)s_check_timer;
    XZREM_LOG(" 提醒引擎已启动(1 秒检查,时基=小智服务器时间)");
}
