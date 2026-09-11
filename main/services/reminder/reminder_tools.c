#include "reminder_tools.h"
#include "xz_reminder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define XZMCP_LOG(fmt, ...) printf("提醒 MCP：" fmt "\n", ##__VA_ARGS__)
extern void xiaozhi_reminder_set_notify(void);
extern int xiaozhi_reminder_announcing(void);
extern int xiaozhi_reminder_get_due(char *text, int text_size);

static char *tool_reminder_get_due(const cJSON *args)
{
    (void)args;
    char text[XZ_REM_TEXT_MAX];
    int due = xiaozhi_reminder_get_due(text, sizeof(text));
    cJSON *result = cJSON_CreateObject();
    if (!result) return NULL;
    cJSON_AddBoolToObject(result, "ok", 1);
    cJSON_AddBoolToObject(result, "due", due);
    cJSON_AddStringToObject(result, "source", "device_timer");
    if (due) {
        char sentence[XZ_REM_TEXT_MAX + 64];
        char speech[2 * (XZ_REM_TEXT_MAX + 64)];
        snprintf(sentence, sizeof(sentence), "小智提醒你：你该%s了。", text);
        /* 完整文本直接包含两遍，避免模型将次数说明当成可省略的建议。 */
        snprintf(speech, sizeof(speech), "%s\n%s", sentence, sentence);
        cJSON_AddStringToObject(result, "content", text);
        cJSON_AddStringToObject(result, "speech", speech);
        cJSON_AddStringToObject(result, "reply_instruction",
            "设备计时器已经确认到点。speech 已含两遍完整提醒，按原文连续朗读，句间自然停顿。"
            "不要合并成一遍，也不要额外重复成四遍。不说还没到时间，不重新设置、不追问。"
            "对话历史不能反映现实经过的秒数，不得用刚聊完来推翻设备计时结果。");
    } else {
        cJSON_AddStringToObject(result, "reply_instruction", "当前没有正在播报的到期提醒，不要编造到点事项。");
    }
    XZMCP_LOG(" 查询设备到期提醒：%s", due ? text : "无");
    char *out = cJSON_PrintUnformatted(result);
    cJSON_Delete(result);
    return out;
}

/* 秒数先校验再转换，禁止把 0.5 分钟截成 0 或把越界浮点数转为整数。 */
static int mcp_reminder_seconds(const cJSON *value, int scale)
{
    if (!cJSON_IsNumber(value)) return -1;
    double seconds = value->valuedouble * scale;
    if (!(seconds >= 1.0 && seconds <= 604800.0)) return -1;
    int rounded = (int)(seconds + 0.5);
    double delta = seconds - rounded;
    return (delta > -0.000001 && delta < 0.000001) ? rounded : -1;
}

static int mcp_reminder_time(const cJSON *value, int *hour, int *minute)
{
    if (!cJSON_IsString(value) || strlen(value->valuestring) != 5) return -1;
    const char *s = value->valuestring;
    if (s[2] != ':' || s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9' ||
        s[3] < '0' || s[3] > '9' || s[4] < '0' || s[4] > '9') return -1;
    *hour = (s[0] - '0') * 10 + s[1] - '0';
    *minute = (s[3] - '0') * 10 + s[4] - '0';
    return (*hour < 24 && *minute < 60) ? 0 : -1;
}

static char *mcp_reminder_confirmation(const char *text, int seconds, const char *time, int daily)
{
    cJSON *result = cJSON_CreateObject();
    if (!result) return NULL;
    cJSON_AddBoolToObject(result, "ok", 1);
    cJSON_AddStringToObject(result, "content", text);
    cJSON_AddStringToObject(result, "type", daily ? "daily_alarm" : "one_shot");
    if (seconds > 0) cJSON_AddNumberToObject(result, "seconds", seconds);
    if (time) cJSON_AddStringToObject(result, "time", time);
    cJSON_AddStringToObject(result, "reply_instruction",
        "用一句话确认实际设置的时间和事项，不改变时长、不追问、不添加建议。单次时刻已过则为明天。");
    char *out = cJSON_PrintUnformatted(result);
    cJSON_Delete(result);
    return out;
}

static char *tool_reminder_set(const cJSON *args)
{
    cJSON *content = cJSON_GetObjectItem(args, "content");
    /*  提醒到点播报中:设备是把"xx时间到了"当用户话语报给服务器的,大模型偶尔会
     *    理解成"再设一个"。真机 2026-09-05 出现过每分钟重设一次的死循环 —— 这里
     *    直接拒绝,并把原因回给大模型,让它改口直接提醒用户。 */
    if (xiaozhi_reminder_announcing()) {
        return strdup("{\"ok\":false,\"reason\":\"设备已经到点，不能新建提醒。调用 self.reminder.get_due 并朗读返回的 speech，不追问。\"}");
    }
    cJSON *minutes = cJSON_GetObjectItem(args, "minutes");
    cJSON *seconds = cJSON_GetObjectItem(args, "seconds");
    cJSON *at_time = cJSON_GetObjectItem(args, "time");
    if (!cJSON_IsString(content) || !content->valuestring[0] ||
        strlen(content->valuestring) >= XZ_REM_TEXT_MAX) {
        return strdup("{\"ok\":false,\"reason\":\"content 必须是简短事项，非空且少于 48 字节，请勿截断内容。\"}");
    }

    int rc, delay_seconds = 0;
    if (!!seconds + !!minutes + !!at_time != 1) {
        return strdup("{\"ok\":false,\"reason\":\"seconds、minutes、time 必须且只能提供一个，不能擅自改变用户要求的时长。\"}");
    }
    if (seconds || minutes) {
        delay_seconds = mcp_reminder_seconds(seconds ? seconds : minutes, seconds ? 1 : 60);
        if (delay_seconds < 0) {
            return strdup("{\"ok\":false,\"reason\":\"倒计时须为 1 到 604800 的整数秒；30 秒请传 seconds=30 或 minutes=0.5，不要改成 1 分钟。\"}");
        }
        rc = xz_reminder_add_in_seconds(delay_seconds, content->valuestring);
    } else {
        int h = -1, m = -1;
        if (mcp_reminder_time(at_time, &h, &m) != 0) {
            return strdup("{\"ok\":false,\"reason\":\"time 必须是 00:00 到 23:59 的 HH:MM。\"}");
        }
        rc = xz_reminder_add_at(h, m, content->valuestring);
    }

    if (rc == -2) {
        return strdup("{\"ok\":false,\"reason\":\"设备时间尚未同步，提醒未设置。\"}");
    }
    if (rc != 0) {
        return strdup("{\"ok\":false,\"reason\":\"提醒未设置，请检查任务列表是否已满（最多 8 条）。\"}");
    }
    xiaozhi_reminder_set_notify();   /*  设好了:AI 说完确认语就回待机 */
    return mcp_reminder_confirmation(content->valuestring, delay_seconds,
                                     cJSON_IsString(at_time) ? at_time->valuestring : NULL, 0);
}

/*  每天循环的闹钟(与上面的一次性提醒共用同一张表) */
static char *tool_alarm_set(const cJSON *args)
{
    if (xiaozhi_reminder_announcing()) {
        return strdup("{\"ok\":false,\"reason\":\"设备已经到点，不能新建闹钟。调用 self.reminder.get_due 并朗读返回的 speech，不追问。\"}");
    }
    cJSON *content = cJSON_GetObjectItem(args, "content");
    cJSON *at_time = cJSON_GetObjectItem(args, "time");
    int h = -1, m = -1;
    int rc;

    if (mcp_reminder_time(at_time, &h, &m) != 0 ||
        (content && (!cJSON_IsString(content) || !content->valuestring[0] ||
                     strlen(content->valuestring) >= XZ_REM_TEXT_MAX))) {
        return strdup("{\"ok\":false,\"reason\":\"请提供有效 HH:MM；content 若提供，须非空且少于 48 字节。\"}");
    }
    /* 闹钟内容可以不给,默认就叫"闹钟" */
    rc = xz_reminder_add_daily(h, m,
                               (cJSON_IsString(content) && content->valuestring[0])
                               ? content->valuestring : "闹钟");
    if (rc == -2) {
        return strdup("{\"ok\":false,\"reason\":\"设备时间尚未同步，闹钟未设置。\"}");
    }
    if (rc != 0) {
        return strdup("{\"ok\":false,\"reason\":\"闹钟未设置，请检查任务列表是否已满（最多 8 条）。\"}");
    }
    xiaozhi_reminder_set_notify();   /*  设好了:AI 说完确认语就回待机 */
    return mcp_reminder_confirmation(cJSON_IsString(content) ? content->valuestring : "闹钟",
                                     0, at_time->valuestring, 1);
}

static char *tool_reminder_list(const cJSON *args)
{
    (void)args;
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    int n = xz_reminder_count();
    for (int i = 0; i < n; i++) {
        char text[64];
        int remain = 0, repeat = 0, hh = 0, mm = 0;
        if (xz_reminder_get(i, text, sizeof(text), &remain, &repeat, &hh, &mm) != 0) {
            break;
        }
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "index", i);
        cJSON_AddStringToObject(it, "content", text);
        cJSON_AddNumberToObject(it, "remain_minutes", (remain + 59) / 60);
        cJSON_AddNumberToObject(it, "remain_seconds", remain);
        /* 让模型分得清"响完就没了的提醒"和"每天都会响的闹钟" */
        cJSON_AddStringToObject(it, "type", repeat ? "daily_alarm" : "one_shot");
        if (repeat) {
            char hm[8];
            snprintf(hm, sizeof(hm), "%02d:%02d", hh, mm);
            cJSON_AddStringToObject(it, "daily_time", hm);
        }
        cJSON_AddItemToArray(arr, it);
    }
    cJSON_AddItemToObject(root, "reminders", arr);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;    /* cJSON_Print 也是 malloc 的,调用者统一 free */
}

static char *tool_reminder_cancel(const cJSON *args)
{
    cJSON *idx = cJSON_GetObjectItem(args, "index");
    if (!cJSON_IsNumber(idx)) {
        return NULL;
    }
    /* 模型如果把列表里的 content 一起传回来,就用它做一致性校验;
     * 没传就按老办法只认序号(见 xz_reminder.h 对名次漂移的说明) */
    cJSON *ct = cJSON_GetObjectItem(args, "content");
    const char *expect = cJSON_IsString(ct) ? ct->valuestring : NULL;

    int rc = xz_reminder_cancel(idx->valueint, expect);
    if (rc == -2) {
        return strdup("{\"ok\":false,\"reason\":"
                      "\"list changed, re-list and retry\"}");
    }
    if (rc != 0) {
        return strdup("{\"ok\":false,\"reason\":\"no such reminder index\"}");
    }
    return strdup("{\"ok\":true}");
}

static const xz_reminder_tool_t s_tools[] = {
    {
        "self.reminder.get_due",
        "查询设备已经到点、当前正在播报的提醒。收到计时已到，请查到期提醒并播报、"
        "查询并播报到期提醒或到点播报时，必须先调用本工具。"
        "这不是用户要求提前说话，设备计时器才是到点依据；不能根据上一轮刚设好就认为时间未到。"
        "due=true 时按原文朗读 speech，它已经包含两遍提醒，每遍以小智提醒你：开头。"
        "两遍都要读，句间自然停顿，不合并、不额外重复、不追问，读完回待机。"
        "这是只读查询，不会设置、删除或重置倒计时；due=false 时不得虚构播报。",
        "{\"type\":\"object\",\"properties\":{}}",
        tool_reminder_get_due
    },
    {
        "self.reminder.set",
        "设置一次性提醒或倒计时。seconds、minutes、time 三选一。"
        "30 秒用 seconds=30，半分钟也可用 minutes=0.5；不得擅自改时长。"
        "time 为 HH:MM，已过则明天触发；单次闹钟也用本工具。"
        "content 只写简短事项，如出去吃夜宵，不含提醒我、该、了。"
        "成功后按返回的实际时间用一句话确认，不追加建议或提问；失败不得声称已设置。"
        "收到计时已到、查询并播报到期提醒或到点播报，是设备计时完成通知，"
        "必须调用 self.reminder.get_due 查询并朗读 speech，不得因刚设好就说时间未到。"
        "到点不调用设置工具、不追问；设置成功的确认语不加到点前缀。",
        "{\"type\":\"object\",\"properties\":{"
        "\"content\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":15,\"description\":\"简短事项，如出去吃夜宵\"},"
        "\"seconds\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":604800,\"description\":\"几秒后，秒级倒计时优先使用\"},"
        "\"minutes\":{\"type\":\"number\",\"exclusiveMinimum\":0,\"maximum\":10080,\"description\":\"几分钟后，可用 0.5 表示 30 秒，必须能换算为整数秒\"},"
        "\"time\":{\"type\":\"string\",\"description\":\"单次触发时刻 HH:MM，24 小时制\"}},"
        "\"required\":[\"content\"]}",
        tool_reminder_set
    },
    {
        "self.alarm.set_daily",
        "仅在用户明确要求每天重复时设置每日闹钟。单次闹钟、倒计时用 self.reminder.set。"
        "不能仅因用户说闹钟或叫我起床就设置每天重复。time 为 HH:MM，content 为简短事项。"
        "成功后一句话确认每天的时刻和事项，不追问；到点播报时不能再次设置，"
        "调用 self.reminder.get_due 并完整朗读 speech 中的两遍提醒，每遍使用小智提醒你：前缀。",
        "{\"type\":\"object\",\"properties\":{"
        "\"time\":{\"type\":\"string\",\"description\":\"每日触发时刻 HH:MM\"},"
        "\"content\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":15,\"description\":\"简短事项，如起床\"}},"
        "\"required\":[\"time\"]}",
        tool_alarm_set
    },
    {
        "self.reminder.list",
        "查询提醒和每日闹钟。remain_seconds 是精确剩余秒数，remain_minutes 是向上取整值；"
        "不足一分钟时按秒回答。type 区分 daily_alarm（每日）与 one_shot（单次）。",
        "{\"type\":\"object\",\"properties\":{}}",
        tool_reminder_list
    },
    {
        "self.reminder.cancel",
        "Cancel a pending reminder or daily alarm by its index "
        "(get the index from self.reminder.list first).",
        "{\"type\":\"object\",\"properties\":{\"index\":{\"type\":\"integer\",\"minimum\":0}},\"required\":[\"index\"]}",
        tool_reminder_cancel
    },
};
const xz_reminder_tool_t *xz_reminder_tools(int *count) { *count = sizeof(s_tools) / sizeof(s_tools[0]); return s_tools; }
