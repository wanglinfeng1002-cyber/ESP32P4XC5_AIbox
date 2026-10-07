/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_link.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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
#include "esp_heap_caps.h"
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

static void request_hello(void);

static const char *TAG = "codex_link";

#define LINE_BUF_SIZE 32768
#define CODEX_LINK_PROTOCOL_VERSION 5
#define CODEX_AVATAR_PROTOCOL_VERSION 2
#define CODEX_USB_TOTAL_LEN \
    (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MSC_DESC_LEN)
#define TX_LINE_MAX_LEN 1024  // 允许跨 CDC FIFO 分段发送完整状态 JSON
#define CONTROL_LINE_MAX_LEN 192  // 触摸回调发出的短控制行 (control_request/set_dictation)
#define TX_QUEUE_DEPTH 8

/* 反向 TX 队列项: 一行 JSON 字符串 (含末尾 '\n'). 不超过 TX_LINE_MAX_LEN. */
typedef struct {
    char line[TX_LINE_MAX_LEN];
    size_t len;
} tx_item_t;

static codex_link_ui_t s_ui = {0};
static TaskHandle_t s_rx_task_handle = NULL;
static atomic_bool s_hello_requested;
static QueueHandle_t s_tx_queue = NULL;
static tx_item_t s_pending_tx;
static size_t s_pending_tx_offset;
static atomic_uint s_session_epoch;
static atomic_bool s_host_online;
static unsigned s_rx_epoch;
static int64_t s_last_rx_us;
#define AVATAR_RX_TIMEOUT_US (30LL * 1000 * 1000)
static wl_handle_t s_driver_disk_wl = WL_INVALID_HANDLE;
/* 每次上电随机, 随 hello 发给上位机: 区分真重启与仅重新打开串口。 */
static uint32_t s_boot_id;
/* 当前会话推理强度 id (来自 session_status / effort_set), 供循环切换定位。 */
static char s_current_effort[16];
/* 上位机已确认写入 config.toml 的强度; 与当前 turn 不同时标签显示 "高→中"。 */
static bool s_effort_pending;
static int64_t s_effort_pending_at_us;
/* 倍速(service_tier=priority)状态与切换待定。 */
static bool s_fast;
static bool s_fast_pending;
static int64_t s_fast_pending_at_us;
/* 底部控制只采用 Desktop 回读；上下文令牌和编号用于拒绝迟到应答。 */
static char s_control_context[33];
static char s_request_context[33];
static char s_control_effort[32];
static bool s_control_ready;
static bool s_fast_known;
static uint32_t s_control_request_id;
static unsigned s_control_epoch;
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
    bool control_update;
    bool control_result;
    bool control_ok;
    bool control_available;
    uint32_t control_request_id;
    char control_context[33];
    char request_context[33];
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
    unsigned epoch;
} ui_event_t;

/* ui_event_t 用 lv_malloc_zeroed 分配, fast_state 需显式标记为"未携带"。 */
static ui_event_t *new_ui_event(void) {
    ui_event_t *ev = lv_malloc_zeroed(sizeof(*ev));
    if (ev) {
        ev->epoch = atomic_load(&s_session_epoch);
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

/* 把一行 JSON 入 TX 队列, 由 rx_task 负责实际 USB 发送. 不阻塞调用方.
 * 队列项 1 KB 临时放堆上: 触摸回调在 4 KB 的 codex_touch 任务栈里执行, 不能再叠一个整项。 */
static bool enqueue_tx_line(const char *line, size_t len) {
    if (!s_tx_queue || !line || len == 0 || len >= TX_LINE_MAX_LEN) return false;
    tx_item_t *item = malloc(sizeof(*item));
    if (!item) {
        ESP_LOGW(TAG, "⚠️ TX 队列项内存分配失败, 丢弃: %.40s", line);
        return false;
    }
    memcpy(item->line, line, len);
    item->line[len] = '\0';
    item->len = len;
    BaseType_t queued = xQueueSend(s_tx_queue, item, 0);
    free(item);
    if (queued != pdTRUE) {
        ESP_LOGW(TAG, "⚠️ TX 队列满, 丢弃: %.40s", line);
        return false;
    }
    if (s_rx_task_handle) xTaskNotifyGive(s_rx_task_handle);
    return true;
}

#define TX_WRITE_RETRIES 3

static void drain_tx_queue(void) {
    if (!s_tx_queue || !atomic_load(&s_host_online)) return;
    for (unsigned budget = 0; budget < TX_QUEUE_DEPTH; ++budget) {
        if (s_rx_epoch != atomic_load(&s_session_epoch)) return;
        if (s_pending_tx.len == 0) {
            if (xQueueReceive(s_tx_queue, &s_pending_tx, 0) != pdTRUE) return;
            s_pending_tx_offset = 0;
        }
        for (int attempt = 0; attempt < TX_WRITE_RETRIES && s_pending_tx_offset < s_pending_tx.len; ++attempt) {
            if (s_rx_epoch != atomic_load(&s_session_epoch) || !atomic_load(&s_host_online)) return;
            size_t queued = tinyusb_cdcacm_write_queue(
                TINYUSB_CDC_ACM_0, (const uint8_t *)s_pending_tx.line + s_pending_tx_offset,
                s_pending_tx.len - s_pending_tx_offset);
            s_pending_tx_offset += queued;
            // 非阻塞 flush, 让 TinyUSB 尽快把 FIFO 交给主机
            tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
            if (s_pending_tx_offset < s_pending_tx.len) vTaskDelay(pdMS_TO_TICKS(5));
        }
        // 半条消息由发送任务持有，不再依赖可能已经填满的生产者队列。
        if (s_pending_tx_offset < s_pending_tx.len) return;
        s_pending_tx.len = 0;
        s_pending_tx_offset = 0;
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
    typedef struct {
        int64_t total;
        int primary, secondary, minutes;
        unsigned epoch;
        bool plan_known;
        char primary_reset[128], secondary_reset[128], plan[64];
    } usage_snapshot_t;
    static usage_snapshot_t last;
    static bool valid;
    usage_snapshot_t current;
    memset(&current, 0, sizeof(current));
    current.total = ev->total_tokens;
    current.primary = ev->primary_percent;
    current.secondary = ev->secondary_percent;
    current.minutes = ev->primary_window_minutes;
    current.epoch = ev->epoch;
    current.plan_known = ev->plan_known;
    bool cacheable = strlcpy(current.primary_reset, ev->primary_reset ? ev->primary_reset : "", sizeof(current.primary_reset)) < sizeof(current.primary_reset);
    cacheable &= strlcpy(current.secondary_reset, ev->secondary_reset ? ev->secondary_reset : "", sizeof(current.secondary_reset)) < sizeof(current.secondary_reset);
    cacheable &= strlcpy(current.plan, ev->plan ? ev->plan : "", sizeof(current.plan)) < sizeof(current.plan);
    if (cacheable && valid && memcmp(&last, &current, sizeof(last)) == 0) return;
    last = current;
    valid = cacheable;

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

/* 推理强度: 档位 id (session_status) 或 Desktop 选择器文案 (control_state) -> 屏幕短标签
 * 与额度条能量档。文案取自 Codex Desktop 26.930 安装包 zh-CN 资源, 同时兼容 26.8 的
 * 旧文案 (最低/标准/深度/超高)。CLI 0.160 起 xhigh、max、ultra 是三个独立档位,
 * 不能再合并显示成 Ultra。短标签避免 "medium" 把 88px 的 label 挤成省略号。 */
typedef struct {
    const char *key;
    const char *label;
    int level;   /* 0..CODEX_QUOTA_BAR_ENERGY_MAX, 仅影响动效 */
} effort_entry_t;

static const effort_entry_t EFFORT_TABLE[] = {
    {"none", "无", 0},          {"无", "无", 0},
    {"minimal", "极低", 0},     {"极低", "极低", 0},   {"最低", "极低", 0},
    {"low", "轻度", 1},         {"轻度", "轻度", 1},   {"低", "轻度", 1},
    {"medium", "中", 2},        {"中", "中", 2},       {"标准", "中", 2},
    {"high", "高", 3},          {"高", "高", 3},       {"深度", "高", 3},
    {"persistent", "持续", 3},  {"持续", "持续", 3},
    {"xhigh", "极高", 4},       {"极高", "极高", 4},
    {"max", "Max", 5},          {"Max", "Max", 5},
    {"ultra", "Ultra", 6},      {"Ultra", "Ultra", 6}, {"超高", "Ultra", 6},
};

static const effort_entry_t *find_effort(const char *effort) {
    if (!effort || !effort[0]) return NULL;
    for (size_t i = 0; i < sizeof(EFFORT_TABLE) / sizeof(EFFORT_TABLE[0]); ++i) {
        if (strcmp(effort, EFFORT_TABLE[i].key) == 0) return &EFFORT_TABLE[i];
    }
    return NULL;
}

static const char *effort_label(const char *effort) {
    if (!effort || !effort[0]) return "--";
    const effort_entry_t *entry = find_effort(effort);
    return entry ? entry->label : effort;
}

/* 底部仅展示桌面当前任务经确认的选择器状态。 */
static const char *preferred_effort(void) {
    return s_control_ready ? s_control_effort : "--";
}

/* 动效映射只影响视觉，不用于推断或发送 Desktop 的控制档位。 */
static int energy_level(void) {
    const effort_entry_t *entry = find_effort(preferred_effort());
    return entry ? entry->level : 0;
}

/* 额度条动效 = 能量档位 (强度) + 倍速: 强度越高越快, Ultra 狂暴配色。 */
static void apply_energy(void) {
    int level = energy_level();
    bool fast = s_control_ready && s_fast_known && s_fast;
    if (s_ui.weekly_quota_bar) codex_quota_bar_set_energy(s_ui.weekly_quota_bar, level, fast);
    if (s_ui.five_quota_bar) codex_quota_bar_set_energy(s_ui.five_quota_bar, level, fast);
}

/* 闪电图标: 开启琥珀, 关闭灰, 待定淡黄。 */
static void refresh_fast_label(void) {
    if (!s_ui.fast_icon) return;
    uint32_t color = s_fast_pending ? 0xFBBF24 : (s_fast ? 0xF59E0B : 0x94A3B8);
    lv_obj_set_style_image_recolor(s_ui.fast_icon, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(s_ui.fast_icon, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_ui.fast_icon,
                         s_control_ready && (s_fast_known || s_fast_pending) ? LV_OPA_COVER : LV_OPA_40, 0);
}

/* 强度标签只显示档位本身 (极低/轻度/中/高/极高/Max/Ultra), 待定时加省略号。 */
static void refresh_effort_label(void) {
    if (!s_ui.session_effort_label) return;
    lv_label_set_text_fmt(s_ui.session_effort_label, "%s%s",
                          effort_label(preferred_effort()),
                          s_effort_pending ? "…" : "");
}

static void update_session(const ui_event_t *ev) {
    if (!ev->update_session) return;
    /* 会话日志只记录当前轮次，不覆盖底部“桌面下一次发送”的控制状态。 */
    if (ev->session_effort) {
        strlcpy(s_current_effort, ev->session_effort, sizeof(s_current_effort));
    } else {
        s_current_effort[0] = '\0';
    }
    if (ev->session_tps_tenths >= 0) {
        ESP_LOGD(TAG, "📝 会话状态已刷新 model=%s effort=%s tps=%d.%d",
                 ev->session_model ? ev->session_model : "--",
                 effort_label(ev->session_effort),
                 ev->session_tps_tenths / 10, ev->session_tps_tenths % 10);
    } else {
        ESP_LOGD(TAG, "📝 会话状态已刷新 model=%s effort=%s tps=未知",
                 ev->session_model ? ev->session_model : "--",
                 effort_label(ev->session_effort));
    }
}

static void update_control(const ui_event_t *ev) {
    if (!ev->control_update) return;
    bool pending = s_effort_pending || s_fast_pending;
    if (ev->control_result) {
        if (!pending || ev->control_request_id != s_control_request_id ||
            strcmp(ev->request_context, s_request_context) != 0) {
            ESP_LOGW(TAG, "忽略过期控制应答：编号=%u", (unsigned)ev->control_request_id);
            return;
        }
        s_effort_pending = s_fast_pending = false;
        codex_sound_play(ev->control_ok ? CODEX_SOUND_SUCCESS : CODEX_SOUND_ERROR);
        if (!ev->control_ok && ev->body && s_ui.bubble) {
            codex_bubble_show(s_ui.bubble, "system", ev->body);
        }
        ESP_LOGI(TAG, "底部控制已确认：编号=%u，成功=%d，强度=%s，快速模式=%d",
                 (unsigned)ev->control_request_id, ev->control_ok,
                 ev->session_effort ? ev->session_effort : "--", ev->fast_state);
    } else if (pending) {
        return;
    }
    s_control_epoch = atomic_load(&s_session_epoch);
    s_control_ready = ev->control_available && strlen(ev->control_context) == 32;
    strlcpy(s_control_context, ev->control_context, sizeof(s_control_context));
    strlcpy(s_control_effort, ev->session_effort ? ev->session_effort : "--", sizeof(s_control_effort));
    s_fast_known = s_control_ready && ev->fast_state >= 0;
    if (s_fast_known) s_fast = ev->fast_state == 1;
    if (s_ui.session_model_label) {
        lv_label_set_text(s_ui.session_model_label,
                             s_control_ready && ev->session_model ? ev->session_model : "未就绪");
    }
    refresh_effort_label();
    refresh_fast_label();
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
    if (ev->epoch != atomic_load(&s_session_epoch)) {
        free_ui_event(ev);
        return;
    }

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
    update_control(ev);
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
#define UI_QUEUE_LIMIT 32
static ui_event_t *s_ui_events[UI_QUEUE_LIMIT];
static unsigned s_ui_event_count;

static int coalescible_kind(const ui_event_t *ev) {
    if (ev->update_usage) return 1;
    if (ev->update_session) return 2;
    if (ev->show_bubble && !ev->change_state && !ev->add_card) return 3;
    return 0;
}

static void consume_ui_event(void) {
    ui_event_t *ev = s_ui_events[0];
    --s_ui_event_count;
    memmove(s_ui_events, s_ui_events + 1, s_ui_event_count * sizeof(s_ui_events[0]));
    apply_ui_event(ev);
}

static void ui_event_timer(lv_timer_t *timer) {
    (void)timer;
    for (unsigned i = 0; i < 8 && s_ui_event_count; ++i) consume_ui_event();
}

static void post_event_async(ui_event_t *ev, const char *what) {
    (void)what;
    lvgl_port_lock(0);
    int kind = coalescible_kind(ev);
    if (kind) {
        for (unsigned i = 0; i < s_ui_event_count; ++i) {
            if (s_ui_events[i]->epoch == ev->epoch && coalescible_kind(s_ui_events[i]) == kind) {
                ui_event_t *old = s_ui_events[i];
                if (kind == 1 && !ev->plan_known && old->plan_known) {
                    ev->plan_known = true;
                    lv_free(ev->plan);
                    ev->plan = old->plan;
                    old->plan = NULL;
                }
                if (kind == 2 && !ev->config_effort && old->config_effort) {
                    ev->config_effort = old->config_effort;
                    old->config_effort = NULL;
                }
                if (kind == 2 && ev->fast_state < 0) ev->fast_state = old->fast_state;
                free_ui_event(s_ui_events[i]);
                s_ui_events[i] = ev;
                lvgl_port_unlock();
                return;
            }
        }
    }
    // 极端突发时，在同一 LVGL 锁内先消费最旧事件，正式消息不静默丢弃。
    if (s_ui_event_count == UI_QUEUE_LIMIT) consume_ui_event();
    s_ui_events[s_ui_event_count++] = ev;
    lvgl_port_unlock();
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

static esp_err_t apply_stored_avatar(void) {
    esp_err_t err = codex_pet_storage_map_active();
    if (err != ESP_OK) return err;
    lvgl_port_lock(0);
    bool applied = s_ui.pet && codex_pet_reload_external(s_ui.pet);
    lvgl_port_unlock();
    codex_pet_storage_release_mapping();
    if (!applied) ESP_LOGE(TAG, "素材应用失败：保留旧形象，允许重试");
    return applied ? ESP_OK : ESP_FAIL;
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
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", "avatar_status");
    cJSON_AddBoolToObject(root, "apply_ack", true);
    cJSON_AddNumberToObject(root, "proto", CODEX_AVATAR_PROTOCOL_VERSION);
    cJSON_AddNumberToObject(root, "active", status.active_slot);
    cJSON_AddBoolToObject(root, "receiving", status.receiving);
    cJSON_AddNumberToObject(root, "received", status.received_size);
    cJSON_AddNumberToObject(root, "expected", status.expected_size);
    cJSON *slots = cJSON_AddArrayToObject(root, "slots");
    if (!slots) { cJSON_Delete(root); return; }
    for (int slot = 0; slot < 2; ++slot) {
        if (!status.slots[slot].available) {
            cJSON_AddItemToArray(slots, cJSON_CreateNull());
            continue;
        }
        cJSON *item = cJSON_CreateObject();
        if (!item) { cJSON_Delete(root); return; }
        cJSON_AddNumberToObject(item, "s", slot);
        cJSON_AddStringToObject(item, "a", status.slots[slot].avatar_id);
        cJSON_AddStringToObject(item, "h", status.slots[slot].sha256);
        cJSON_AddNumberToObject(item, "z", status.slots[slot].size);
        cJSON_AddNumberToObject(item, "g", status.slots[slot].generation);
        cJSON_AddItemToArray(slots, item);
    }
    char line[TX_LINE_MAX_LEN];
    if (cJSON_PrintPreallocated(root, line, sizeof(line) - 2, false)) {
        size_t n = strlen(line);
        line[n++] = '\n';
        enqueue_tx_line(line, n);
    } else {
        ESP_LOGE(TAG, "素材状态序列化失败：应答超长或内存不足");
    }
    cJSON_Delete(root);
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
    ESP_LOGD(TAG, "📊 用量同步 total=%" PRId64 " primary=%d%%/%s secondary=%d%%/%s",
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
    ESP_LOGD(TAG, "📝 会话状态同步 model=%s effort=%s tps_tenths=%d",
             model ? model : "--", effort ? effort : "--", tps_tenths);

    post_event_async(ev, "会话状态");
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

#define LOW_QUOTA_ALERT_PERCENT 20

/* 低额度提示只在跨过阈值时响一次。上位机每 30 秒会强制重发 token_count,
 * 若按当前值判断, 额度低于阈值期间会每分钟响一声直到周额度重置。
 * 只在 rx_task 调用; 额度回升到阈值以上后再次跌落才会重新提醒。 */
static bool s_low_quota_alerted;

static void play_quota_alert_if_needed(int primary_percent,
                                       int secondary_percent) {
    /* 0% (彻底耗尽) 也要提醒; 未知用负值表示, 不改变状态 */
    int weekly_percent = weekly_percent_from_raw(primary_percent,
                                                  secondary_percent);
    if (weekly_percent < 0) return;
    bool low = weekly_percent <= LOW_QUOTA_ALERT_PERCENT;
    if (low && !s_low_quota_alerted) {
        codex_sound_play(CODEX_SOUND_LOW_QUOTA);
    }
    s_low_quota_alerted = low;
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
    if (strcmp(t, "bubble") != 0 && strcmp(t, "ping") != 0)
        ESP_LOGD(TAG, "📡 收到事件 type=%s text=%.40s", t, msg ? msg : "(空)");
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
    } else if (strcmp(t, "control_status") == 0 || strcmp(t, "control_result") == 0) {
        ui_event_t *ev = new_ui_event();
        if (ev) {
            ev->control_update = true;
            ev->control_result = strcmp(t, "control_result") == 0;
            ev->control_ok = json_bool_or(root, "ok", 0) == 1;
            ev->control_available = json_bool_or(root, "available", 0) == 1;
            ev->control_request_id = (uint32_t)json_i64_or(root, "request_id", 0);
            strlcpy(ev->control_context, json_string_or(root, "context", ""), sizeof(ev->control_context));
            strlcpy(ev->request_context, json_string_or(root, "request_context", ""), sizeof(ev->request_context));
            ev->session_model = dup_lv_text(json_string_or(root, "model", "--"));
            ev->session_effort = dup_lv_text(json_string_or(root, "effort_label", "--"));
            ev->body = dup_lv_text(json_string_or(root, "error", ""));
            ev->fast_state = json_bool_or(root, "fast", -1);
            post_event_async(ev, "桌面控制状态");
        }
    } else if (strcmp(t, "fast_set") == 0 || strcmp(t, "effort_set") == 0) {
        ESP_LOGW(TAG, "忽略没有请求编号的旧控制应答");
    } else if (strcmp(t, "session_status") == 0) {
        /* tps 用一位小数传输, 板端不做浮点格式化。 */
        post_session_event(json_string_or(root, "model", NULL),
                           json_string_or(root, "effort", NULL),
                           json_number_or(root, "tps_tenths", -1),
                           json_string_or(root, "config_effort", NULL),
                           json_bool_or(root, "fast", -1));
    } else if (strcmp(t, "pet_avatar") == 0) {
        const char *avatar = json_string_or(root, "avatar", "codex");
        bool builtin = strcmp(json_string_or(root, "source", "dynamic"), "builtin") == 0;
        if (json_bool_or(root, "ack", 0) == 1) {
            const codex_pet_package_header_t *stored = codex_pet_storage_active_header();
            esp_err_t err = ESP_ERR_NOT_FOUND;
            if (!builtin && stored && strcmp(stored->avatar_id, avatar) == 0) {
                err = apply_stored_avatar();
            } else {
                lvgl_port_lock(0);
                codex_pet_avatar_t id;
                bool ok = s_ui.pet && codex_pet_avatar_from_id(avatar, &id) && codex_pet_set_avatar(s_ui.pet, id);
                lvgl_port_unlock();
                err = ok ? ESP_OK : ESP_ERR_NOT_FOUND;
            }
            send_avatar_reply("avatar_selected", err == ESP_OK, err);
        } else {
            post_avatar_event(avatar, builtin);
        }
        codex_sound_play(CODEX_SOUND_AVATAR);
    } else if (strcmp(t, "avatar_status") == 0) {
        send_avatar_status();
    } else if (strcmp(t, "avatar_begin") == 0) {
        if (codex_pet_storage_is_receiving()) {
            codex_pet_storage_abort();
        }
        int64_t size = json_i64_or(root, "size", 0);
        esp_err_t err = size > 0 && (uint64_t)size <= SIZE_MAX
                            ? codex_pet_storage_begin(
                                  (size_t)size,
                                  json_string_or(root, "avatar", ""),
                                  json_string_or(root, "sha256", ""))
                            : ESP_ERR_INVALID_ARG;
        send_avatar_reply("avatar_ready", err == ESP_OK, err);
    } else if (strcmp(t, "avatar_commit") == 0) {
        codex_pet_storage_status_t previous;
        codex_pet_storage_get_status(&previous);
        esp_err_t err = codex_pet_storage_commit();
        if (err == ESP_OK) {
            err = apply_stored_avatar();
            if (err != ESP_OK) codex_pet_storage_restore_active(previous.active_slot);
        }
        send_avatar_reply("avatar_committed", err == ESP_OK, err);
        if (err == ESP_OK) {
            codex_sound_play(CODEX_SOUND_AVATAR);
        } else {
            codex_pet_storage_abort();
        }
    } else if (strcmp(t, "avatar_activate") == 0) {
        codex_pet_storage_status_t previous;
        codex_pet_storage_get_status(&previous);
        int64_t slot = json_i64_or(root, "slot", -1);
        esp_err_t err = (slot < 0 || slot > 1) ? ESP_ERR_INVALID_ARG : codex_pet_storage_activate(
            (int)slot, json_string_or(root, "avatar", ""),
            json_string_or(root, "sha256", ""));
        if (err == ESP_OK) {
            err = apply_stored_avatar();
            if (err != ESP_OK) codex_pet_storage_restore_active(previous.active_slot);
        }
        send_avatar_reply("avatar_activated", err == ESP_OK, err);
        if (err == ESP_OK) {
            codex_sound_play(CODEX_SOUND_AVATAR);
        }
    } else if (strcmp(t, "avatar_abort") == 0) {
        codex_pet_storage_abort();
        send_avatar_reply("avatar_aborted", true, ESP_OK);
    } else if (strcmp(t, "bubble") == 0) {
        // 伪打字机增量帧: 只更新气泡, 不动其他 UI / 宠物状态
        const char *role = json_string_or(root, "role", "thinking");
        if (msg) post_bubble_event(role, msg);
    } else if (strcmp(t, "hello") == 0) {
        /* 上位机被强杀后 Windows 不一定把 DTR 拉低, 板端看不到重新连接的边沿就
         * 不会再发 hello; 上位机因此可以显式索要一次, 不必依赖线路重握手。 */
        request_hello();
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
        if (s_rx_epoch != atomic_load(&s_session_epoch)) return;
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
        if (s_rx_epoch != atomic_load(&s_session_epoch)) return;
        size_t rx = 0;
        esp_err_t err = tinyusb_cdcacm_read(TINYUSB_CDC_ACM_0, buf, sizeof(buf), &rx);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "⚠️ USB CDC 读取失败: %s", esp_err_to_name(err));
            return;
        }
        if (rx == 0) return;
        s_last_rx_us = esp_timer_get_time();
        process_rx_bytes(st, buf, rx);
        // 大块 Flash 擦除/写入后重新计时，避免把处理时间算作主机停顿。
        s_last_rx_us = esp_timer_get_time();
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
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", "hello");
    cJSON_AddNumberToObject(root, "v", CODEX_LINK_PROTOCOL_VERSION);
    cJSON_AddStringToObject(root, "fw_ver", desc ? desc->version : "unknown");
    cJSON_AddNumberToObject(root, "boot_id", s_boot_id);
    cJSON_AddStringToObject(root, "name", "Codex Pet CDC");
    cJSON_AddNumberToObject(root, "avatar_proto", CODEX_AVATAR_PROTOCOL_VERSION);
    cJSON_AddStringToObject(root, "avatar", status.avatar_id);
    cJSON_AddStringToObject(root, "avatar_sha256", status.sha256);
    cJSON_AddNumberToObject(root, "avatar_size", status.active_size);
    bool printed = cJSON_PrintPreallocated(root, line, sizeof(line) - 2, false);
    cJSON_Delete(root);
    if (!printed) {
        ESP_LOGW(TAG, "hello 事件生成失败：应答超长或内存不足");
        return;
    }
    size_t n = strlen(line);
    line[n++] = '\n';
    if (enqueue_tx_line(line, n)) {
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
    // TinyUSB 以 DTR 判断 CDC 连接；Windows 分别更新 DTR/RTS，不能用 RTS 掩盖 DTR 关闭。
    bool online = dtr;
    bool previous = atomic_exchange(&s_host_online, online);
    // 主机会重复设置相同线路状态，只记录真实连接变化，保持会话处理不变。
    if (previous != online) {
        atomic_fetch_add(&s_session_epoch, 1);
        ESP_LOGI(TAG, "🔌 CDC 主机%s：DTR=%d RTS=%d",
                 online ? "已连接" : "已断开", dtr ? 1 : 0, rts ? 1 : 0);
    }
    if (online && !previous) {
        codex_sound_play(CODEX_SOUND_CONNECT);
        request_hello();
    } else if (s_rx_task_handle) {
        xTaskNotifyGive(s_rx_task_handle);
    }
}

static void usb_event_cb(tinyusb_event_t *event, void *arg) {
    (void)arg;
    if (event && event->id == TINYUSB_EVENT_DETACHED) {
        if (atomic_exchange(&s_host_online, false)) {
            ESP_LOGI(TAG, "🔌 USB 设备已断开");
        }
        atomic_fetch_add(&s_session_epoch, 1);
        if (s_rx_task_handle) xTaskNotifyGive(s_rx_task_handle);
    }
}

static void reset_rx_session(const char *reason) {
    codex_pet_storage_abort();
    memset(&s_rx_line_state, 0, sizeof(s_rx_line_state));
    s_binary_discard_remaining = 0;
    s_pending_tx.len = 0;
    s_pending_tx_offset = 0;
    if (s_tx_queue) xQueueReset(s_tx_queue);
    tud_cdc_n_read_flush(0);
    tud_cdc_n_write_clear(0);
    s_last_rx_us = esp_timer_get_time();
    ESP_LOGI(TAG, "CDC 接收状态已复位：原因=%s，会话=%u", reason, s_rx_epoch);
}

static void rx_task(void *arg) {
    (void)arg;
    int64_t last_diag_us = 0;

    for (;;) {
        // 每 200ms 唤醒一次足够覆盖 30s 超时; 真有数据/反向消息时 notify 会立即唤醒
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        int64_t now_us = esp_timer_get_time();
        if (now_us - last_diag_us >= 60000000) {
            last_diag_us = now_us;
            ESP_LOGI(TAG, "运行统计：内部空闲=%u，PSRAM空闲=%u，RX栈余量=%u，素材接收=%d，待发=%u",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL),
                     codex_pet_storage_is_receiving(),
                     (unsigned)(s_pending_tx.len - s_pending_tx_offset));
        }
        unsigned epoch = atomic_load(&s_session_epoch);
        if (s_rx_epoch != epoch) {
            s_rx_epoch = epoch;
            reset_rx_session("线路变化或设备断开");
            s_hello_requested = atomic_load(&s_host_online);
        }
        if (!atomic_load(&s_host_online)) continue;
        if ((codex_pet_storage_is_receiving() || s_binary_discard_remaining) &&
            esp_timer_get_time() - s_last_rx_us >= AVATAR_RX_TIMEOUT_US) {
            reset_rx_session("素材传输连续 30 秒无进展");
            send_avatar_reply("avatar_timeout", false, ESP_ERR_TIMEOUT);
        }
        if (atomic_exchange(&s_hello_requested, false)) {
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
    lv_timer_create(ui_event_timer, 20, NULL);
    lvgl_port_unlock();
    set_link_ui(ui, false);

    /* 驱动 U 盘不是宠物功能的前提: assets 分区缺失或损坏时只降级, 不能让整机
     * 反复重启。esp_tinyusb 在没有存储时会按"无介质"应答 MSC, 主机端只是看到
     * 一个空盘符, CDC 链路不受影响。 */
    esp_err_t disk_err = driver_disk_init();
    if (disk_err != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 驱动 U 盘不可用 (%s)，以纯 CDC 方式继续运行",
                 esp_err_to_name(disk_err));
    }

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
        .event_cb = usb_event_cb,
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

/* 应答丢失时不能让待定态永久卡住: 每秒检查一次, 超时即回退并提示。
 * 在 LVGL 定时器上下文运行, 可直接改控件。 */
static void pending_watchdog_cb(lv_timer_t *timer) {
    (void)timer;
    int64_t now = esp_timer_get_time();
    if (s_control_epoch != atomic_load(&s_session_epoch)) {
        s_control_ready = s_fast_known = false;
        s_effort_pending = s_fast_pending = false;
        s_control_context[0] = '\0';
        s_control_epoch = atomic_load(&s_session_epoch);
        refresh_effort_label();
        refresh_fast_label();
    }
    if (s_effort_pending && now - s_effort_pending_at_us >= CONTROL_PENDING_TIMEOUT_US) {
        s_effort_pending = false;
        s_control_ready = false;
        ESP_LOGW(TAG, "⚠️ 强度切换应答超时, 回退显示");
        codex_sound_play(CODEX_SOUND_ERROR);
        refresh_effort_label();
    }
    if (s_fast_pending && now - s_fast_pending_at_us >= CONTROL_PENDING_TIMEOUT_US) {
        s_fast_pending = false;
        s_control_ready = s_fast_known = false;
        ESP_LOGW(TAG, "快速模式应答超时，状态待重新确认");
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

static void request_control(bool fast) {
    if (s_effort_pending || s_fast_pending) return;
    if (!s_control_ready || s_control_epoch != atomic_load(&s_session_epoch)) {
        const char sync[] = "{\"type\":\"control_sync\"}\n";
        enqueue_tx_line(sync, sizeof(sync) - 1);
        ESP_LOGW(TAG, "桌面控制状态未确认，已请求刷新，请稍后重试");
        return;
    }
    if (++s_control_request_id == 0) ++s_control_request_id;
    /* 控制请求约 110 字节; 这里运行在 codex_touch 任务栈上, 缓冲按需分配。 */
    char line[CONTROL_LINE_MAX_LEN];
    int n = snprintf(line, sizeof(line),
                     "{\"type\":\"control_request\",\"request_id\":%u,\"context\":\"%s\",\"action\":\"%s\"}\n",
                     (unsigned)s_control_request_id, s_control_context,
                     fast ? "toggle_fast" : "cycle_effort");
    if (n <= 0 || (size_t)n >= sizeof(line) ||
        !enqueue_tx_line(line, (size_t)n)) {
        codex_sound_play(CODEX_SOUND_ERROR);
        return;
    }
    strlcpy(s_request_context, s_control_context, sizeof(s_request_context));
    s_fast_pending = fast;
    s_effort_pending = !fast;
    s_effort_pending_at_us = s_fast_pending_at_us = esp_timer_get_time();
    refresh_effort_label();
    refresh_fast_label();
    ESP_LOGI(TAG, "请求桌面控制：编号=%u，动作=%s", (unsigned)s_control_request_id,
             fast ? "切换快速模式" : "下一强度档位");
}

void codex_link_cycle_effort(void) {
    request_control(false);
}

void codex_link_toggle_fast(void) {
    request_control(true);
}

void codex_link_toggle_dictation(void) {
    int64_t now = esp_timer_get_time();
    if (s_dictation_pending &&
        now - s_dictation_pending_at_us < CONTROL_PENDING_TIMEOUT_US) {
        return;
    }
    char line[CONTROL_LINE_MAX_LEN];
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
