/**
 * @file lv_2048_game.c
 * @brief LVGL 2048 横屏小游戏实现 (1280x452 满屏版)
 *
 * 设计要点:
 *   - 棋盘 4 行 x 9 列 长方形 (924x414), 共 36 格
 *   - 整体 UI (棋盘 + 面板) 屏占比 ~89%
 *   - 方块 96x96, 根据数字位数自适应 30/48px 字体
 *   - 全部使用 LVGL 内置 Montserrat 字体 (14/30/48), 避免缺字问题
 *   - 自定义 PRESSED+RELEASED 滑动识别 (LVGL 9 内置 gesture 阈值偏严)
 */

#include "lv_2048_game.h"
#include "app_screen.h"
#include "app_assets.h"
#include "studio_style.h"

LV_IMAGE_DECLARE(studio_tile_grain);

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"

static const char * TAG = "2048";

// 🎯 棋盘维度 (长方形: 4 行 x 9 列, 共 36 格)
#define BOARD_ROWS    4
#define BOARD_COLS    9
#define TILE_COUNT    (BOARD_ROWS * BOARD_COLS)
#define BOARD_LINE_MAX      (BOARD_COLS > BOARD_ROWS ? BOARD_COLS : BOARD_ROWS)

// 🎯 棋盘几何 (高度 414, 宽度 924)
#define TILE_PX       96
#define TILE_GAP      6
#define BOARD_PADDING 6
#define BOARD_W       (TILE_PX * BOARD_COLS + TILE_GAP * (BOARD_COLS - 1) + BOARD_PADDING * 2)
#define BOARD_H       (TILE_PX * BOARD_ROWS + TILE_GAP * (BOARD_ROWS - 1) + BOARD_PADDING * 2)

// 🖥️ 1280x452 横屏布局 (左 12 + 棋盘 924 + 间隙 16 + 面板 316 + 右 12 = 1280)
#define EDGE_MARGIN    12
#define PANEL_GAP      16
#define PANEL_W        (1280 - EDGE_MARGIN * 2 - BOARD_W - PANEL_GAP)  // 316
#define PANEL_H        BOARD_H                                          // 414

#define SCORE_BOX_W    138
#define SCORE_BOX_H    72
#define SCORE_BOX_GAP  12
#define BUTTON_H       80

// 🖐️ 自定义滑动识别 (距离阈值, 单位: px)
#define SWIPE_MIN_DISTANCE 30

static void label_fit_box(lv_obj_t * label, int32_t width, lv_text_align_t align) {
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, align, 0);
}

static lv_obj_t * s_root = NULL;
static lv_obj_t * s_board = NULL;
static lv_obj_t * s_tiles[TILE_COUNT] = {0};
static lv_obj_t * s_tile_labels[TILE_COUNT] = {0};
static lv_obj_t * s_score_label = NULL;
static lv_obj_t * s_best_label = NULL;
static lv_obj_t * s_status_label = NULL;

static uint16_t s_cells[TILE_COUNT] = {0};
static uint16_t s_rendered_cells[TILE_COUNT] = {0};
static uint32_t s_score = 0;
static uint32_t s_best = 0;
static uint32_t s_rendered_score = UINT32_MAX;
static uint32_t s_rendered_best = UINT32_MAX;
static int s_rendered_status = -1;
static bool s_game_over = false;
static bool s_game_win = false;

// 🖐️ 滑动识别状态 (按下时记录起点, 松开时计算位移与方向)
static int16_t s_press_x = 0;
static int16_t s_press_y = 0;
static bool s_press_active = false;

static int idx_of(int row, int col) {
    return row * BOARD_COLS + col;
}

static lv_color_t tile_color(uint16_t value) {
    switch (value) {
    case 0:    return lv_color_hex(0x74533D);
    case 2:    return lv_color_hex(STUDIO_PAPER);
    case 4:    return lv_color_hex(0xE8CDA4);
    case 8:    return lv_color_hex(0xE2A762);
    case 16:   return lv_color_hex(0xC8814F);
    case 32:   return lv_color_hex(0xA75F3D);
    case 64:   return lv_color_hex(0x924931);
    case 128:  return lv_color_hex(0x806737);
    case 256:  return lv_color_hex(0x746037);
    case 512:  return lv_color_hex(0x676039);
    case 1024: return lv_color_hex(0x555637);
    case 2048: return lv_color_hex(0x404A32);
    default:   return lv_color_hex(0x383527);
    }
}

static lv_color_t tile_text_color(uint16_t value) {
    return value <= 16 ? lv_color_hex(STUDIO_INK) : lv_color_hex(STUDIO_PAPER);
}

static void mark_full_refresh(void) {
    // 🔄 强制下一帧刷新全部格子，避免重建/重开后沿用旧的渲染缓存。
    for (int i = 0; i < TILE_COUNT; i++) {
        s_rendered_cells[i] = UINT16_MAX;
    }
    s_rendered_score = UINT32_MAX;
    s_rendered_best = UINT32_MAX;
    s_rendered_status = -1;
}

// 🔤 根据数字位数选择字体: 1-2 位用 48px, 3-4 位用 30px (避免溢出)
static const lv_font_t * tile_font(uint16_t value) {
    return value < 100 ? app_assets_font_number_40() : app_assets_font_number_24();
}

static void update_status_text(void) {
    if (!s_status_label) {
        return;
    }

    int status = 0;
    if (s_game_win) {
        status = 2;
    } else if (s_game_over) {
        status = 1;
    }

    if (s_rendered_status == status) {
        return;
    }
    s_rendered_status = status;

    if (status == 2) {
        lv_label_set_text(s_status_label, "达成 2048!");
    } else if (status == 1) {
        lv_label_set_text(s_status_label, "游戏结束");
    } else {
        lv_label_set_text(s_status_label, "滑动移动");
    }
}

static void refresh_ui(void) {
    char buf[16];

    if (s_score > s_best) {
        s_best = s_score;
    }

    if (s_score_label && s_rendered_score != s_score) {
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)s_score);
        lv_label_set_text(s_score_label, buf);
        s_rendered_score = s_score;
    }
    if (s_best_label && s_rendered_best != s_best) {
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)s_best);
        lv_label_set_text(s_best_label, buf);
        s_rendered_best = s_best;
    }

    for (int i = 0; i < TILE_COUNT; i++) {
        uint16_t value = s_cells[i];
        if (s_rendered_cells[i] == value) {
            continue;
        }

        lv_obj_t * tile = s_tiles[i];
        lv_obj_t * label = s_tile_labels[i];
        if (!tile || !label) {
            continue;
        }

        lv_obj_set_style_bg_color(tile, tile_color(value), 0);
        lv_obj_set_style_bg_image_src(tile, value ? &studio_tile_grain : NULL, 0);
        lv_obj_set_style_text_color(label, tile_text_color(value), 0);
        lv_obj_set_style_text_font(label, tile_font(value), 0);
        if (value == 0) {
            lv_label_set_text(label, "");
        } else {
            snprintf(buf, sizeof(buf), "%u", value);
            lv_label_set_text(label, buf);
        }
        s_rendered_cells[i] = value;
    }

    update_status_text();
}

static int empty_count(void) {
    int count = 0;
    for (int i = 0; i < TILE_COUNT; i++) {
        if (s_cells[i] == 0) {
            count++;
        }
    }
    return count;
}

static void add_random_tile(void) {
    int count = empty_count();
    if (count <= 0) {
        return;
    }

    int pick = (int)(esp_random() % (uint32_t)count);
    for (int i = 0; i < TILE_COUNT; i++) {
        if (s_cells[i] != 0) {
            continue;
        }
        if (pick == 0) {
            s_cells[i] = (esp_random() % 10 == 0) ? 4 : 2;
            return;
        }
        pick--;
    }
}

static bool has_moves(void) {
    if (empty_count() > 0) {
        return true;
    }

    for (int row = 0; row < BOARD_ROWS; row++) {
        for (int col = 0; col < BOARD_COLS; col++) {
            uint16_t value = s_cells[idx_of(row, col)];
            if (col + 1 < BOARD_COLS && value == s_cells[idx_of(row, col + 1)]) {
                return true;
            }
            if (row + 1 < BOARD_ROWS && value == s_cells[idx_of(row + 1, col)]) {
                return true;
            }
        }
    }
    return false;
}

// 把一行/一列向起点方向滑动并合并 (返回是否真的发生变化)
static bool slide_line(uint16_t * line, int len) {
    uint16_t old[BOARD_LINE_MAX];
    uint16_t packed[BOARD_LINE_MAX] = {0};
    int out = 0;
    bool merged[BOARD_LINE_MAX] = {false};

    for (int i = 0; i < len; i++) {
        old[i] = line[i];
    }

    for (int i = 0; i < len; i++) {
        uint16_t value = line[i];
        if (value == 0) {
            continue;
        }

        if (out > 0 && packed[out - 1] == value && !merged[out - 1]) {
            packed[out - 1] *= 2;
            merged[out - 1] = true;
            s_score += packed[out - 1];
            if (packed[out - 1] == 2048) {
                s_game_win = true;
            }
        } else {
            packed[out++] = value;
        }
    }

    bool changed = false;
    for (int i = 0; i < len; i++) {
        line[i] = packed[i];
        if (old[i] != packed[i]) {
            changed = true;
        }
    }
    return changed;
}

static bool move_board(lv_dir_t dir) {
    bool moved = false;
    uint16_t line[BOARD_LINE_MAX];

    // 横向移动 (LEFT/RIGHT): 外层固定行, 内层遍历列
    // 纵向移动 (TOP/BOTTOM): 外层固定列, 内层遍历行
    bool horizontal = (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT);
    int outer = horizontal ? BOARD_ROWS : BOARD_COLS;
    int inner = horizontal ? BOARD_COLS : BOARD_ROWS;

    for (int fixed = 0; fixed < outer; fixed++) {
        for (int i = 0; i < inner; i++) {
            switch (dir) {
            case LV_DIR_LEFT:
                line[i] = s_cells[idx_of(fixed, i)];
                break;
            case LV_DIR_RIGHT:
                line[i] = s_cells[idx_of(fixed, inner - 1 - i)];
                break;
            case LV_DIR_TOP:
                line[i] = s_cells[idx_of(i, fixed)];
                break;
            case LV_DIR_BOTTOM:
                line[i] = s_cells[idx_of(inner - 1 - i, fixed)];
                break;
            default:
                return false;
            }
        }

        bool line_moved = slide_line(line, inner);
        moved = moved || line_moved;

        for (int i = 0; i < inner; i++) {
            switch (dir) {
            case LV_DIR_LEFT:
                s_cells[idx_of(fixed, i)] = line[i];
                break;
            case LV_DIR_RIGHT:
                s_cells[idx_of(fixed, inner - 1 - i)] = line[i];
                break;
            case LV_DIR_TOP:
                s_cells[idx_of(i, fixed)] = line[i];
                break;
            case LV_DIR_BOTTOM:
                s_cells[idx_of(inner - 1 - i, fixed)] = line[i];
                break;
            default:
                break;
            }
        }
    }

    return moved;
}

static void handle_move(lv_dir_t dir) {
    if (s_game_over) {
        return;
    }

    if (!move_board(dir)) {
        refresh_ui();
        return;
    }

    add_random_tile();
    s_game_over = !has_moves();
    refresh_ui();
}

// 🖐️ 自定义滑动识别: 按下时记录起点, 松开时按位移最大轴判定方向
//    比 LVGL 内置 gesture 更可控 (阈值低, 不依赖速度)
static void root_event_cb(lv_event_t * e) {
    lv_event_stop_bubbling(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t * indev = lv_event_get_indev(e);

    if (code == LV_EVENT_PRESSED) {
        if (indev) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            s_press_x = p.x;
            s_press_y = p.y;
            s_press_active = true;
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_press_active && indev) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int dx = (int)p.x - (int)s_press_x;
            int dy = (int)p.y - (int)s_press_y;
            int adx = dx < 0 ? -dx : dx;
            int ady = dy < 0 ? -dy : dy;
            if (adx >= SWIPE_MIN_DISTANCE || ady >= SWIPE_MIN_DISTANCE) {
                lv_dir_t dir;
                if (adx > ady) {
                    dir = dx > 0 ? LV_DIR_RIGHT : LV_DIR_LEFT;
                } else {
                    dir = dy > 0 ? LV_DIR_BOTTOM : LV_DIR_TOP;
                }
                ESP_LOGI(TAG, "🖐️ 滑动 dx=%d dy=%d dir=%d", dx, dy, (int)dir);
                handle_move(dir);
            }
        }
        s_press_active = false;
    } else if (code == LV_EVENT_LONG_PRESSED) {
        ui_2048_game_reset();
        s_press_active = false;
    }
}

static void reset_event_cb(lv_event_t * e) {
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_2048_game_reset();
    }
}

static void back_event_cb(lv_event_t * e) {
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        app_back_to_menu();
    }
}

// 📦 创建分数显示框 (标题 + 数值, 上下叠放)
static lv_obj_t * create_score_box(lv_obj_t * parent, const char * title) {
    lv_obj_t * box = lv_obj_create(parent);
    lv_obj_set_size(box, SCORE_BOX_W, SCORE_BOX_H);
    lv_obj_set_style_radius(box, 8, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x74533D), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 4, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * title_label = lv_label_create(box);
    lv_label_set_text(title_label, title);
    lv_obj_set_style_text_color(title_label, lv_color_hex(STUDIO_LINEN), 0);
    lv_obj_set_style_text_font(title_label, app_assets_font_ui_25(), 0);
    label_fit_box(title_label, SCORE_BOX_W - 8, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(title_label, LV_ALIGN_TOP_MID, 0, 2);

    lv_obj_t * value_label = lv_label_create(box);
    lv_label_set_text(value_label, "0");
    lv_obj_set_style_text_color(value_label, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_text_font(value_label, app_assets_font_number_24(), 0);
    label_fit_box(value_label, SCORE_BOX_W - 8, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(value_label, LV_ALIGN_BOTTOM_MID, 0, 0);

    return value_label;
}

static void build_ui(lv_obj_t * parent) {
    // 🎨 根容器 (全屏，暖木背景, 接管手势/长按)
    s_root = lv_obj_create(parent);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, lv_color_hex(STUDIO_LINEN), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_root);
    // 🖐️ 自定义滑动识别 (PRESSED + RELEASED), 不依赖 LVGL 内置 gesture
    lv_obj_add_event_cb(s_root, root_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_root, root_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_root, root_event_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s_root, root_event_cb, LV_EVENT_LONG_PRESSED, NULL);

    studio_add_backdrop(s_root);

    // 🎯 棋盘 (左侧长方形, 4 行 x 9 列 = 36 格, 垂直居中)
    s_board = lv_obj_create(s_root);
    lv_obj_set_size(s_board, BOARD_W, BOARD_H);
    lv_obj_align(s_board, LV_ALIGN_LEFT_MID, EDGE_MARGIN, 0);
    lv_obj_set_style_radius(s_board, 10, 0);
    lv_obj_set_style_bg_color(s_board, lv_color_hex(STUDIO_WALNUT), 0);
    lv_obj_set_style_bg_opa(s_board, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_board, 0, 0);
    lv_obj_set_style_pad_all(s_board, BOARD_PADDING, 0);
    lv_obj_remove_flag(s_board, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_board, LV_OBJ_FLAG_CLICKABLE);

    for (int row = 0; row < BOARD_ROWS; row++) {
        for (int col = 0; col < BOARD_COLS; col++) {
            int i = idx_of(row, col);
            lv_obj_t * tile = lv_obj_create(s_board);
            lv_obj_set_size(tile, TILE_PX, TILE_PX);
            lv_obj_set_pos(tile, col * (TILE_PX + TILE_GAP),
                                 row * (TILE_PX + TILE_GAP));
            lv_obj_set_style_radius(tile, 8, 0);
            lv_obj_set_style_border_width(tile, 0, 0);
            lv_obj_set_style_pad_all(tile, 0, 0);
            lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(tile, LV_OBJ_FLAG_CLICKABLE);

            lv_obj_t * label = lv_label_create(tile);
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_font(label, app_assets_font_number_40(), 0);
            lv_obj_center(label);
            s_tiles[i] = tile;
            s_tile_labels[i] = label;
        }
    }

    // 🪟 右侧面板 (476×440, 与棋盘等高)
    lv_obj_t * panel = lv_obj_create(s_root);
    lv_obj_set_size(panel, PANEL_W, PANEL_H);
    lv_obj_align(panel, LV_ALIGN_RIGHT_MID, -EDGE_MARGIN, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(STUDIO_WALNUT), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, 10, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 14, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_CLICKABLE);

    // 🏷️ 标题 "2048"
    lv_obj_t * title = lv_label_create(panel);
    lv_label_set_text(title, "2048");
    lv_obj_set_style_text_color(title, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_text_font(title, app_assets_font_number_40(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 0);

    // 副标题
    lv_obj_t * subtitle = lv_label_create(panel);
    lv_label_set_text(subtitle, "滑动合并");
    lv_obj_set_style_text_color(subtitle, lv_color_hex(STUDIO_LINEN), 0);
    lv_obj_set_style_text_font(subtitle, app_assets_font_ui_25(), 0);
    label_fit_box(subtitle, PANEL_W - 28, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(subtitle, LV_ALIGN_TOP_LEFT, 2, 56);

    // 🎯 分数框 (副标题下方, 并排两个)
    s_score_label = create_score_box(panel, "分数");
    lv_obj_align(lv_obj_get_parent(s_score_label), LV_ALIGN_TOP_LEFT, 0, 84);

    s_best_label = create_score_box(panel, "最佳");
    lv_obj_align(lv_obj_get_parent(s_best_label), LV_ALIGN_TOP_RIGHT, 0, 84);

    // 📢 状态文字 (面板中央, 大字号)
    s_status_label = lv_label_create(panel);
    lv_label_set_text(s_status_label, "滑动移动");
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_text_font(s_status_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_status_label, PANEL_W - 28, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(s_status_label, LV_ALIGN_CENTER, 0, 16);

    // 🔄 底部按钮区: 左 BACK + 右 NEW GAME
    int btn_inner_w = PANEL_W - 28;          // 内宽
    int half_w = (btn_inner_w - 12) / 2;      // 中间留 12 间隙

    lv_obj_t * back_btn = lv_button_create(panel);
    studio_add_wood_key(back_btn, STUDIO_KEY_WALNUT);
    lv_obj_set_size(back_btn, half_w, BUTTON_H);
    lv_obj_align(back_btn, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_radius(back_btn, 10, 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(STUDIO_INK), 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(STUDIO_GLASS), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_add_event_cb(back_btn, back_event_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * back_text = lv_label_create(back_btn);
    lv_label_set_text(back_text, "菜单");
    lv_obj_set_style_text_color(back_text, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_text_font(back_text, app_assets_font_ui_25(), 0);
    label_fit_box(back_text, half_w - 12, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_pad_all(back_text, 0, 0);
    lv_obj_center(back_text);

    lv_obj_t * reset_btn = lv_button_create(panel);
    studio_add_wood_key(reset_btn, STUDIO_KEY_HONEY);
    lv_obj_set_size(reset_btn, half_w, BUTTON_H);
    lv_obj_align(reset_btn, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_radius(reset_btn, 10, 0);
    lv_obj_set_style_bg_color(reset_btn, lv_color_hex(0xE2A762), 0);
    lv_obj_set_style_bg_color(reset_btn, lv_color_hex(STUDIO_RIM), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(reset_btn, 0, 0);
    lv_obj_set_style_shadow_width(reset_btn, 0, 0);
    lv_obj_add_event_cb(reset_btn, reset_event_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * reset_text = lv_label_create(reset_btn);
    lv_label_set_text(reset_text, "新局");
    lv_obj_set_style_text_color(reset_text, lv_color_hex(STUDIO_INK), 0);
    lv_obj_set_style_text_font(reset_text, app_assets_font_ui_25(), 0);
    label_fit_box(reset_text, half_w - 12, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_pad_all(reset_text, 0, 0);
    lv_obj_center(reset_text);
}

void ui_2048_game_reset(void) {
    memset(s_cells, 0, sizeof(s_cells));
    s_score = 0;
    s_game_over = false;
    s_game_win = false;
    add_random_tile();
    add_random_tile();
    mark_full_refresh();
    refresh_ui();
    ESP_LOGI(TAG, "✅ 2048 已重开 (%dx%d)", BOARD_ROWS, BOARD_COLS);
}

void ui_2048_game_destroy(void) {
    if (s_root) {
        lv_obj_delete(s_root);
    }

    s_root = NULL;
    s_board = NULL;
    s_score_label = NULL;
    s_best_label = NULL;
    s_status_label = NULL;
    memset(s_tiles, 0, sizeof(s_tiles));
    memset(s_tile_labels, 0, sizeof(s_tile_labels));
    mark_full_refresh();
}

void ui_2048_game_create(lv_obj_t * parent) {
    ESP_LOGI(TAG, "🧩 创建 2048 横屏小游戏 (棋盘 %dx%d, %dx%d 像素)",
             BOARD_ROWS, BOARD_COLS, BOARD_W, BOARD_H);
    ui_2048_game_destroy();
    build_ui(parent);
    mark_full_refresh();
    ui_2048_game_reset();
}
