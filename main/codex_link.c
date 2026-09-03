/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_link.h"

#include <stdbool.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "codex_bubble.h"
#include "codex_feed.h"
#include "codex_pet.h"
#include "codex_pet_storage.h"
#include "codex_quota_bar.h"
#include "codex_sound.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "class/msc/msc.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_msc.h"
#include "wear_levelling.h"

extern void codex_demo_stop(void);

static const char *TAG = "codex_link";

#define LINE_BUF_SIZE 32768
#define CODEX_LINK_PROTOCOL_VERSION 5
#define CODEX_AVATAR_PROTOCOL_VERSION 2
#define CODEX_USB_TOTAL_LEN \
    (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MSC_DESC_LEN)
#define TX_LINE_MAX_LEN 512  // 不超过 TinyUSB CDC 单次 TX 队列容量
#define TX_QUEUE_DEPTH 8

/* 反向 TX 队列项: 一行 JSON 字符串 (含末尾 '\n'). 不超过 TX_LINE_MAX_LEN. */
typedef struct {
    char line[TX_LINE_MAX_LEN];
    size_t len;
} tx_item_t;

static codex_link_ui_t s_ui = {0};
static TaskHandle_t s_rx_task_handle = NULL;
static volatile bool s_hello_requested = false;
static QueueHandle_t s_tx_queue = NULL;
static wl_handle_t s_driver_disk_wl = WL_INVALID_HANDLE;
/* 每次上电随机, 随 hello 发给上位机: 区分真重启与仅重新打开串口。 */
static uint32_t s_boot_id;
/* 当前会话推理强度 id (来自 session_status / effort_set), 供循环切换定位。 */
static char s_current_effort[16];
/* 上位机已确认写入 config.toml 的强度; 与当前 turn 不同时标签显示 "高→中"。 */
static char s_config_effort[16];
static bool s_effort_pending;
static int64_t s_effort_pending_at_us;
/* 倍速(service_tier=priority)状态与切换待定。 */
static bool s_fast;
static bool s_fast_before;   /* 待定期间的旧值, 失败/超时回退用 */
static bool s_fast_pending;
static int64_t s_fast_pending_at_us;
/* 听写状态: logo 点击后待定, 上位机应答定格; 听写中 logo 红色呼吸。 */
static bool s_dictating;
static bool s_dictation_pending;
static int64_t s_dictation_pending_at_us;
#define CONTROL_PENDING_TIMEOUT_US (15 * 1000 * 1000)
static tinyusb_msc_storage_handle_t s_driver_disk_storage = NULL;

static const tusb_desc_device_t s_usb_device_desc = {
    .bLength = sizeof(s_usb_device_desc),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = 64,
    .idVendor = TINYUSB_ESPRESSIF_VID,
    .idProduct = 0x4001,
    .bcdDevice = 0x0100,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

static const tusb_desc_device_qualifier_t s_usb_qualifier_desc = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = 64,
    .bNumConfigurations = 0x01,
    .bReserved = 0,
};

static const uint8_t s_usb_fs_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, 3, 0, CODEX_USB_TOTAL_LEN,
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(0, 4, 0x81, 8, 0x02, 0x82, 64),
    TUD_MSC_DESCRIPTOR(2, 5, 0x03, 0x83, 64),
};

static const uint8_t s_usb_hs_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, 3, 0, CODEX_USB_TOTAL_LEN,
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(0, 4, 0x81, 8, 0x02, 0x82, 512),
    TUD_MSC_DESCRIPTOR(2, 5, 0x03, 0x83, 512),
};

static const char s_usb_langid[] = {0x09, 0x04};
static const char *s_usb_string_desc[] = {
    s_usb_langid,
    "sila",
    "Codex Pet CDC + Driver Disk",
    "0001",
    "Codex Link",
    "Codex Driver Disk",
};

typedef struct {
    char *body;            /* lv_malloc, 在 cb 中释放 */
    char *title;
    char *bubble_role;
    char *bubble_text;
    char *time_text;
    char *project_icon;
    uint32_t project_color;
    codex_pet_state_t next_state;
    codex_feed_kind_t kind;
    int64_t total_tokens;
    int primary_percent;
    int secondary_percent;
    char *avatar_id;
    char *primary_reset;
    char *secondary_reset;
    char *plan;
    bool plan_known;          /* 事件里带了 plan 字段 (空串表示已登出/未知, 需隐藏徽章) */
    int primary_window_minutes; /* 短窗口时长, 0 = 未知 */
    char *session_model;
    char *session_effort;
    int session_tps_tenths;   /* 输出 token/秒 * 10, 负值 = 未知 */
    bool effort_reply;        /* effort_set 应答 */
    bool effort_ok;
    char *config_effort;      /* config.toml 默认强度, NULL = 事件未携带 */
    int fast_state;           /* -1 未携带, 0 关, 1 开 */
    bool fast_reply;          /* fast_set 应答 */
    bool fast_ok;
    bool dictation_reply;     /* dictation_set 应答 */
    bool dictation_ok;
    bool desktop_synced;      /* 应答携带 desktop=true: Desktop 选择器已实际改变 */
    int dictation_state;      /* -1 未携带, 0 空闲, 1 听写中 */
    bool change_state;
    bool add_card;
    bool show_bubble;
    bool hide_bubble;
    bool stop_demo;
    bool update_usage;
    bool update_session;
    bool update_avatar;
    bool builtin_avatar;
    bool reload_avatar_asset;
} ui_event_t;

/* ui_event_t 用 lv_malloc_zeroed 分配, fast_state 需显式标记为"未携带"。 */
static ui_event_t *new_ui_event(void) {
    ui_event_t *ev = lv_malloc_zeroed(sizeof(*ev));
    if (ev) {
        ev->fast_state = -1;
        ev->dictation_state = -1;
    }
    return ev;
}

static char *dup_lv_text(const char *text) {
    if (!text || !text[0]) return NULL;
    size_t n = strlen(text);
    char *out = lv_malloc(n + 1);
    if (out) memcpy(out, text, n + 1);
    return out;
}

/* 把一行 JSON 入 TX 队列, 由 rx_task 负责实际 USB 发送. 不阻塞调用方. */
static bool enqueue_tx_line(const char *line, size_t len) {
    if (!s_tx_queue || !line || len == 0 || len >= TX_LINE_MAX_LEN) return false;
    tx_item_t item;
    memcpy(item.line, line, len);
    item.line[len] = '\0';
    item.len = len;
    if (xQueueSend(s_tx_queue, &item, 0) != pdTRUE) {
        ESP_LOGW(TAG, "⚠️ TX 队列满, 丢弃: %.40s", line);
        return false;
    }
    if (s_rx_task_handle) xTaskNotifyGive(s_rx_task_handle);
    return true;
}

#define TX_WRITE_RETRIES 3

static void drain_tx_queue(void) {
    if (!s_tx_queue) return;
    tx_item_t item;
    while (xQueueReceive(s_tx_queue, &item, 0) == pdTRUE) {
        size_t sent = 0;
        for (int attempt = 0; attempt < TX_WRITE_RETRIES && sent < item.len; ++attempt) {
            size_t queued = tinyusb_cdcacm_write_queue(
                TINYUSB_CDC_ACM_0, (const uint8_t *)item.line + sent, item.len - sent);
            sent += queued;
            // 非阻塞 flush, 让 TinyUSB 尽快把 FIFO 交给主机
            tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
            if (sent < item.len) vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (sent < item.len) {
            /* 主机没在读或 FIFO 满: 剩余字节放回队首, 下次唤醒继续, 绝不丢半条命令 */
            tx_item_t rest;
            rest.len = item.len - sent;
            memcpy(rest.line, item.line + sent, rest.len);
            rest.line[rest.len] = '\0';
            if (xQueueSendToFront(s_tx_queue, &rest, 0) != pdTRUE) {
                ESP_LOGW(TAG, "⚠️ TX 剩余 %u 字节回队失败, 命令丢失: %.40s",
                         (unsigned)rest.len, item.line);
            } else {
                ESP_LOGW(TAG, "⚠️ TX 写入不完整 %u/%u, 剩余已回队",
                         (unsigned)sent, (unsigned)item.len);
            }
            return;  /* 等下一次 notify/200ms 轮询再试, 避免忙等 */
        }
    }
}

/* 百分比协议: 0-100 为真实剩余比例 (0 = 已耗尽), 负值 = 未知 (上位机
 * 无快照时省略字段或发 -1). 两端共用这一定义, 不再用 0 兼作未知. */
#define PERCENT_UNKNOWN (-1)

static int clamp_percent(int value) {
    if (value < 0) return 0;
    if (value > 100) return 100;
    return value;
}

static void format_grouped_i64(int64_t value, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (value < 0) value = 0;

    char raw[32];
    snprintf(raw, sizeof(raw), "%" PRId64, value);
    size_t len = strlen(raw);
    size_t commas = len > 0 ? (len - 1) / 3 : 0;
    size_t need = len + commas + 1;
    if (need > out_size) {
        snprintf(out, out_size, "%" PRId64, value);
        return;
    }

    size_t ri = len;
    size_t oi = need - 1;
    out[oi--] = '\0';
    int group = 0;
    while (ri > 0) {
        if (group == 3) {
            out[oi--] = ',';
            group = 0;
        }
        out[oi--] = raw[--ri];
        group++;
    }
}

static void format_tokens(int64_t value, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (value < 0) value = 0;

    if (value < 100000000LL) {
        int64_t tenths = (value + 50000LL) / 100000LL;
        snprintf(out, out_size, "%" PRId64 ".%" PRId64 "M",
                 tenths / 10, tenths % 10);
        return;
    }

    int64_t millions = (value + 500000LL) / 1000000LL;
    char grouped[24];
    format_grouped_i64(millions, grouped, sizeof(grouped));
    snprintf(out, out_size, "%sM", grouped);
}

static int weekly_percent_from_raw(int primary_percent,
                                   int secondary_percent) {
    return secondary_percent >= 0 ? secondary_percent : primary_percent;
}

static const char *weekly_reset_from_raw(const ui_event_t *ev) {
    return ev->secondary_percent >= 0 ? ev->secondary_reset : ev->primary_reset;
}

/* 订阅套餐 ID 映射为徽章文案, 未知套餐原样显示。 */
static const char *plan_display_name(const char *plan) {
    if (!plan || !plan[0]) return "";
    if (strcmp(plan, "plus") == 0) return "Plus";
    if (strcmp(plan, "pro") == 0) return "Pro";
    if (strcmp(plan, "prolite") == 0) return "Pro";
    if (strcmp(plan, "free") == 0) return "Free";
    if (strcmp(plan, "team") == 0) return "Team";
    if (strcmp(plan, "business") == 0) return "Business";
    if (strcmp(plan, "enterprise") == 0) return "Enterprise";
    if (strcmp(plan, "edu") == 0) return "Edu";
    return plan;
}

static void update_usage(const ui_event_t *ev) {
    if (!ev->update_usage) return;

    char tokens[24];
    format_tokens(ev->total_tokens, tokens, sizeof(tokens));
    if (s_ui.token_total_label) {
        lv_label_set_text(s_ui.token_total_label, tokens);
    }

    /* 一周额度优先取 secondary；单窗口账号的周额度落在 primary。 */
    int weekly_raw = weekly_percent_from_raw(ev->primary_percent,
                                             ev->secondary_percent);
    const char *weekly_reset = weekly_reset_from_raw(ev);
    if (weekly_raw >= 0) {
        int weekly = clamp_percent(weekly_raw);
        if (s_ui.weekly_quota_bar) {
            codex_quota_bar_set_value(s_ui.weekly_quota_bar, weekly);
        }
        if (s_ui.weekly_quota_label) {
            lv_label_set_text_fmt(s_ui.weekly_quota_label, "%d%%", weekly);
        }
        if (s_ui.weekly_reset_label && weekly_reset) {
            lv_label_set_text(s_ui.weekly_reset_label, weekly_reset);
        }
    }

    /* 双窗口才有 5 小时额度: primary=5小时, secondary=1周。单窗口时隐藏,
     * 让周额度格独占整行。 */
    bool five_known = ev->primary_percent >= 0 && ev->secondary_percent >= 0;
    static bool s_dual_layout;
    if (s_ui.set_dual_quota && five_known != s_dual_layout) {
        s_dual_layout = five_known;
        s_ui.set_dual_quota(five_known);
    }
    if (s_ui.five_quota_cell) {
        if (five_known) {
            int five = clamp_percent(ev->primary_percent);
            lv_obj_clear_flag(s_ui.five_quota_cell, LV_OBJ_FLAG_HIDDEN);
            if (s_ui.five_quota_bar) {
                codex_quota_bar_set_value(s_ui.five_quota_bar, five);
            }
            if (s_ui.five_quota_label) {
                lv_label_set_text_fmt(s_ui.five_quota_label, "%d%%", five);
            }
            if (s_ui.five_reset_label && ev->primary_reset) {
                lv_label_set_text(s_ui.five_reset_label, ev->primary_reset);
            }
        } else {
            lv_obj_add_flag(s_ui.five_quota_cell, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (s_ui.five_caption_label && five_known && ev->primary_window_minutes > 0) {
        int minutes = ev->primary_window_minutes;
        if (minutes % 60 == 0) {
            lv_label_set_text_fmt(s_ui.five_caption_label, "%d 小时剩余",
                                  minutes / 60);
        } else {
            lv_label_set_text_fmt(s_ui.five_caption_label, "%d 分钟剩余",
                                  minutes);
        }
    }

    /* 带 plan 字段才动徽章: 非空显示, 空串(登出/未知)隐藏, 没带则保持不变。 */
    if (s_ui.plan_label && ev->plan_known) {
        lv_obj_t *chip = lv_obj_get_parent(s_ui.plan_label);
        if (ev->plan && ev->plan[0]) {
            lv_label_set_text(s_ui.plan_label, plan_display_name(ev->plan));
            lv_obj_clear_flag(chip, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(chip, LV_OBJ_FLAG_HIDDEN);
        }
    }
    ESP_LOGI(TAG, "📊 用量 UI 已刷新 total=%s weekly=%d%%/%s five=%d%%/%s plan=%s",
             tokens, weekly_raw, weekly_reset ? weekly_reset : "--",
             five_known ? ev->primary_percent : -1,
             five_known && ev->primary_reset ? ev->primary_reset : "--",
             ev->plan && ev->plan[0] ? ev->plan : "--");
}

/* 推理强度统一成短标签, 免得 "medium" 把 88px 的 label 挤成省略号。 */
static const char *effort_label(const char *effort) {
    if (!effort || !effort[0]) return "--";
    if (strcmp(effort, "minimal") == 0) return "最低";
    if (strcmp(effort, "low") == 0) return "低";
    if (strcmp(effort, "medium") == 0) return "中";
    if (strcmp(effort, "high") == 0) return "高";
    if (strcmp(effort, "xhigh") == 0 || strcmp(effort, "ultra") == 0 ||
        strcmp(effort, "max") == 0) {
        return "Ultra";
    }
    return effort;
}

/* 屏幕上展示的强度: 优先 Desktop 选择器/config 里的默认值 (点击后立即生效),
 * 没有时退回当前 turn 的值。 */
static const char *preferred_effort(void) {
    return s_config_effort[0] ? s_config_effort : s_current_effort;
}

/* "gpt-5.6-sol" -> "5.6-Sol": 去掉 gpt- 前缀, 其余段首字母大写, 保留连字符。 */
static void format_model_name(const char *model, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!model || !model[0] || strcmp(model, "--") == 0) {
        strlcpy(out, "--", out_size);
        return;
    }
    const char *p = model;
    if (strncmp(p, "gpt-", 4) == 0) p += 4;
    size_t n = 0;
    bool word_start = true;
    for (; *p && n + 1 < out_size; ++p) {
        char c = *p;
        if (c == '-' || c == '_') {
            out[n++] = '-';
            word_start = true;
            continue;
        }
        if (word_start && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        out[n++] = c;
        word_start = false;
    }
    out[n] = '\0';
}

/* 能量档位 = 展示强度在 minimal..xhigh 里的序号 (0..4), 驱动额度条动效。 */
static int energy_level(void) {
    /* 新版 Codex 把第 5 档报成 ultra (还有 max), 旧版是 xhigh, 都算最高档 */
    static const char *const ORDER[] = {"minimal", "low", "medium", "high", "xhigh"};
    const char *effort = preferred_effort();
    if (strcmp(effort, "ultra") == 0 || strcmp(effort, "max") == 0) return 4;
    for (int i = 0; i < 5; ++i) {
        if (strcmp(effort, ORDER[i]) == 0) return i;
    }
    return 0;
}

/* 额度条动效 = 能量档位 (强度) + 倍速: 强度越高越快, Ultra 狂暴配色。 */
static void apply_energy(void) {
    int level = energy_level();
    if (s_ui.weekly_quota_bar) codex_quota_bar_set_energy(s_ui.weekly_quota_bar, level, s_fast);
    if (s_ui.five_quota_bar) codex_quota_bar_set_energy(s_ui.five_quota_bar, level, s_fast);
}

/* 闪电图标: 开启琥珀, 关闭灰, 待定淡黄。 */
static void refresh_fast_label(void) {
    if (!s_ui.fast_icon) return;
    uint32_t color = s_fast_pending ? 0xFBBF24 : (s_fast ? 0xF59E0B : 0x94A3B8);
    lv_obj_set_style_image_recolor(s_ui.fast_icon, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(s_ui.fast_icon, LV_OPA_COVER, 0);
}

/* 强度标签只显示档位本身 (最低/低/中/高/Ultra), 待定时加省略号。 */
static void refresh_effort_label(void) {
    if (!s_ui.session_effort_label) return;
    lv_label_set_text_fmt(s_ui.session_effort_label, "%s%s",
                          effort_label(preferred_effort()),
                          s_effort_pending ? "…" : "");
}

static void update_session(const ui_event_t *ev) {
    if (!ev->update_session) return;

    if (s_ui.session_model_label && ev->session_model) {
        char shown[40];
        format_model_name(ev->session_model, shown, sizeof(shown));
        lv_label_set_text(s_ui.session_model_label, shown);
    }
    if (ev->session_effort) {
        strlcpy(s_current_effort, ev->session_effort, sizeof(s_current_effort));
    } else {
        s_current_effort[0] = '\0';
    }
    if (ev->config_effort) {
        /* Desktop 改选择器时会写 config.toml, 上位机镜像过来, 箭头逻辑同样适用 */
        strlcpy(s_config_effort, ev->config_effort, sizeof(s_config_effort));
    }
    if (!s_effort_pending) refresh_effort_label();
    if (ev->fast_state >= 0 && !s_fast_pending) {
        s_fast = ev->fast_state == 1;
        refresh_fast_label();
    }
    apply_energy();
    if (ev->session_tps_tenths >= 0) {
        ESP_LOGI(TAG, "📝 会话状态已刷新 model=%s effort=%s tps=%d.%d",
                 ev->session_model ? ev->session_model : "--",
                 effort_label(ev->session_effort),
                 ev->session_tps_tenths / 10, ev->session_tps_tenths % 10);
    } else {
        ESP_LOGI(TAG, "📝 会话状态已刷新 model=%s effort=%s tps=未知",
                 ev->session_model ? ev->session_model : "--",
                 effort_label(ev->session_effort));
    }
}

static void update_effort_reply(const ui_event_t *ev) {
    if (!ev->effort_reply) return;
    s_effort_pending = false;
    if (ev->effort_ok && ev->session_effort && ev->session_effort[0]) {
        strlcpy(s_config_effort, ev->session_effort, sizeof(s_config_effort));
        codex_sound_play(CODEX_SOUND_SUCCESS);
        ESP_LOGI(TAG, "⚙️ 推理强度已切换: %s (Desktop %s, 当前 turn=%s)",
                 s_config_effort, ev->desktop_synced ? "已同步" : "未运行/未同步",
                 s_current_effort[0] ? s_current_effort : "--");
    } else {
        codex_sound_play(CODEX_SOUND_ERROR);
        ESP_LOGW(TAG, "⚠️ 推理强度切换失败, 回退到 %s",
                 s_current_effort[0] ? s_current_effort : "--");
    }
    refresh_effort_label();
    apply_energy();
}

static void logo_pulse_cb(void *var, int32_t v) {
    lv_obj_set_style_image_recolor_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

/* 听写中: logo 染红并在 30%~85% 透明度间呼吸; 结束: 去掉染色。 */
static void refresh_logo_dictation(void) {
    lv_obj_t *logo = s_ui.logo_icon;
    if (!logo) return;
    lv_anim_delete(logo, logo_pulse_cb);
    if (s_dictating || s_dictation_pending) {
        lv_obj_set_style_image_recolor(logo, lv_color_hex(s_dictating ? 0xEF4444 : 0xF59E0B), 0);
        lv_obj_set_style_image_recolor_opa(logo, LV_OPA_60, 0);
        if (s_dictating) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, logo);
            lv_anim_set_exec_cb(&a, logo_pulse_cb);
            lv_anim_set_values(&a, LV_OPA_30, 217);
            lv_anim_set_duration(&a, 700);
            lv_anim_set_playback_duration(&a, 700);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
            lv_anim_start(&a);
        }
    } else {
        lv_obj_set_style_image_recolor_opa(logo, LV_OPA_TRANSP, 0);
    }
}

static void update_dictation_reply(const ui_event_t *ev) {
    if (!ev->dictation_reply) return;
    s_dictation_pending = false;
    if (ev->dictation_ok && ev->dictation_state >= 0) {
        s_dictating = ev->dictation_state == 1;
        codex_sound_play(s_dictating ? CODEX_SOUND_CONNECT : CODEX_SOUND_SUCCESS);
        ESP_LOGI(TAG, "⚙️ 听写%s", s_dictating ? "已开始" : "已结束(转录并发送)");
    } else {
        codex_sound_play(CODEX_SOUND_ERROR);
        ESP_LOGW(TAG, "⚠️ 听写切换失败");
    }
    refresh_logo_dictation();
}

static void update_fast_reply(const ui_event_t *ev) {
    if (!ev->fast_reply) return;
    s_fast_pending = false;
    if (ev->fast_ok && ev->fast_state >= 0) {
        s_fast = ev->fast_state == 1;
        codex_sound_play(CODEX_SOUND_SUCCESS);
        ESP_LOGI(TAG, "⚙️ 倍速已切换: %s", s_fast ? "1.5" : "1.0");
    } else {
        s_fast = s_fast_before;
        codex_sound_play(CODEX_SOUND_ERROR);
        ESP_LOGW(TAG, "⚠️ 倍速切换失败, 回退到 %s", s_fast ? "1.5" : "1.0");
    }
    apply_energy();
    refresh_fast_label();
}

static void update_avatar(const ui_event_t *ev) {
    if (ev->reload_avatar_asset && s_ui.pet) {
        if (!codex_pet_reload_external(s_ui.pet)) {
            ESP_LOGE(TAG, "❌ 新宠物素材热加载失败");
        }
        return;
    }
    if (!ev->update_avatar || !s_ui.pet || !ev->avatar_id) return;
    bool updated = false;
    if (ev->builtin_avatar) {
        codex_pet_avatar_t avatar;
        updated = codex_pet_avatar_from_id(ev->avatar_id, &avatar) &&
                  codex_pet_set_avatar(s_ui.pet, avatar);
    } else {
        updated = codex_pet_set_avatar_by_id(s_ui.pet, ev->avatar_id);
    }
    if (!updated) {
        ESP_LOGW(TAG, "⚠️ 不支持的宠物形象: %s", ev->avatar_id);
    }
}

static void free_ui_event(ui_event_t *ev) {
    if (!ev) return;
    if (ev->body) lv_free(ev->body);
    if (ev->title) lv_free(ev->title);
    if (ev->bubble_role) lv_free(ev->bubble_role);
    if (ev->bubble_text) lv_free(ev->bubble_text);
    if (ev->avatar_id) lv_free(ev->avatar_id);
    if (ev->time_text) lv_free(ev->time_text);
    if (ev->project_icon) lv_free(ev->project_icon);
    if (ev->primary_reset) lv_free(ev->primary_reset);
    if (ev->secondary_reset) lv_free(ev->secondary_reset);
    if (ev->plan) lv_free(ev->plan);
    if (ev->session_model) lv_free(ev->session_model);
    if (ev->session_effort) lv_free(ev->session_effort);
    if (ev->config_effort) lv_free(ev->config_effort);
    lv_free(ev);
}

static void apply_ui_event(void *arg) {
    ui_event_t *ev = arg;
    if (!ev) return;

    if (ev->stop_demo) codex_demo_stop();
    /* 语音转文字发出后 Desktop 会产生 user_message/task_started; 即使听写应答
     * 丢失或判定失败, 这里也把 logo 的听写呼吸收掉, 不会一直闪。 */
    if (s_dictating && ev->add_card == false && ev->change_state &&
        (ev->kind == CODEX_FEED_USER || ev->kind == CODEX_FEED_TASK_START)) {
        s_dictating = false;
        s_dictation_pending = false;
        refresh_logo_dictation();
        ESP_LOGI(TAG, "⚙️ 检测到新消息发出, 听写呼吸结束");
    }
    update_usage(ev);
    update_session(ev);
    update_effort_reply(ev);
    update_fast_reply(ev);
    update_dictation_reply(ev);
    update_avatar(ev);

    if (ev->change_state && s_ui.pet) {
        codex_pet_set_state(s_ui.pet, ev->next_state);
    }
    if (ev->add_card && s_ui.feed) {
        codex_feed_add_project(s_ui.feed, ev->kind, ev->title,
                               ev->body, ev->time_text,
                               ev->project_icon, ev->project_color);
    }
    if (ev->show_bubble && s_ui.bubble) {
        codex_bubble_show(s_ui.bubble, ev->bubble_role, ev->bubble_text);
    } else if (ev->hide_bubble && s_ui.bubble) {
        codex_bubble_hide(s_ui.bubble);
    }

    free_ui_event(ev);
}

/* 从 codex_rx 任务投递到 LVGL 任务. lv_async_call 会向 LVGL 全局 timer
 * 链表插入节点, 与 LVGL 任务的 lv_timer_handler 并发, 必须持 LVGL 锁. */
static void post_event_async(ui_event_t *ev, const char *what) {
    lvgl_port_lock(0);
    lv_result_t res = lv_async_call(apply_ui_event, ev);
    lvgl_port_unlock();
    if (res != LV_RESULT_OK) {
        ESP_LOGW(TAG, "⚠️ %s 异步事件投递失败", what);
        free_ui_event(ev);
    }
}

/* 状态卡 UI 已下线, post_ui_event 现在只负责: 宠物状态 / 消息卡 / 气泡 / 项目色. */
static void post_ui_event(codex_feed_kind_t kind, const char *title,
                          const char *text, bool add_card,
                          bool change_state, codex_pet_state_t st,
                          const char *bubble_role,
                          const char *bubble_text,
                          const char *time_text,
                          const char *project_icon,
                          uint32_t project_color) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ UI 事件内存分配失败");
        return;
    }

    ev->body = dup_lv_text(text);
    ev->title = dup_lv_text(title);
    ev->kind = kind;
    ev->add_card = add_card;
    ev->change_state = change_state;
    ev->next_state = st;
    ev->bubble_role = dup_lv_text(bubble_role ? bubble_role : "system");
    ev->time_text = dup_lv_text(time_text);
    ev->project_icon = dup_lv_text(project_icon);
    ev->project_color = project_color;
    /* 气泡作为持久状态牌使用: 有新状态就替换, 不因普通状态流转自动隐藏。 */
    const char *bt = bubble_text && bubble_text[0] ? bubble_text : text;
    ev->bubble_text = dup_lv_text(bt);
    ev->show_bubble = change_state && ev->bubble_text && ev->bubble_text[0];
    ev->hide_bubble = false;
    ev->stop_demo = add_card || change_state;

    post_event_async(ev, "UI");
}

/* 只更新气泡, 不切宠物状态、不创建消息卡 (伪打字机增量帧). */
static void post_bubble_event(const char *role, const char *text) {
    if (!text || !text[0]) return;
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ 气泡事件内存分配失败");
        return;
    }
    /* role 指向 cJSON 树内部, handle_line 返回前会被释放, 必须复制 */
    ev->bubble_role = dup_lv_text(role ? role : "thinking");
    ev->bubble_text = dup_lv_text(text);
    ev->show_bubble = ev->bubble_text != NULL;
    // kind/change_state/add_card 等保持 0/false, apply_ui_event 只走 bubble 分支

    post_event_async(ev, "气泡");
}

static void post_avatar_event(const char *avatar_id, bool builtin) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ 宠物形象事件内存分配失败");
        return;
    }

    ev->avatar_id = dup_lv_text(avatar_id);
    ev->kind = CODEX_FEED_TASK_DONE;
    ev->update_avatar = true;
    ev->builtin_avatar = builtin;
    ev->stop_demo = true;
    ESP_LOGI(TAG, "🖼️ 同步宠物形象 avatar=%s source=%s",
             avatar_id ? avatar_id : "(空)", builtin ? "builtin" : "dynamic");

    post_event_async(ev, "宠物形象");
}

static void post_avatar_reload_event(void) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ 宠物素材热加载事件内存分配失败");
        return;
    }
    ev->reload_avatar_asset = true;
    ev->stop_demo = true;
    post_event_async(ev, "宠物素材热加载");
}

static void send_avatar_reply(const char *type, bool ok, esp_err_t err) {
    char line[TX_LINE_MAX_LEN];
    int n = snprintf(line, sizeof(line),
                     "{\"type\":\"%s\",\"ok\":%s,\"error\":\"%s\"}\n",
                     type, ok ? "true" : "false",
                     ok ? "" : esp_err_to_name(err));
    if (n > 0 && (size_t)n < sizeof(line)) {
        enqueue_tx_line(line, (size_t)n);
    }
}

static void send_avatar_status(void) {
    codex_pet_storage_status_t status;
    codex_pet_storage_get_status(&status);
    char slots[2][192];
    for (int slot = 0; slot < 2; ++slot) {
        if (!status.slots[slot].available) {
            snprintf(slots[slot], sizeof(slots[slot]), "null");
            continue;
        }
        snprintf(slots[slot], sizeof(slots[slot]),
                 "{\"s\":%d,\"a\":\"%s\",\"h\":\"%s\","
                 "\"z\":%u,\"g\":%u}",
                 slot, status.slots[slot].avatar_id,
                 status.slots[slot].sha256,
                 (unsigned)status.slots[slot].size,
                 (unsigned)status.slots[slot].generation);
    }
    char line[TX_LINE_MAX_LEN];
    int n = snprintf(
        line, sizeof(line),
        "{\"type\":\"avatar_status\",\"proto\":%d,\"active\":%d,"
        "\"receiving\":%s,\"received\":%u,\"expected\":%u,"
        "\"slots\":[%s,%s]}\n",
        CODEX_AVATAR_PROTOCOL_VERSION, status.active_slot,
        status.receiving ? "true" : "false",
        (unsigned)status.received_size, (unsigned)status.expected_size,
        slots[0], slots[1]);
    if (n > 0 && (size_t)n < sizeof(line)) {
        enqueue_tx_line(line, (size_t)n);
    }
}

static void post_usage_event(int64_t total_tokens, int primary_percent,
                             int secondary_percent,
                             const char *primary_reset,
                             const char *secondary_reset,
                             const char *plan, bool plan_known,
                             int primary_window_minutes) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ Token 事件内存分配失败");
        return;
    }

    ev->kind = CODEX_FEED_TASK_DONE;
    ev->total_tokens = total_tokens;
    ev->primary_percent = primary_percent;
    ev->secondary_percent = secondary_percent;
    ev->primary_reset = dup_lv_text(primary_reset ? primary_reset : "--");
    ev->secondary_reset = dup_lv_text(secondary_reset ? secondary_reset : "--");
    ev->plan = dup_lv_text(plan);
    ev->plan_known = plan_known;
    ev->primary_window_minutes = primary_window_minutes;
    ev->update_usage = true;
    ESP_LOGI(TAG, "📊 用量同步 total=%" PRId64 " primary=%d%%/%s secondary=%d%%/%s",
             total_tokens, primary_percent, primary_reset ? primary_reset : "--",
             secondary_percent, secondary_reset ? secondary_reset : "--");

    post_event_async(ev, "Token");
}

static void post_session_event(const char *model, const char *effort,
                               int tps_tenths, const char *config_effort,
                               int fast_state) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ 会话状态事件内存分配失败");
        return;
    }

    ev->kind = CODEX_FEED_TASK_DONE;
    ev->session_model = dup_lv_text(model && model[0] ? model : "--");
    ev->session_effort = dup_lv_text(effort);
    ev->session_tps_tenths = tps_tenths;
    ev->config_effort = dup_lv_text(config_effort);
    ev->fast_state = fast_state;
    ev->update_session = true;
    ESP_LOGI(TAG, "📝 会话状态同步 model=%s effort=%s tps_tenths=%d",
             model ? model : "--", effort ? effort : "--", tps_tenths);

    post_event_async(ev, "会话状态");
}

static void post_effort_reply_event(const char *effort, bool ok, bool desktop_synced) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ 强度应答事件内存分配失败");
        return;
    }
    ev->kind = CODEX_FEED_TASK_DONE;
    ev->session_effort = dup_lv_text(effort);
    ev->effort_reply = true;
    ev->effort_ok = ok;
    ev->desktop_synced = desktop_synced;
    post_event_async(ev, "强度应答");
}

static void post_dictation_reply_event(bool ok, int state) {
    ui_event_t *ev = new_ui_event();
    if (!ev) return;
    ev->kind = CODEX_FEED_TASK_DONE;
    ev->dictation_reply = true;
    ev->dictation_ok = ok;
    ev->dictation_state = state;
    post_event_async(ev, "听写应答");
}

static void post_fast_reply_event(bool ok, int fast_state) {
    ui_event_t *ev = new_ui_event();
    if (!ev) {
        ESP_LOGE(TAG, "❌ 倍速应答事件内存分配失败");
        return;
    }
    ev->kind = CODEX_FEED_TASK_DONE;
    ev->fast_reply = true;
    ev->fast_ok = ok;
    ev->fast_state = fast_state;
    post_event_async(ev, "倍速应答");
}

/* JSON 布尔: true/false -> 1/0, 缺失或非布尔 -> fallback。 */
static int json_bool_or(const cJSON *root, const char *name, int fallback) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    if (cJSON_IsTrue(item)) return 1;
    if (cJSON_IsFalse(item)) return 0;
    return fallback;
}

static int json_number_or(const cJSON *root, const char *name, int fallback) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

static int64_t json_i64_or(const cJSON *root, const char *name, int64_t fallback) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsNumber(item) ? (int64_t)item->valuedouble : fallback;
}

static uint32_t json_color_or(const cJSON *root, const char *name,
                              uint32_t fallback) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    if (cJSON_IsNumber(item)) {
        return (uint32_t)item->valuedouble & 0xFFFFFFu;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        const char *s = item->valuestring;
        if (s[0] == '#') s++;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        unsigned value = 0;
        if (sscanf(s, "%x", &value) == 1) {
            return value & 0xFFFFFFu;
        }
    }
    return fallback;
}

static const char *json_string_or(const cJSON *root, const char *name,
                                  const char *fallback) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsString(item) ? item->valuestring : fallback;
}

static void play_quota_alert_if_needed(int primary_percent,
                                       int secondary_percent) {
    /* 0% (彻底耗尽) 也要提醒; 未知用负值表示, 不会误触发 */
    int weekly_percent = weekly_percent_from_raw(primary_percent,
                                                  secondary_percent);
    if (weekly_percent >= 0 && weekly_percent <= 20) {
        codex_sound_play(CODEX_SOUND_LOW_QUOTA);
    }
}

static void handle_line(const char *line) {
    cJSON *root = cJSON_Parse(line);
    if (!root) {
        ESP_LOGW(TAG, "⚠️ JSON 解析失败: %.80s", line);
        return;
    }

    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    const cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "text");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "v");
    const char *t = cJSON_IsString(type) ? type->valuestring : "";
    const char *msg = cJSON_IsString(text) ? text->valuestring : NULL;
    const char *time_text = json_string_or(root, "time", NULL);
    const char *project = json_string_or(root, "project", NULL);
    const char *project_icon = json_string_or(root, "project_icon", NULL);
    uint32_t project_color = json_color_or(root, "project_color", 0);
    bool has_usage_snapshot = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(root, "total_tokens"));
    if (cJSON_IsNumber(version) && version->valueint != CODEX_LINK_PROTOCOL_VERSION) {
        ESP_LOGW(TAG, "⚠️ 协议版本不匹配: PC=%d 板端=%d",
                 version->valueint, CODEX_LINK_PROTOCOL_VERSION);
        codex_sound_play(CODEX_SOUND_ERROR);
        // 反向告警: PC 端 GUI 可据此提示用户刷固件 / 更新上位机
        char line[TX_LINE_MAX_LEN];
        int n = snprintf(line, sizeof(line),
                         "{\"type\":\"version_mismatch\",\"v\":%d,"
                         "\"board_v\":%d,\"pc_v\":%d}\n",
                         CODEX_LINK_PROTOCOL_VERSION,
                         CODEX_LINK_PROTOCOL_VERSION, version->valueint);
        if (n > 0 && (size_t)n < sizeof(line)) {
            enqueue_tx_line(line, (size_t)n);
        }
    }
    ESP_LOGI(TAG, "📡 收到事件 type=%s text=%.40s", t, msg ? msg : "(空)");
    /* 用量快照统一在这里处理: 既覆盖随事件附带的快照, 也覆盖纯 token_count */
    if (has_usage_snapshot || strcmp(t, "token_count") == 0) {
        int primary_percent =
            json_number_or(root, "primary_percent", PERCENT_UNKNOWN);
        int secondary_percent =
            json_number_or(root, "secondary_percent", PERCENT_UNKNOWN);
        const cJSON *plan_item = cJSON_GetObjectItemCaseSensitive(root, "plan");
        post_usage_event(json_i64_or(root, "total_tokens", 0),
                         primary_percent,
                         secondary_percent,
                         json_string_or(root, "primary_reset", "--"),
                         json_string_or(root, "secondary_reset", "--"),
                         json_string_or(root, "plan", NULL),
                         cJSON_IsString(plan_item),
                         json_number_or(root, "primary_window_minutes", 0));
        play_quota_alert_if_needed(primary_percent, secondary_percent);
    }

    if (strcmp(t, "user_message") == 0) {
        post_ui_event(CODEX_FEED_USER, "你", msg, false, true,
                      CODEX_PET_STATE_WAITING, "user",
                      "等待回复", time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "agent_message") == 0) {
        codex_sound_play(CODEX_SOUND_MESSAGE);
        post_ui_event(CODEX_FEED_AGENT,
                      project && project[0] ? project : "Codex",
                      msg, true, true,
                      CODEX_PET_STATE_REVIEW, "agent",
                      "Codex 已返回回复", time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "reasoning") == 0) {
        codex_sound_play(CODEX_SOUND_WORKING);
        const char *body = msg ? msg : "正在思考";
        post_ui_event(CODEX_FEED_AGENT, "思考",
                      body, false, true,
                      CODEX_PET_STATE_WAITING, "thinking",
                      body, time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "function_call") == 0) {
        codex_sound_play(CODEX_SOUND_WORKING);
        const char *body = msg ? msg : "正在运行";
        post_ui_event(CODEX_FEED_TOOL, "工具",
                      body, false, true,
                      CODEX_PET_STATE_RUNNING, "thinking",
                      body, time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "tool_result") == 0) {
        post_ui_event(CODEX_FEED_TOOL, "工具返回",
                      msg ? msg : "工具已返回结果", false, true,
                      CODEX_PET_STATE_REVIEW, "system",
                      "正在整理结果", time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "task_started") == 0) {
        codex_sound_play(CODEX_SOUND_WORKING);
        post_ui_event(CODEX_FEED_TASK_START, "任务", "新任务已开始",
                      false, true, CODEX_PET_STATE_WAVING, "system",
                      "正在准备", time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "task_complete") == 0) {
        codex_sound_play(CODEX_SOUND_SUCCESS);
        post_ui_event(CODEX_FEED_TASK_DONE, "完成", "任务已完成",
                      false, true, CODEX_PET_STATE_JUMPING, "system",
                      "已完成", time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "failed") == 0) {
        codex_sound_play(CODEX_SOUND_ERROR);
        post_ui_event(CODEX_FEED_FAILED, "出错",
                      msg ? msg : "任务执行失败", false, true,
                      CODEX_PET_STATE_FAILED, "system",
                      "请查看电脑端日志", time_text,
                      project_icon, project_color);
    } else if (strcmp(t, "token_count") == 0) {
        // 用量快照已在上方统一处理
    } else if (strcmp(t, "dictation_set") == 0) {
        post_dictation_reply_event(json_bool_or(root, "ok", 0) == 1,
                                   json_bool_or(root, "on", -1));
    } else if (strcmp(t, "fast_set") == 0) {
        post_fast_reply_event(json_bool_or(root, "ok", 0) == 1,
                              json_bool_or(root, "on", -1));
    } else if (strcmp(t, "effort_set") == 0) {
        const cJSON *ok = cJSON_GetObjectItemCaseSensitive(root, "ok");
        post_effort_reply_event(json_string_or(root, "effort", ""),
                                cJSON_IsTrue(ok),
                                json_bool_or(root, "desktop", 0) == 1);
    } else if (strcmp(t, "session_status") == 0) {
        /* tps 用一位小数传输, 板端不做浮点格式化。 */
        post_session_event(json_string_or(root, "model", NULL),
                           json_string_or(root, "effort", NULL),
                           json_number_or(root, "tps_tenths", -1),
                           json_string_or(root, "config_effort", NULL),
                           json_bool_or(root, "fast", -1));
    } else if (strcmp(t, "pet_avatar") == 0) {
        codex_sound_play(CODEX_SOUND_AVATAR);
        post_avatar_event(
            json_string_or(root, "avatar", "codex"),
            strcmp(json_string_or(root, "source", "dynamic"), "builtin") == 0);
    } else if (strcmp(t, "avatar_status") == 0) {
        send_avatar_status();
    } else if (strcmp(t, "avatar_begin") == 0) {
        if (codex_pet_storage_is_receiving()) {
            codex_pet_storage_abort();
        }
        int64_t size = json_i64_or(root, "size", 0);
        esp_err_t err = size > 0
                            ? codex_pet_storage_begin(
                                  (size_t)size,
                                  json_string_or(root, "avatar", ""),
                                  json_string_or(root, "sha256", ""))
                            : ESP_ERR_INVALID_ARG;
        send_avatar_reply("avatar_ready", err == ESP_OK, err);
    } else if (strcmp(t, "avatar_commit") == 0) {
        esp_err_t err = codex_pet_storage_commit();
        send_avatar_reply("avatar_committed", err == ESP_OK, err);
        if (err == ESP_OK) {
            codex_sound_play(CODEX_SOUND_AVATAR);
            post_avatar_reload_event();
        } else {
            codex_pet_storage_abort();
        }
    } else if (strcmp(t, "avatar_activate") == 0) {
        int64_t slot = json_i64_or(root, "slot", -1);
        esp_err_t err = codex_pet_storage_activate(
            (int)slot, json_string_or(root, "avatar", ""),
            json_string_or(root, "sha256", ""));
        send_avatar_reply("avatar_activated", err == ESP_OK, err);
        if (err == ESP_OK) {
            codex_sound_play(CODEX_SOUND_AVATAR);
            post_avatar_reload_event();
        }
    } else if (strcmp(t, "avatar_abort") == 0) {
        codex_pet_storage_abort();
        send_avatar_reply("avatar_aborted", true, ESP_OK);
    } else if (strcmp(t, "bubble") == 0) {
        // 伪打字机增量帧: 只更新气泡, 不动其他 UI / 宠物状态
        const char *role = json_string_or(root, "role", "thinking");
        if (msg) post_bubble_event(role, msg);
    } else {
        ESP_LOGD(TAG, "🔍 忽略未知事件 type=%s", t);
    }

    cJSON_Delete(root);
}

typedef struct {
    char line[LINE_BUF_SIZE];
    size_t line_len;
    bool dropping_line;
} rx_line_state_t;

static rx_line_state_t s_rx_line_state = {0};
static size_t s_binary_discard_remaining;

static void process_rx_bytes(rx_line_state_t *st, const uint8_t *buf, size_t n) {
    if (!st || !buf || n == 0) return;

    for (size_t i = 0; i < n;) {
        if (s_binary_discard_remaining > 0) {
            size_t chunk = n - i;
            if (chunk > s_binary_discard_remaining) chunk = s_binary_discard_remaining;
            s_binary_discard_remaining -= chunk;
            i += chunk;
            continue;
        }
        size_t remaining = codex_pet_storage_remaining();
        if (codex_pet_storage_is_receiving() && remaining > 0) {
            size_t chunk = n - i;
            if (chunk > remaining) chunk = remaining;
            esp_err_t err = codex_pet_storage_write(buf + i, chunk);
            i += chunk;
            if (err != ESP_OK) {
                s_binary_discard_remaining = remaining - chunk;
                codex_pet_storage_abort();
                send_avatar_reply("avatar_received", false, err);
            } else if (codex_pet_storage_remaining() == 0) {
                send_avatar_reply("avatar_received", true, ESP_OK);
                ESP_LOGI(TAG, "✅ 宠物素材二进制数据接收完成");
            }
            continue;
        }
        uint8_t c = buf[i];
        ++i;
        if (c == '\n' || c == '\r') {
            if (st->dropping_line) {
                ESP_LOGW(TAG, "⚠️ 丢弃超长事件行");
                st->dropping_line = false;
                st->line_len = 0;
            } else if (st->line_len > 0) {
                st->line[st->line_len] = 0;
                handle_line(st->line);
                st->line_len = 0;
            }
        } else if (!st->dropping_line && st->line_len < sizeof(st->line) - 1) {
            st->line[st->line_len++] = (char)c;
        } else {
            st->dropping_line = true;
            st->line_len = 0;
        }
    }
}

static void drain_cdc_rx(rx_line_state_t *st) {
    uint8_t buf[256];

    for (;;) {
        size_t rx = 0;
        esp_err_t err = tinyusb_cdcacm_read(TINYUSB_CDC_ACM_0, buf, sizeof(buf), &rx);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "⚠️ USB CDC 读取失败: %s", esp_err_to_name(err));
            return;
        }
        if (rx == 0) return;
        if (!codex_pet_storage_is_receiving()) {
            ESP_LOGI(TAG, "📡 CDC RX %u 字节", (unsigned)rx);
        }
        process_rx_bytes(st, buf, rx);
    }
}

static void request_hello(void) {
    s_hello_requested = true;
    if (s_rx_task_handle) {
        xTaskNotifyGive(s_rx_task_handle);
    }
}

static void send_hello(void) {
    const esp_app_desc_t *desc = esp_app_get_description();
    codex_pet_storage_status_t status;
    codex_pet_storage_get_status(&status);
    char line[TX_LINE_MAX_LEN];
    int n = snprintf(line, sizeof(line),
                     "{\"type\":\"hello\",\"v\":%d,\"fw_ver\":\"%s\","
                     "\"boot_id\":%u,"
                     "\"name\":\"Codex Pet CDC\",\"avatar_proto\":%d,"
                     "\"avatar\":\"%s\",\"avatar_sha256\":\"%s\","
                     "\"avatar_size\":%u}\n",
                     CODEX_LINK_PROTOCOL_VERSION,
                     desc ? desc->version : "unknown",
                     (unsigned)s_boot_id,
                     CODEX_AVATAR_PROTOCOL_VERSION, status.avatar_id,
                     status.sha256, (unsigned)status.active_size);
    if (n <= 0 || (size_t)n >= sizeof(line)) {
        ESP_LOGW(TAG, "⚠️ hello 事件生成失败 n=%d", n);
        return;
    }
    if (enqueue_tx_line(line, (size_t)n)) {
        ESP_LOGI(TAG, "✅ hello 已入队");
    }
}

static void cdc_rx_cb(int itf, cdcacm_event_t *event) {
    (void)itf;
    (void)event;

    if (s_rx_task_handle) {
        xTaskNotifyGive(s_rx_task_handle);
    }
}

static void cdc_line_state_cb(int itf, cdcacm_event_t *event) {
    (void)itf;
    if (!event) return;

    bool dtr = event->line_state_changed_data.dtr;
    bool rts = event->line_state_changed_data.rts;
    ESP_LOGI(TAG, "🔌 CDC 主机线路状态: DTR=%d RTS=%d", dtr ? 1 : 0, rts ? 1 : 0);
    if (dtr || rts) {
        codex_sound_play(CODEX_SOUND_CONNECT);
        request_hello();
    } else if (s_rx_task_handle) {
        xTaskNotifyGive(s_rx_task_handle);
    }
}

static void rx_task(void *arg) {
    (void)arg;

    for (;;) {
        // 每 200ms 唤醒一次足够覆盖 30s 超时; 真有数据/反向消息时 notify 会立即唤醒
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        if (s_hello_requested) {
            s_hello_requested = false;
            send_hello();
        }
        drain_cdc_rx(&s_rx_line_state);
        drain_tx_queue();
    }
}

static void set_link_ui(const codex_link_ui_t *ui, bool log_update) {
    if (!ui) {
        memset(&s_ui, 0, sizeof(s_ui));
        return;
    }
    s_ui = *ui;
    if (log_update) ESP_LOGI(TAG, "✅ UI 目标已刷新");
}

void codex_link_update_ui(const codex_link_ui_t *ui) {
    set_link_ui(ui, true);
}

static esp_err_t driver_disk_init(void) {
    if (s_driver_disk_storage != NULL) {
        return ESP_OK;
    }

    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "assets");
    ESP_RETURN_ON_FALSE(partition != NULL, ESP_ERR_NOT_FOUND, TAG,
                        "❌ 未找到驱动 U 盘 assets 分区");

    esp_err_t ret = wl_mount(partition, &s_driver_disk_wl);
    ESP_RETURN_ON_ERROR(ret, TAG, "❌ 挂载驱动 U 盘磨损均衡层失败");

    const tinyusb_msc_storage_config_t storage_cfg = {
        .medium.wl_handle = s_driver_disk_wl,
        .fat_fs = {
            .base_path = NULL,
            .config = {
                .format_if_mount_failed = false,
                .max_files = 4,
                .allocation_unit_size = 0,
                .disk_status_check_enable = false,
                .use_one_fat = false,
            },
            .do_not_format = true,
            .format_flags = 0,
        },
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB,
    };

    ret = tinyusb_msc_new_storage_spiflash(&storage_cfg,
                                            &s_driver_disk_storage);
    if (ret != ESP_OK) {
        wl_unmount(s_driver_disk_wl);
        s_driver_disk_wl = WL_INVALID_HANDLE;
        ESP_LOGE(TAG, "❌ 创建驱动 U 盘失败：%s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG,
             "✅ 驱动 U 盘已就绪：分区=%s 容量=%u 字节 扇区=%u 字节",
             partition->label, (unsigned)wl_size(s_driver_disk_wl),
             (unsigned)wl_sector_size(s_driver_disk_wl));
    return ESP_OK;
}

static void pending_watchdog_cb(lv_timer_t *timer);

void codex_link_start(const codex_link_ui_t *ui) {
    s_boot_id = esp_random();
    lvgl_port_lock(0);
    lv_timer_create(pending_watchdog_cb, 1000, NULL);
    lvgl_port_unlock();
    set_link_ui(ui, false);

    ESP_ERROR_CHECK(driver_disk_init());

    const tinyusb_config_t tusb_cfg = {
#if (SOC_USB_OTG_PERIPH_NUM > 1)
        .port = TINYUSB_PORT_HIGH_SPEED_0,
#else
        .port = TINYUSB_PORT_FULL_SPEED_0,
#endif
        .phy = { .skip_setup = false, .self_powered = false, .vbus_monitor_io = 0 },
        .task = { .size = 4096, .priority = 5, .xCoreID = 0 },
        .descriptor = {
            .device = &s_usb_device_desc,
            .qualifier = &s_usb_qualifier_desc,
            .string = s_usb_string_desc,
            .string_count = sizeof(s_usb_string_desc) / sizeof(s_usb_string_desc[0]),
            .full_speed_config = s_usb_fs_config_desc,
            .high_speed_config = s_usb_hs_config_desc,
        },
        .event_cb = NULL,
        .event_arg = NULL,
    };
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));

    const tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = &cdc_rx_cb,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = &cdc_line_state_cb,
        .callback_line_coding_changed = NULL,
    };
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&acm_cfg));

    s_tx_queue = xQueueCreate(TX_QUEUE_DEPTH, sizeof(tx_item_t));
    if (!s_tx_queue) {
        ESP_LOGE(TAG, "❌ TX 队列创建失败");
        return;
    }

    BaseType_t ok = xTaskCreate(rx_task, "codex_rx", 6144, NULL, 5,
                                &s_rx_task_handle);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "❌ RX 任务创建失败");
        vQueueDelete(s_tx_queue);
        s_tx_queue = NULL;
        return;
    }
    request_hello();
    ESP_LOGI(TAG, "✅ USB CDC + 驱动 U 盘已启动，等待 PC 推送");
}

/* 触摸切换顺序; minimal 不进循环, 未知/未声明时从"中"起步。 */
static const char *const EFFORT_CYCLE[] = {"low", "medium", "high", "ultra"};

/* 应答丢失时不能让待定态永久卡住: 每秒检查一次, 超时即回退并提示。
 * 在 LVGL 定时器上下文运行, 可直接改控件。 */
static void pending_watchdog_cb(lv_timer_t *timer) {
    (void)timer;
    int64_t now = esp_timer_get_time();
    if (s_effort_pending && now - s_effort_pending_at_us >= CONTROL_PENDING_TIMEOUT_US) {
        s_effort_pending = false;
        ESP_LOGW(TAG, "⚠️ 强度切换应答超时, 回退显示");
        codex_sound_play(CODEX_SOUND_ERROR);
        refresh_effort_label();
    }
    if (s_fast_pending && now - s_fast_pending_at_us >= CONTROL_PENDING_TIMEOUT_US) {
        s_fast_pending = false;
        s_fast = s_fast_before;
        ESP_LOGW(TAG, "⚠️ 倍速切换应答超时, 回退到 %s", s_fast ? "1.5" : "1.0");
        codex_sound_play(CODEX_SOUND_ERROR);
        apply_energy();
        refresh_fast_label();
    }
    if (s_dictation_pending && now - s_dictation_pending_at_us >= CONTROL_PENDING_TIMEOUT_US) {
        s_dictation_pending = false;
        ESP_LOGW(TAG, "⚠️ 听写应答超时");
        codex_sound_play(CODEX_SOUND_ERROR);
        refresh_logo_dictation();
    }
}

void codex_link_cycle_effort(void) {
    int64_t now = esp_timer_get_time();
    if (s_effort_pending &&
        now - s_effort_pending_at_us < CONTROL_PENDING_TIMEOUT_US) {
        return;  /* 上一次切换还没应答, 忽略连点 */
    }
    const char *base = s_config_effort[0] ? s_config_effort : s_current_effort;
    size_t count = sizeof(EFFORT_CYCLE) / sizeof(EFFORT_CYCLE[0]);
    size_t next_idx = 1;
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(base, EFFORT_CYCLE[i]) == 0) {
            next_idx = (i + 1) % count;
            break;
        }
    }
    const char *next = EFFORT_CYCLE[next_idx];

    char line[TX_LINE_MAX_LEN];
    int n = snprintf(line, sizeof(line),
                     "{\"type\":\"set_effort\",\"effort\":\"%s\"}\n", next);
    if (n <= 0 || (size_t)n >= sizeof(line) ||
        !enqueue_tx_line(line, (size_t)n)) {
        codex_sound_play(CODEX_SOUND_ERROR);
        return;
    }
    s_effort_pending = true;
    s_effort_pending_at_us = now;
    if (s_ui.session_effort_label) {
        lv_label_set_text_fmt(s_ui.session_effort_label, "%s…", effort_label(next));
    }
    ESP_LOGI(TAG, "⚙️ 请求切换推理强度: %s -> %s", base[0] ? base : "--", next);
}

void codex_link_toggle_fast(void) {
    int64_t now = esp_timer_get_time();
    if (s_fast_pending &&
        now - s_fast_pending_at_us < CONTROL_PENDING_TIMEOUT_US) {
        return;
    }
    bool next = !s_fast;
    char line[TX_LINE_MAX_LEN];
    int n = snprintf(line, sizeof(line),
                     "{\"type\":\"set_fast\",\"on\":%s}\n",
                     next ? "true" : "false");
    if (n <= 0 || (size_t)n >= sizeof(line) ||
        !enqueue_tx_line(line, (size_t)n)) {
        codex_sound_play(CODEX_SOUND_ERROR);
        return;
    }
    s_fast_pending = true;
    s_fast_pending_at_us = now;
    /* 待定期间先按目标状态显示, 应答失败/超时回退到 s_fast_before */
    s_fast_before = s_fast;
    s_fast = next;
    refresh_fast_label();
    ESP_LOGI(TAG, "⚙️ 请求切换倍速: %s", next ? "1.5" : "1.0");
}

void codex_link_toggle_dictation(void) {
    int64_t now = esp_timer_get_time();
    if (s_dictation_pending &&
        now - s_dictation_pending_at_us < CONTROL_PENDING_TIMEOUT_US) {
        return;
    }
    char line[TX_LINE_MAX_LEN];
    int n = snprintf(line, sizeof(line),
                     "{\"type\":\"set_dictation\",\"action\":\"toggle\"}\n");
    if (n <= 0 || (size_t)n >= sizeof(line) ||
        !enqueue_tx_line(line, (size_t)n)) {
        codex_sound_play(CODEX_SOUND_ERROR);
        return;
    }
    s_dictation_pending = true;
    s_dictation_pending_at_us = now;
    refresh_logo_dictation();
    ESP_LOGI(TAG, "⚙️ 请求%s", s_dictating ? "转录并发送" : "开始听写");
}
