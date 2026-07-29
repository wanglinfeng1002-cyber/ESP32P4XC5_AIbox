// -*- coding: utf-8 -*-
// 条形屏桌面钢琴 UI。
//
// 版面（按 GX610 12 寸旋转后的逻辑分辨率 1920x140 计算）：
//   ┌──────────────────────────────────────────────────────────┐ y=0
//   │ 3px 呢毡条（真实钢琴键槽处的红呢，仅装饰，不吃触摸）      │
//   │ ▇ ▇  ▇ ▇ ▇   黑键 40x86，压在两白键交界正中               │
//   │                                                          │
//   │ 白键 30 个 × 64px = 1920，整除，无累计误差；键面高 140    │
//   │  C2  D   E   F  ...                        键名在底部     │
//   └──────────────────────────────────────────────────────────┘ y=140
//
// 交互要点：
//   - 按下反馈完全交给 LVGL 的 LV_STATE_PRESSED 样式，不经过事件回调，
//     手指落下当帧就变色，是这块屏上能做到的最短反馈路径。
//   - 去掉 LV_OBJ_FLAG_PRESS_LOCK：手指横向滑过时按压会依次转移到下一个键，
//     支持刮奏（glissando）；父对象去掉 SCROLLABLE，避免滑动被判成滚动手势。
//   - 触摸驱动经 LVGL indev 只上报单点，所以同一时刻只会有一个键被按下。
//
// 暂不加音效：事件回调里已留出 ui_piano_on_note() 的位置，接音频时直接填。

#include "ui_piano.h"

#include <stdio.h>
#include <string.h>

// ====== 键盘几何 ======
#define PIANO_WHITE_COUNT   30                 // 30 个白键 = 4 个八度 + C、D
#define PIANO_FIRST_OCTAVE  2                  // 最左白键为 C2
#define PIANO_BLACK_W_PCT   62                 // 黑键宽 = 白键宽的 62%
#define PIANO_BLACK_H_PCT   62                 // 黑键高 = 键面高的 62%
#define PIANO_FELT_H        3                  // 顶部呢毡条高度

// 每个八度里 5 个黑键分别压在第 0/1/3/4/5 个白键的右边界上
static const uint8_t k_black_after_white[5] = {0, 1, 3, 4, 5};
static const char k_white_letter[7] = {'C', 'D', 'E', 'F', 'G', 'A', 'B'};

// 白键 30 + 黑键 21
#define PIANO_KEY_MAX  (PIANO_WHITE_COUNT * 2)

typedef struct {
    lv_obj_t *btn;        // 键对象（直连模式手动置 LV_STATE_PRESSED）
    lv_obj_t *label;      // 键面上的音名标签（按下时换色）
    char name[8];         // 完整音名，例如 "C4" / "F#5"，供顶部读数使用
    int16_t midi;         // MIDI 音号，交给发声回调
    int16_t x, y, w, h;   // 键面矩形（逻辑坐标），直连模式几何命中用
    // 按住本键的手指数：触摸任务单写、LVGL 定时器只读，无需加锁
    volatile uint8_t press_count;
    bool black;
} piano_key_t;

static piano_key_t s_keys[PIANO_KEY_MAX];
static uint16_t s_key_count;
static ui_piano_note_cb_t s_note_cb;

// ---- 直连模式状态 ----
#define PIANO_FINGER_MAX  32          // TW31xx 触点 ID 为 5-bit
static bool s_direct_mode;
static int8_t s_finger_key[PIANO_FINGER_MAX];   // 触点 ID → 键索引，-1=无
static volatile int16_t s_last_key = -1;        // 最近一次 note_on 的键（读数气泡用）
static volatile uint8_t s_touch_count;          // 最近一帧的触点数（多点诊断显示）
static lv_timer_t *s_visual_timer;

// 白键在一个八度内的半音偏移：C D E F G A B
static const uint8_t k_white_semitone[7] = {0, 2, 4, 5, 7, 9, 11};

// MIDI 规范：C-1 = 0，故 C2 = 12*(2+1) + 0 = 36，A4 = 69 = 440Hz
static inline int piano_midi_of(int octave, int semitone)
{
    return 12 * (octave + 1) + semitone;
}

void ui_piano_set_note_cb(ui_piano_note_cb_t cb)
{
    s_note_cb = cb;
}
static lv_obj_t *s_readout;        // 顶部音名读数气泡（不可点击，不挡触摸）
static lv_obj_t *s_readout_label;

// ====== 配色 ======
#define COL_BG            0x0B0E13
#define COL_FELT          0x8E2B3A
#define COL_WHITE_TOP     0xFFFFFF
#define COL_WHITE_BOTTOM  0xDCE2EC
#define COL_WHITE_EDGE    0xA3ABB8
#define COL_WHITE_PR_TOP  0xB9D4FF
#define COL_WHITE_PR_BOT  0x5F92E6
#define COL_BLACK_TOP     0x3C424E
#define COL_BLACK_BOTTOM  0x090C11
#define COL_BLACK_PR_TOP  0x7EA0E4
#define COL_BLACK_PR_BOT  0x2F4E8C
#define COL_TEXT_WHITE_K  0x606B7B   // 白键上的音名
#define COL_TEXT_BLACK_K  0x9AA4B4   // 黑键上的音名
#define COL_TEXT_PRESSED  0xFFFFFF

static lv_style_t s_st_white, s_st_white_pr;
static lv_style_t s_st_black, s_st_black_pr;
static bool s_styles_inited;

static void piano_init_styles(void)
{
    if (s_styles_inited) {
        return;
    }
    s_styles_inited = true;

    // ---- 白键 ----
    lv_style_init(&s_st_white);
    lv_style_set_bg_opa(&s_st_white, LV_OPA_COVER);
    lv_style_set_bg_color(&s_st_white, lv_color_hex(COL_WHITE_TOP));
    lv_style_set_bg_grad_color(&s_st_white, lv_color_hex(COL_WHITE_BOTTOM));
    lv_style_set_bg_grad_dir(&s_st_white, LV_GRAD_DIR_VER);
    lv_style_set_border_width(&s_st_white, 1);
    lv_style_set_border_color(&s_st_white, lv_color_hex(COL_WHITE_EDGE));
    lv_style_set_border_opa(&s_st_white, LV_OPA_COVER);
    lv_style_set_radius(&s_st_white, 0);
    lv_style_set_pad_all(&s_st_white, 0);

    lv_style_init(&s_st_white_pr);
    lv_style_set_bg_color(&s_st_white_pr, lv_color_hex(COL_WHITE_PR_TOP));
    lv_style_set_bg_grad_color(&s_st_white_pr, lv_color_hex(COL_WHITE_PR_BOT));
    lv_style_set_border_color(&s_st_white_pr, lv_color_hex(COL_WHITE_PR_BOT));

    // ---- 黑键 ----
    lv_style_init(&s_st_black);
    lv_style_set_bg_opa(&s_st_black, LV_OPA_COVER);
    lv_style_set_bg_color(&s_st_black, lv_color_hex(COL_BLACK_TOP));
    lv_style_set_bg_grad_color(&s_st_black, lv_color_hex(COL_BLACK_BOTTOM));
    lv_style_set_bg_grad_dir(&s_st_black, LV_GRAD_DIR_VER);
    lv_style_set_border_width(&s_st_black, 1);
    lv_style_set_border_color(&s_st_black, lv_color_hex(0x000000));
    lv_style_set_border_opa(&s_st_black, LV_OPA_COVER);
    lv_style_set_radius(&s_st_black, 4);
    lv_style_set_pad_all(&s_st_black, 0);
    // 黑键要有立体感：底部投影落在白键上
    lv_style_set_shadow_width(&s_st_black, 8);
    lv_style_set_shadow_ofs_y(&s_st_black, 3);
    lv_style_set_shadow_opa(&s_st_black, LV_OPA_40);
    lv_style_set_shadow_color(&s_st_black, lv_color_hex(0x000000));

    lv_style_init(&s_st_black_pr);
    lv_style_set_bg_color(&s_st_black_pr, lv_color_hex(COL_BLACK_PR_TOP));
    lv_style_set_bg_grad_color(&s_st_black_pr, lv_color_hex(COL_BLACK_PR_BOT));
    lv_style_set_shadow_width(&s_st_black_pr, 2);
    lv_style_set_shadow_ofs_y(&s_st_black_pr, 1);
}

// 事件回调只负责顶部读数与标签换色；键面变色由 LV_STATE_PRESSED 样式即时完成。
static void piano_key_event_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    piano_key_t *key = (piano_key_t *)lv_event_get_user_data(e);
    if (!key) {
        return;
    }

    if (code == LV_EVENT_PRESSED) {
        if (s_readout_label) {
            lv_label_set_text(s_readout_label, key->name);
            lv_obj_remove_flag(s_readout, LV_OBJ_FLAG_HIDDEN);
        }
        if (key->label) {
            lv_obj_set_style_text_color(key->label,
                                        lv_color_hex(COL_TEXT_PRESSED), 0);
        }
        if (s_note_cb) {
            s_note_cb(key->midi, true);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_note_cb) {
            s_note_cb(key->midi, false);
        }
        if (s_readout) {
            lv_obj_add_flag(s_readout, LV_OBJ_FLAG_HIDDEN);
        }
        if (key->label) {
            lv_obj_set_style_text_color(
                key->label,
                lv_color_hex(key->black ? COL_TEXT_BLACK_K : COL_TEXT_WHITE_K), 0);
        }
    }
}

static lv_obj_t *piano_make_key(lv_obj_t *parent, bool black,
                                int32_t x, int32_t y, int32_t w, int32_t h,
                                const char *full_name, const char *face_text,
                                int midi)
{
    lv_obj_t *key = lv_obj_create(parent);
    lv_obj_remove_style_all(key);           // 丢掉主题默认边框/内边距/滚动条
    lv_obj_add_style(key, black ? &s_st_black : &s_st_white, LV_STATE_DEFAULT);
    lv_obj_add_style(key, black ? &s_st_black_pr : &s_st_white_pr, LV_STATE_PRESSED);
    lv_obj_set_pos(key, x, y);
    lv_obj_set_size(key, w, h);
    lv_obj_add_flag(key, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLLABLE);
    // 去掉按压锁定，手指横向滑过时按压会顺次转移到下一个键（刮奏）
    lv_obj_remove_flag(key, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_remove_flag(key, LV_OBJ_FLAG_CLICK_FOCUSABLE);

    piano_key_t *slot = &s_keys[s_key_count++];
    slot->btn = key;
    slot->black = black;
    slot->midi = (int16_t)midi;
    slot->x = (int16_t)x;
    slot->y = (int16_t)y;
    slot->w = (int16_t)w;
    slot->h = (int16_t)h;
    lv_strlcpy(slot->name, full_name, sizeof(slot->name));

    if (face_text && face_text[0]) {
        lv_obj_t *label = lv_label_create(key);
        lv_label_set_text(label, face_text);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(
            label, lv_color_hex(black ? COL_TEXT_BLACK_K : COL_TEXT_WHITE_K), 0);
        lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, -6);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
        slot->label = label;
    } else {
        slot->label = NULL;
    }

    lv_obj_add_event_cb(key, piano_key_event_cb, LV_EVENT_PRESSED, slot);
    lv_obj_add_event_cb(key, piano_key_event_cb, LV_EVENT_RELEASED, slot);
    lv_obj_add_event_cb(key, piano_key_event_cb, LV_EVENT_PRESS_LOST, slot);
    return key;
}

void ui_piano_create(lv_obj_t *parent)
{
    lv_obj_t *scr = parent ? parent : lv_screen_active();
    const int32_t scr_w = lv_obj_get_width(scr) > 0 ?
                          lv_obj_get_width(scr) :
                          lv_display_get_horizontal_resolution(NULL);
    const int32_t scr_h = lv_obj_get_height(scr) > 0 ?
                          lv_obj_get_height(scr) :
                          lv_display_get_vertical_resolution(NULL);

    piano_init_styles();
    s_key_count = 0;
    memset(s_keys, 0, sizeof(s_keys));

    // 屏幕本身不能可滚动，否则横向滑动会被判成滚动手势并撤销按压
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // 1920/30 = 64 整除；若换到别的宽度，用余数补在最后一个键上避免右侧留缝
    const int32_t white_w = scr_w / PIANO_WHITE_COUNT;
    const int32_t white_rem = scr_w - white_w * PIANO_WHITE_COUNT;
    const int32_t black_w = white_w * PIANO_BLACK_W_PCT / 100;
    const int32_t black_h = scr_h * PIANO_BLACK_H_PCT / 100;

    // ---- 白键 ----
    for (int32_t i = 0; i < PIANO_WHITE_COUNT; ++i) {
        const int32_t step = i % 7;
        const int32_t octave = PIANO_FIRST_OCTAVE + i / 7;
        const char letter = k_white_letter[step];

        char full[8];
        char face_buf[3] = {letter, '\0', '\0'};
        snprintf(full, sizeof(full), "%c%d", letter, (int)octave);
        // 只有 C 键标出八度号（真实钢琴的惯例），其余键只写音名
        const char *face = (letter == 'C') ? full : face_buf;

        const int32_t w = (i == PIANO_WHITE_COUNT - 1) ? white_w + white_rem : white_w;
        piano_make_key(scr, false, i * white_w, 0, w, scr_h, full, face,
                       piano_midi_of(octave, k_white_semitone[step]));
    }

    // ---- 顶部呢毡条：装饰，压在白键上、黑键下 ----
    lv_obj_t *felt = lv_obj_create(scr);
    lv_obj_remove_style_all(felt);
    lv_obj_set_pos(felt, 0, 0);
    lv_obj_set_size(felt, scr_w, PIANO_FELT_H);
    lv_obj_set_style_bg_color(felt, lv_color_hex(COL_FELT), 0);
    lv_obj_set_style_bg_opa(felt, LV_OPA_COVER, 0);
    lv_obj_remove_flag(felt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(felt, LV_OBJ_FLAG_SCROLLABLE);

    // ---- 黑键：后建 → 层级在上，压住白键交界 ----
    for (int32_t i = 0; i + 1 < PIANO_WHITE_COUNT; ++i) {
        const int32_t step = i % 7;
        bool has_black = false;
        for (size_t b = 0; b < sizeof(k_black_after_white); ++b) {
            if (k_black_after_white[b] == step) {
                has_black = true;
                break;
            }
        }
        if (!has_black) {
            continue;
        }

        const int32_t octave = PIANO_FIRST_OCTAVE + i / 7;
        char full[8];
        char face[4];
        snprintf(full, sizeof(full), "%c#%d", k_white_letter[step], (int)octave);
        snprintf(face, sizeof(face), "%c#", k_white_letter[step]);
        piano_make_key(scr, true,
                       (i + 1) * white_w - black_w / 2, 0,
                       black_w, black_h, full, face,
                       piano_midi_of(octave, k_white_semitone[step] + 1));
    }

    // ---- 顶部音名读数：按下时才显示，不可点击所以不遮挡触摸 ----
    s_readout = lv_obj_create(scr);
    lv_obj_remove_style_all(s_readout);
    lv_obj_set_size(s_readout, 150, 36);   // 容纳 "F#5 x10" 这类多点读数
    lv_obj_align(s_readout, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_set_style_radius(s_readout, 18, 0);
    lv_obj_set_style_bg_color(s_readout, lv_color_hex(0x141A26), 0);
    lv_obj_set_style_bg_opa(s_readout, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_readout, 1, 0);
    lv_obj_set_style_border_color(s_readout, lv_color_hex(0x4A5A7C), 0);
    lv_obj_remove_flag(s_readout, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_readout, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_readout, LV_OBJ_FLAG_HIDDEN);

    s_readout_label = lv_label_create(s_readout);
    lv_label_set_text(s_readout_label, "");
    lv_obj_set_style_text_font(s_readout_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_readout_label, lv_color_hex(0xE8F0FF), 0);
    lv_obj_center(s_readout_label);
    lv_obj_remove_flag(s_readout_label, LV_OBJ_FLAG_CLICKABLE);
}

// ==========================================================================
// 多点直连模式：绕过 LVGL 单指针 indev，触点集合直接驱动发声与键面视觉
// ==========================================================================

// 逻辑坐标 → 键索引。黑键浮在白键上方，先测黑键；白键全高，x 命中即得。
static int piano_hit_test(int32_t x, int32_t y)
{
    for (uint16_t i = 0; i < s_key_count; ++i) {
        const piano_key_t *k = &s_keys[i];
        if (k->black &&
            x >= k->x && x < k->x + k->w && y >= k->y && y < k->y + k->h) {
            return (int)i;
        }
    }
    for (uint16_t i = 0; i < s_key_count; ++i) {
        const piano_key_t *k = &s_keys[i];
        if (!k->black && x >= k->x && x < k->x + k->w) {
            return (int)i;
        }
    }
    return -1;
}

// 触摸任务上下文。只改计数 + 投递音符事件，不碰任何 LVGL API。
static void piano_key_down(int idx)
{
    piano_key_t *k = &s_keys[idx];
    // 两根手指按同一个键不重触发（真实钢琴同一根弦也只响一次）
    if (k->press_count++ == 0 && s_note_cb) {
        s_note_cb(k->midi, true);
    }
    s_last_key = (int16_t)idx;
}

static void piano_key_up(int idx)
{
    piano_key_t *k = &s_keys[idx];
    if (k->press_count > 0 && --k->press_count == 0 && s_note_cb) {
        s_note_cb(k->midi, false);
    }
}

// LVGL 任务上下文：把 press_count 快照同步到键面视觉与读数气泡。
// 单写单读的字节比较，最坏晚一个刷新周期（15ms），不需要锁。
static void piano_visual_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    static int16_t shown_key = -1;   // 读数气泡当前显示的键，-1=隐藏
    bool any_pressed = false;

    for (uint16_t i = 0; i < s_key_count; ++i) {
        piano_key_t *k = &s_keys[i];
        const bool want = k->press_count > 0;
        any_pressed |= want;
        const bool has = lv_obj_has_state(k->btn, LV_STATE_PRESSED);
        if (want == has) {
            continue;
        }
        if (want) {
            lv_obj_add_state(k->btn, LV_STATE_PRESSED);
        } else {
            lv_obj_remove_state(k->btn, LV_STATE_PRESSED);
        }
        if (k->label) {
            lv_obj_set_style_text_color(
                k->label,
                lv_color_hex(want ? COL_TEXT_PRESSED :
                             (k->black ? COL_TEXT_BLACK_K : COL_TEXT_WHITE_K)), 0);
        }
    }

    // 读数气泡：音名 + 实时触点数（"C4 x2"）。触点数直接来自控制器上报，
    // 按两根手指气泡仍是 "x1" 就说明 TP 固件只报单点，是硬件侧上限。
    const int16_t target = any_pressed ? s_last_key : -1;
    const uint8_t count = s_touch_count;
    static uint8_t shown_count;
    if (target != shown_key || (target >= 0 && count != shown_count)) {
        shown_key = target;
        shown_count = count;
        if (target >= 0) {
            char text[16];
            lv_snprintf(text, sizeof(text), "%s x%u", s_keys[target].name, count);
            lv_label_set_text(s_readout_label, text);
            lv_obj_remove_flag(s_readout, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_readout, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void ui_piano_enable_direct_touch(void)
{
    if (s_direct_mode || s_key_count == 0) {
        return;
    }
    memset(s_finger_key, -1, sizeof(s_finger_key));
    s_last_key = -1;
    // 键盘脱离 LVGL indev：不再 CLICKABLE，原 PRESSED/RELEASED 事件路径自然失效
    for (uint16_t i = 0; i < s_key_count; ++i) {
        lv_obj_remove_flag(s_keys[i].btn, LV_OBJ_FLAG_CLICKABLE);
    }
    s_visual_timer = lv_timer_create(piano_visual_timer_cb, 15, NULL);
    s_direct_mode = true;
}

void ui_piano_touch_update(const ui_piano_touch_t *points, int count)
{
    if (!s_direct_mode) {
        return;
    }
    s_touch_count = (uint8_t)(count < 0 ? 0 : count);

    bool seen[PIANO_FINGER_MAX] = {false};
    for (int i = 0; i < count && points; ++i) {
        const uint8_t id = points[i].id % PIANO_FINGER_MAX;
        seen[id] = true;
        const int key = piano_hit_test(points[i].x, points[i].y);
        const int old = s_finger_key[id];
        if (old == key) {
            continue;
        }
        // 同一根手指滑到新键：先放旧音再发新音（逐指刮奏）
        if (old >= 0) {
            piano_key_up(old);
        }
        if (key >= 0) {
            piano_key_down(key);
        }
        s_finger_key[id] = (int8_t)key;
    }

    // 本帧消失的触点 = 手指抬起
    for (int id = 0; id < PIANO_FINGER_MAX; ++id) {
        if (!seen[id] && s_finger_key[id] >= 0) {
            piano_key_up(s_finger_key[id]);
            s_finger_key[id] = -1;
        }
    }
}
