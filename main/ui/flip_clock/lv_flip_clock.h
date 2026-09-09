// -*- coding: utf-8 -*-
/**
 * @file lv_flip_clock.h
 * @brief LVGL 翻页时钟组件
 * @note 翻页节奏与 xiaozhi-2.2.4 分支对齐：线性折页、明暗遮罩、静态卡片投影和冒号渐变。
 */

#ifndef LV_FLIP_CLOCK_H
#define LV_FLIP_CLOCK_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

/**
 * 翻页数字块的句柄 (V31: 新增翻片遮罩和中缝高光)
 */
typedef struct {
    lv_obj_t * cont;

    // 静态背景
    lv_obj_t * top_bg;
    lv_obj_t * bot_bg;
    lv_obj_t * top_bg_lbl;
    lv_obj_t * bot_bg_lbl;
    lv_obj_t * top_bg_shadow_lbl;   // 🖥️ 浮雕阴影
    lv_obj_t * bot_bg_shadow_lbl;

    // 翻转的折页
    lv_obj_t * top_flap;
    lv_obj_t * bot_flap;
    lv_obj_t * top_flap_lbl;
    lv_obj_t * bot_flap_lbl;
    lv_obj_t * top_flap_shadow_lbl; // 🖥️ 浮雕阴影
    lv_obj_t * bot_flap_shadow_lbl;

#if LVGL_VERSION_MAJOR == 8
    // LVGL8 没有独立 Y 缩放，翻片使用预渲染位图并逐帧纵向重采样
    lv_obj_t * top_flap_canvas;
    lv_obj_t * bot_flap_canvas;
    uint8_t * top_flap_src_buf;
    uint8_t * bot_flap_src_buf;
    uint8_t * top_flap_frame_buf;
    uint8_t * bot_flap_frame_buf;
    uint8_t * flap_full_src_buf;
    int32_t flap_w;
    int32_t flap_half_h;
    const lv_font_t * flap_font;
#endif

    // 🎬 V31: 翻转特效层
    lv_obj_t * top_flap_overlay;    // 上半页渐暗遮罩
    lv_obj_t * bot_flap_overlay;    // 下半页渐暗遮罩
    lv_obj_t * split_highlight;     // ✨ 中缝高光

    int current_val;
    int anim_time_ms;
    bool animating;     // 🔒 动画进行中标志，防止竞态

    // 🛡️ V6 Fix: 显式追踪 lv_anim 句柄
    lv_anim_t * a_top_ptr;
    lv_anim_t * a_bot_ptr;

    // 🛡️ Bug Fix: 追踪延迟翻转定时器，防止 cleanup 后 UAF
    lv_timer_t * pending_timer;

    // 💾 延迟翻页参数内嵌于本结构，避免每次翻页 malloc 小内存块
    int pending_target_val;
    uint16_t pending_anim_ms;
} lv_flip_digit_t;

/**
 * @brief 创建一个翻页数字块
 */
lv_flip_digit_t * lv_flip_digit_create(lv_obj_t * parent, int32_t width, int32_t height, const lv_font_t * font);

/**
 * @brief 设置数字块的值 (带动画，使用默认单格时长)
 */
void lv_flip_digit_set_val(lv_flip_digit_t * digit, int val, uint32_t delay_ms);

/**
 * @brief 设置数字块的值 (带动画，可指定本段翻页总时长 ms)
 * @param anim_ms 单次翻页总时长；传 0 则使用 lv_flip_digit_create 时的默认时长
 */
void lv_flip_digit_set_val_anim(lv_flip_digit_t * digit, int val, uint32_t delay_ms, uint16_t anim_ms);

/**
 * @brief 设置数字块的值 (无动画，瞬间刷新)
 */
void lv_flip_digit_set_val_no_anim(lv_flip_digit_t * digit, int val);

/**
 * @brief 释放数字块
 */
void lv_flip_digit_del(lv_flip_digit_t * digit);

/**
 * @brief 销毁时钟资源
 */
void ui_flip_clock_destroy(void);

/**
 * @brief 显示时钟界面
 */
void ui_flip_clock_show(void);

/**
 * @brief 隐藏时钟界面
 */
void ui_flip_clock_hide(void);

/**
 * @brief 设置返回主屏回调
 */
void ui_flip_clock_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx);

/**
 * @brief 创建完整的组合时钟 HH:MM:SS
 */
void ui_flip_clock_create(lv_obj_t * parent);

/**
 * @brief 🎨 切换到下一个主题配色 (循环切换)
 * @note 需要在持有 LVGL 锁的状态下调用
 */
// 🎨 主屏配色跟随时钟主题：杰理版的 xz_ui_apply_theme 就是靠这个把状态栏、
//    文字和聊天气泡与时钟主题统一起来的，否则切主题后新旧配色会割裂。
typedef struct {
    lv_color_t bg;        // 屏幕/表情区底色
    lv_color_t surface2;  // 状态栏底色
    lv_color_t accent;    // 状态文本、待机大时钟
    lv_color_t subtext;   // 次要文字（状态栏时钟等）
} flip_theme_colors_t;

void ui_flip_clock_get_theme_colors(flip_theme_colors_t *out);
// 主题切换时回调，用于让主屏跟着换色
void ui_flip_clock_set_theme_changed_cb(void (*cb)(void));

void ui_flip_clock_next_theme(void);

/**
 * @brief 💾 将当前主题配置持久化保存到 NVS
 * @note 应在释放 LVGL 锁之后调用，避免阻塞渲染任务
 */
void ui_flip_clock_save_theme(void);

#ifdef __cplusplus
}
#endif

#endif // LV_FLIP_CLOCK_H
