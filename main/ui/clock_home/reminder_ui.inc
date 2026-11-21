// 列表、删除校验和两个入口沿用 XL 原版；仅适配当前弹窗尺寸与字体。
#define POPUP_BT_ROW_H 56
#define POPUP_H_REM 330
static void rem_row_del_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    /* 带上这一行当时显示的文本做校验,名次漂了就宁可不删(见 xz_reminder.h) */
    xz_reminder_cancel(idx, (idx >= 0 && idx < 8) ? s_rem_shown[idx] : NULL);
    s_rem_sig = 0xFFFFFFFFu;         /* 强制下一拍重建列表 */
    if (s_rem_poll) {
        lv_timer_ready(s_rem_poll);
    }
}
static void rem_fmt_remain(int s, char *out, int sz)
{
    if (s < 60) {
        snprintf(out, (size_t)sz, "%d秒后", s < 0 ? 0 : s);
    } else if (s < 3600) {
        snprintf(out, (size_t)sz, "%d分钟后", (s + 59) / 60);
    } else {
        snprintf(out, (size_t)sz, "%d小时%d分后", s / 3600, (s % 3600) / 60);
    }
}
static void rem_poll_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_rem_list) {
        return;
    }
    const flip_theme_t *th = theme_at(s_theme_idx);

    char texts[8][XZ_REM_TEXT_MAX];
    int  remains[8];
    int  repeats[8];
    int  hh[8], mm[8];
    int  n = xz_reminder_count();
    if (n > 8) {
        n = 8;
    }
    uint32_t sig = (uint32_t)n * 1000003u;
    for (int i = 0; i < n; i++) {
        texts[i][0] = '\0';
        remains[i] = 0;
        repeats[i] = 0;
        if (xz_reminder_get(i, texts[i], sizeof(texts[i]), &remains[i],
                            &repeats[i], &hh[i], &mm[i]) != 0) {
            n = i;
            break;
        }
        sig = sig * 131u + (uint32_t)(remains[i] / 60);
        sig = sig * 7u + (uint32_t)repeats[i];
        for (const char *p = texts[i]; *p; p++) {
            sig = sig * 31u + (uint8_t)*p;
        }
    }
    if (sig == s_rem_sig) {
        return;
    }
    s_rem_sig = sig;

    /*  记下这一屏各行显示的内容:用户点  时拿它去和引擎里的实际内容
     *    比对。序号是"按触发时刻排的名次"而不是稳定句柄,列表画好之后
     *    若有提醒到点被清掉,名次会整体前移,光凭序号会删错人。 */
    for (int i = 0; i < 8; i++) {
        if (i < n) {
            memcpy(s_rem_shown[i], texts[i], XZ_REM_TEXT_MAX);
        } else {
            s_rem_shown[i][0] = '\0';
        }
    }

    lv_obj_clean(s_rem_list);

    if (!n) {
        lv_obj_t *hint = lv_label_create(s_rem_list);
        lv_obj_set_style_text_font(hint, small_font(), 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(th->subtext), 0);
        lv_label_set_text(hint,
                          "暂无提醒任务\n\n对小智说:\n"
                          "“30分钟后提醒我开会”\n"
                          "“晚上八点提醒我吃药”\n"
                          "“每天早上七点叫我起床”");
        return;
    }

    for (int i = 0; i < n; i++) {
        lv_obj_t *row = lv_obj_create(s_rem_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), POPUP_BT_ROW_H);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(th->face_bot), 0);
        lv_obj_set_style_bg_opa(row, (lv_opa_t)190, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *l = lv_label_create(row);
        lv_obj_set_style_text_font(l, small_font(), 0);
        lv_obj_set_style_text_color(l, lv_color_hex(th->text), 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 320);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);
        /*  每天闹钟前面挂个铃铛并标出时刻,和一次性提醒一眼可分 */
        if (repeats[i]) {
            char nb[XZ_REM_TEXT_MAX + 24];
            // 中文字体不含铃铛码点，单独使用已有图标字体绘制，避免显示方框。
            lv_obj_t *bell = lv_label_create(row);
            lv_obj_set_style_text_font(bell, &lv_font_montserrat_24, 0);
            lv_label_set_text(bell, LV_SYMBOL_BELL);
            lv_obj_align(bell, LV_ALIGN_LEFT_MID, 12, 0);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 40, 0);
            lv_obj_set_width(l, 292);
            snprintf(nb, sizeof(nb), "%02d:%02d  %.47s",
                     hh[i], mm[i], texts[i]);
            lv_label_set_text(l, nb);
        } else {
            lv_label_set_text(l, texts[i]);
        }

        char rb[40];
        if (repeats[i]) {
            char tmp[24];
            rem_fmt_remain(remains[i], tmp, sizeof(tmp));
            snprintf(rb, sizeof(rb), "每天·%s", tmp);
        } else {
            rem_fmt_remain(remains[i], rb, sizeof(rb));
        }
        lv_obj_t *rl = lv_label_create(row);
        lv_obj_set_style_text_font(rl, small_font(), 0);
        lv_obj_set_style_text_color(rl, lv_color_hex(th->accent), 0);
        lv_label_set_text(rl, rb);
        lv_obj_align(rl, LV_ALIGN_RIGHT_MID, -52, 0);

        /*  删除:单独的小热区,别让整行可点(容易误删) */
        lv_obj_t *del = lv_obj_create(row);
        lv_obj_remove_style_all(del);
        lv_obj_set_size(del, 40, POPUP_BT_ROW_H);
        studio_add_wood_key(del, STUDIO_KEY_MAPLE);
        lv_obj_add_flag(del, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(del, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(del, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_add_event_cb(del, rem_row_del_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *x = lv_label_create(del);
        lv_obj_set_style_text_font(x, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(x, lv_color_hex(th->subtext), 0);
        lv_label_set_text(x, LV_SYMBOL_CLOSE);
        lv_obj_center(x);
    }
}
static void popup_build_rem_section(lv_obj_t *card, const flip_theme_t *th)
{
    (void)th;
    s_rem_list = lv_obj_create(card);
    lv_obj_remove_style_all(s_rem_list);
    /* 内容区高 = 卡高 - 上下 pad(52) - 标题(约 44) */
    lv_obj_set_size(s_rem_list, 580, POPUP_H_REM - 76);
    lv_obj_align(s_rem_list, LV_ALIGN_TOP_MID, 0, 66);
    lv_obj_set_flex_flow(s_rem_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_rem_list, 6, 0);
    lv_obj_set_scroll_dir(s_rem_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_rem_list, LV_SCROLLBAR_MODE_AUTO);

    s_rem_sig = 0xFFFFFFFFu;
    s_rem_poll = lv_timer_create(rem_poll_cb, 1000, NULL);
    lv_timer_ready(s_rem_poll);      /* 立刻画第一帧 */
}

static void rem_icon_cb(lv_event_t *e) {
    (void)e;
    popup_base("提醒任务");
    popup_build_rem_section(s_popup_card, theme_at(s_theme_idx));
}
static void build_reminder_icon(struct flip_clock *c)
{
    const flip_theme_t *th = theme_at(s_theme_idx);

    lv_obj_t *btn = lv_obj_create(c->controls_panel);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 56, 56);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);   /* 拦住父层的唤醒点击 */
    lv_obj_align(btn, LV_ALIGN_TOP_MID, -45, 2);   /* 只保留图标，中心间距加到 90px */
    lv_obj_add_event_cb(btn, rem_icon_cb, LV_EVENT_CLICKED, c);

    /* 仅保留透明点击热区：不画圆形底座、边框和外圈阴影。 */
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    c->rem_icon = home_icon_create(btn, HOME_ICON_PLAN,
                                   home_icon_line_color(th),
                                   home_icon_fill_color(th));

    /* 角标:任务数,没有任务时隐藏 */
    c->rem_badge = lv_label_create(btn);
    lv_obj_set_style_text_font(c->rem_badge, small_font(), 0);
    lv_obj_set_style_text_color(c->rem_badge, lv_color_hex(th->accent), 0);
    lv_label_set_text(c->rem_badge, "");
    lv_obj_add_flag(c->rem_badge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(c->rem_badge, LV_ALIGN_TOP_RIGHT, 0, -4);

    /*  每天闹钟图标 */
    lv_obj_t *abtn = lv_obj_create(c->controls_panel);
    lv_obj_remove_style_all(abtn);
    lv_obj_set_size(abtn, 56, 56);
    lv_obj_clear_flag(abtn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(abtn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(abtn, LV_ALIGN_TOP_MID, 45, 2);
    lv_obj_add_event_cb(abtn, rem_icon_cb, LV_EVENT_CLICKED, c);

    lv_obj_set_style_bg_opa(abtn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(abtn, 0, 0);
    lv_obj_set_style_shadow_width(abtn, 0, 0);
    c->alarm_icon = home_icon_create(abtn, HOME_ICON_ALARM,
                                     home_icon_line_color(th),
                                     home_icon_fill_color(th));

    c->alarm_badge = lv_label_create(abtn);
    lv_obj_set_style_text_font(c->alarm_badge, small_font(), 0);
    lv_obj_set_style_text_color(c->alarm_badge, lv_color_hex(th->accent), 0);
    lv_label_set_text(c->alarm_badge, "");
    lv_obj_add_flag(c->alarm_badge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(c->alarm_badge, LV_ALIGN_TOP_RIGHT, 0, -4);
}
static void refresh_reminder_icons(struct flip_clock *c) {
    {
        int total = xz_reminder_count();
        int daily = 0;
        for (int i = 0; i < total; i++) {
            int rep = 0;
            if (xz_reminder_get(i, NULL, 0, NULL, &rep, NULL, NULL) == 0 && rep) {
                daily++;
            }
        }
        int once = total - daily;
        /* 把两个数压进一个哨兵比较,省得存两份状态 */
        int sig = (s_theme_idx + 1) * 10000 + once * 100 + daily;
        if (sig != c->st_rem_cnt) {
            c->st_rem_cnt = sig;
            const flip_theme_t *tr = theme_at(s_theme_idx);

            if (c->rem_icon) {
                lv_obj_t *card = lv_obj_get_parent(c->rem_icon);
                lv_obj_set_style_bg_color(card, lv_color_hex(tr->edge_lo), 0);
                lv_obj_set_style_border_color(card, lv_color_hex(tr->edge_hi), 0);
                home_icon_set_palette(c->rem_icon,
                                      home_icon_line_color(tr),
                                      home_icon_fill_color(tr));
            }
            if (c->rem_badge) {
                if (once > 0) {
                    char b[16];
                    snprintf(b, sizeof(b), "%d", once);
                    lv_label_set_text(c->rem_badge, b);
                    lv_obj_clear_flag(c->rem_badge, LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_add_flag(c->rem_badge, LV_OBJ_FLAG_HIDDEN);
                }
            }
            if (c->alarm_icon) {
                lv_obj_t *card = lv_obj_get_parent(c->alarm_icon);
                lv_obj_set_style_bg_color(card, lv_color_hex(tr->edge_lo), 0);
                lv_obj_set_style_border_color(card, lv_color_hex(tr->edge_hi), 0);
                home_icon_set_palette(c->alarm_icon,
                                      home_icon_line_color(tr),
                                      home_icon_fill_color(tr));
            }
            if (c->alarm_badge) {
                if (daily > 0) {
                    char b[16];
                    snprintf(b, sizeof(b), "%d", daily);
                    lv_label_set_text(c->alarm_badge, b);
                    lv_obj_clear_flag(c->alarm_badge, LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_add_flag(c->alarm_badge, LV_OBJ_FLAG_HIDDEN);
                }
            }
        }
    }

}

void flip_clock_show_reminder_alert(const char *text) {
    // 前一个离线提示可能已超时但仍在屏幕上，替换它不能停止本次新铃声。
    s_rem_alert = false;
    popup_base("提醒时间到");
    s_rem_alert = true;
    lv_label_set_text(lv_obj_get_child(s_popup_close, 0), "知道了");
    lv_obj_t *label = lv_label_create(s_popup_card);
    lv_obj_set_width(label, 560);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(label, text);
    lv_obj_center(label);
}
