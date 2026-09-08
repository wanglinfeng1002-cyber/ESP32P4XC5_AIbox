/**
 * @file lv_breakout.c
 * @brief Block Breaker 风格打砖块 (1280x452 横屏)
 *
 * 功能 (相对经典 Breakout 增强):
 *   - 多球: 同时最多 5 个球, MULTI 道具触发分裂
 *   - 道具系统: 5 种 (多球/加宽/缩短/慢球/加命), 12% 砖碎概率掉落
 *   - 多重砖: HP 1/2/3, 击中减 HP, 颜色按 HP 变化
 *   - 特殊砖: SPEED (击中加速), EXPLODE (3x3 连锁爆炸)
 *   - 关卡: 3 关递进 layout, 全消进下一关
 *   - 球拍宽度可变 (140 / 200 / 80), 道具计时恢复
 *
 * 设计:
 *   - 球 / 砖 / 道具 使用 blockbreaker.co 精灵图裁剪贴图, 球拍保留轻量图元
 *   - 运行期只移动对象和切换图片源, 不做 PNG 解码
 *   - lv_timer 16ms (~60Hz) 驱动物理, 道具下落 vy=2
 */

#include "lv_breakout.h"
#include "app_page_runtime.h"
#include "app_screen.h"
#include "app_assets.h"
#include "breakout_assets.h"
#include "lv_main_menu.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"

static const char * TAG = "breakout";

#define SCREEN_W           1280
#define SCREEN_H           452
#define TOP_BAR_H          50

#define PADDLE_W_DEFAULT   140
#define PADDLE_W_WIDE      210
#define PADDLE_W_SHRINK    80
#define PADDLE_H           16
#define PADDLE_Y           410
#define PADDLE_LANE_Y      388
#define PADDLE_LANE_H      58
#define PADDLE_MOVE_STEP   3

#define BALL_SIZE          24
#define BALL_VY_INIT       (-6)
#define BALL_VX_INIT       4
#define BALL_VMAX          11

#define BRICK_ROWS         6
#define BRICK_COLS         16
#define BRICK_W            60
#define BRICK_H            32
#define BRICK_GAP          4
#define BRICK_OFFSET_X     ((SCREEN_W - (BRICK_COLS * BRICK_W + (BRICK_COLS - 1) * BRICK_GAP)) / 2)
#define BRICK_OFFSET_Y     (TOP_BAR_H + 14)

#define MAX_BALLS          5
#define MAX_POWERUPS       6

#define POWERUP_W          24
#define POWERUP_H          24
#define POWERUP_VY         2
#define POWERUP_DROP_PCT   12         // 砖碎掉落概率 (%)

#define EFFECT_WIDE_FRAMES   600       // 10s @ 60Hz
#define EFFECT_SHRINK_FRAMES 480       // 8s
#define EFFECT_SLOW_FRAMES   360       // 6s

#define INITIAL_LIVES      3
#define MAX_LEVEL          3
#define NUM_STARS          18

static void label_fit_box(lv_obj_t * label, int32_t width, lv_text_align_t align) {
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, align, 0);
}

typedef enum {
    BRICK_NORMAL = 0,    // HP=1
    BRICK_HARD,          // HP=2
    BRICK_TOUGH,         // HP=3
    BRICK_MULTI,         // 击碎后掉落多球道具
    BRICK_WIDE,          // 击碎后掉落加宽道具
    BRICK_SHRINK,        // 击碎后掉落缩短道具
    BRICK_SLOW,          // 击碎后掉落慢速道具
    BRICK_LIFE,          // 击碎后掉落生命道具
    BRICK_SPEED,         // 击中后球速度提升
    BRICK_EXPLODE,       // 击中后 3x3 连锁
} brick_kind_t;

typedef enum {
    POWERUP_NONE = -1,
    POWERUP_MULTI = 0,
    POWERUP_WIDE,
    POWERUP_SHRINK,
    POWERUP_SLOW,
    POWERUP_LIFE,
    POWERUP_KIND_COUNT,
} powerup_kind_t;

typedef struct {
    int x, y;
    int vx, vy;
    bool active;
    lv_obj_t * obj;
} ball_t;

typedef struct {
    int x, y;
    int hp, max_hp;
    brick_kind_t kind;
    bool alive;
    lv_obj_t * obj;
} brick_t;

typedef struct {
    int x, y;
    powerup_kind_t kind;
    bool active;
    lv_obj_t * obj;
    lv_obj_t * label;
} powerup_t;

static lv_obj_t * s_root = NULL;
static lv_obj_t * s_paddle_lane = NULL;
static lv_obj_t * s_paddle = NULL;
static lv_obj_t * s_score_label = NULL;
static lv_obj_t * s_lives_label = NULL;
static lv_obj_t * s_level_label = NULL;
static lv_obj_t * s_status_label = NULL;
static lv_obj_t * s_effect_label = NULL;
static lv_obj_t * s_pause_label = NULL;
static lv_obj_t * s_sound_icon = NULL;
static lv_timer_t * s_timer = NULL;

static int s_paddle_x;
static int s_paddle_w;
static ball_t s_balls[MAX_BALLS];
static brick_t s_bricks[BRICK_ROWS * BRICK_COLS];
static powerup_t s_powerups[MAX_POWERUPS];

static int s_score = 0;
static int s_lives = INITIAL_LIVES;
static int s_level = 1;
static int s_alive_count = 0;
static bool s_game_over = false;
static bool s_won = false;
static bool s_started = false;
static bool s_paused = false;
static bool s_sound_on = true;

static int s_wide_timer = 0;
static int s_shrink_timer = 0;
static int s_slow_timer = 0;
static int s_rendered_score = -1;
static int s_rendered_lives = -1;
static int s_rendered_level = -1;
static powerup_kind_t s_rendered_effect_kind = POWERUP_NONE;
static int s_rendered_effect_seconds = -1;

static void invalidate_hud_cache(void) {
    // 🧪 重开/重建关卡时强制刷新 HUD，平时只更新真正变化的文字。
    s_rendered_score = -1;
    s_rendered_lives = -1;
    s_rendered_level = -1;
    s_rendered_effect_kind = POWERUP_NONE;
    s_rendered_effect_seconds = -1;
}

// 触摸抖动过滤: 上次触摸 x; -1 表示新一次按下, 不参考历史
static int s_last_touch_x = -1;
#define PADDLE_TOUCH_JUMP_LIMIT 400  // 一帧触摸坐标跳变超此值视为异常, 忽略

// =====================================================================
// 工具
// =====================================================================

static lv_obj_t * make_image_obj(lv_obj_t * parent, const lv_image_dsc_t * src) {
    lv_obj_t * img = lv_image_create(parent);
    lv_image_set_src(img, src);
    lv_image_set_antialias(img, false);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

static void show_status(const char * text, uint32_t color_hex) {
    if (!s_status_label) return;
    lv_label_set_text(s_status_label, text);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(color_hex), 0);
    lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
}
static void hide_status(void) {
    if (s_status_label) lv_obj_add_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
}

static void update_hud(void) {
    char buf[32];
    if (s_score_label && s_rendered_score != s_score) {
        snprintf(buf, sizeof(buf), "%05d", s_score);
        lv_label_set_text(s_score_label, buf);
        s_rendered_score = s_score;
    }
    if (s_lives_label && s_rendered_lives != s_lives) {
        snprintf(buf, sizeof(buf), "生命 %d", s_lives);
        lv_label_set_text(s_lives_label, buf);
        s_rendered_lives = s_lives;
    }
    if (s_level_label && s_rendered_level != s_level) {
        snprintf(buf, sizeof(buf), "第 %d/%d 关", s_level, MAX_LEVEL);
        lv_label_set_text(s_level_label, buf);
        s_rendered_level = s_level;
    }

    if (!s_effect_label) return;
    powerup_kind_t effect_kind = POWERUP_NONE;
    int effect_seconds = 0;
    const char * effect_name = NULL;
    uint32_t effect_color = 0xF7F1E8;
    if (s_wide_timer > 0) {
        effect_kind = POWERUP_WIDE;
        effect_seconds = (s_wide_timer + 59) / 60;
        effect_name = "加宽";
        effect_color = 0x66BB6A;
    } else if (s_shrink_timer > 0) {
        effect_kind = POWERUP_SHRINK;
        effect_seconds = (s_shrink_timer + 59) / 60;
        effect_name = "缩短";
        effect_color = 0xEF5350;
    } else if (s_slow_timer > 0) {
        effect_kind = POWERUP_SLOW;
        effect_seconds = (s_slow_timer + 59) / 60;
        effect_name = "减速";
        effect_color = 0xAB47BC;
    }

    if (effect_kind == POWERUP_NONE) {
        if (s_rendered_effect_kind != POWERUP_NONE) {
            s_rendered_effect_kind = POWERUP_NONE;
            s_rendered_effect_seconds = -1;
        }
        lv_obj_add_flag(s_effect_label, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    if (s_rendered_effect_kind != effect_kind || s_rendered_effect_seconds != effect_seconds) {
        snprintf(buf, sizeof(buf), "%s %ds", effect_name, effect_seconds);
        lv_label_set_text(s_effect_label, buf);
        lv_obj_set_style_text_color(s_effect_label, lv_color_hex(effect_color), 0);
        lv_obj_remove_flag(s_effect_label, LV_OBJ_FLAG_HIDDEN);
        s_rendered_effect_kind = effect_kind;
        s_rendered_effect_seconds = effect_seconds;
    }
}

static void update_sound_icon(void) {
    if (!s_sound_icon) return;
    lv_image_set_src(s_sound_icon, s_sound_on ? &breakout_icon_sound_on : &breakout_icon_sound_off);
}

static void set_paused(bool paused) {
    if (s_game_over || !s_started) return;
    s_paused = paused;
    if (s_pause_label) lv_label_set_text(s_pause_label, paused ? "继续" : "暂停");
    if (paused) show_status("已暂停  点击继续", 0xF7F1E8);
    else hide_status();
}

static int active_ball_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_BALLS; i++) if (s_balls[i].active) n++;
    return n;
}

// =====================================================================
// 砖块视觉
// =====================================================================

static void apply_brick_color(int idx) {
    brick_t * b = &s_bricks[idx];
    const lv_image_dsc_t * src = NULL;

    if (b->kind == BRICK_SPEED) {
        src = &breakout_brick_speed;
    } else if (b->kind == BRICK_EXPLODE) {
        src = &breakout_brick_tnt;
    } else if (b->kind == BRICK_MULTI) {
        src = &breakout_brick_multi;
    } else if (b->kind == BRICK_WIDE) {
        src = &breakout_brick_wide;
    } else if (b->kind == BRICK_SHRINK) {
        src = &breakout_brick_shrink;
    } else if (b->kind == BRICK_SLOW) {
        src = &breakout_brick_slow;
    } else if (b->kind == BRICK_LIFE) {
        src = &breakout_brick_life;
    } else if (b->hp >= 3) {
        src = &breakout_brick_wall_blue;
    } else if (b->hp == 2) {
        src = &breakout_brick_wall_red;
    } else {
        switch ((idx / BRICK_COLS) % 4) {
        case 0: src = &breakout_brick_blue; break;
        case 1: src = &breakout_brick_red; break;
        case 2: src = &breakout_brick_yellow; break;
        default: src = &breakout_brick_green; break;
        }
    }

    if (b->obj && src) lv_image_set_src(b->obj, src);
}

// =====================================================================
// 球
// =====================================================================

static void place_main_ball_on_paddle(void) {
    // 主球贴在球拍上
    s_balls[0].x = s_paddle_x + s_paddle_w / 2 - BALL_SIZE / 2;
    s_balls[0].y = PADDLE_Y - BALL_SIZE - 2;
    s_balls[0].vx = 0;
    s_balls[0].vy = 0;
    s_balls[0].active = true;
    if (s_balls[0].obj) {
        lv_obj_set_pos(s_balls[0].obj, s_balls[0].x, s_balls[0].y);
        lv_obj_remove_flag(s_balls[0].obj, LV_OBJ_FLAG_HIDDEN);
    }
    for (int i = 1; i < MAX_BALLS; i++) {
        s_balls[i].active = false;
        if (s_balls[i].obj) lv_obj_add_flag(s_balls[i].obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void launch_main_ball(void) {
    s_balls[0].vx = BALL_VX_INIT;
    s_balls[0].vy = BALL_VY_INIT;
    s_started = true;
    s_paused = false;
    if (s_pause_label) lv_label_set_text(s_pause_label, "暂停");
    hide_status();
}

static void clamp_velocity(ball_t * b) {
    if (b->vx > BALL_VMAX) b->vx = BALL_VMAX;
    if (b->vx < -BALL_VMAX) b->vx = -BALL_VMAX;
    if (b->vy > BALL_VMAX) b->vy = BALL_VMAX;
    if (b->vy < -BALL_VMAX) b->vy = -BALL_VMAX;
}

static void boost_ball(ball_t * b) {
    // 击中加速砖, 速度增加 ~15% (整数版)
    b->vx = b->vx + (b->vx > 0 ? 1 : (b->vx < 0 ? -1 : 0));
    b->vy = b->vy + (b->vy > 0 ? 1 : (b->vy < 0 ? -1 : 0));
    clamp_velocity(b);
}

static void multi_ball_split(void) {
    // 找一个活跃且已发射的球作为源
    int src = -1;
    for (int i = 0; i < MAX_BALLS; i++) {
        if (s_balls[i].active && (s_balls[i].vx != 0 || s_balls[i].vy != 0)) {
            src = i; break;
        }
    }
    if (src < 0) return;

    int created = 0;
    for (int i = 0; i < MAX_BALLS && created < 2; i++) {
        if (s_balls[i].active) continue;
        s_balls[i].x = s_balls[src].x;
        s_balls[i].y = s_balls[src].y;
        // 偏转方向 (90 度旋转后保证向上)
        if (created == 0) {
            s_balls[i].vx = -s_balls[src].vx + (s_balls[src].vy < 0 ? 0 : 0);
            s_balls[i].vy = s_balls[src].vy;
            // 强制偏转
            int t = s_balls[i].vx;
            s_balls[i].vx = s_balls[i].vy;
            s_balls[i].vy = t;
        } else {
            s_balls[i].vx = -s_balls[src].vx;
            s_balls[i].vy = s_balls[src].vy;
        }
        if (s_balls[i].vy >= 0) s_balls[i].vy = -s_balls[i].vy;
        if (s_balls[i].vy > -2) s_balls[i].vy = -3;
        clamp_velocity(&s_balls[i]);
        s_balls[i].active = true;
        if (s_balls[i].obj) {
            lv_obj_set_pos(s_balls[i].obj, s_balls[i].x, s_balls[i].y);
            lv_obj_remove_flag(s_balls[i].obj, LV_OBJ_FLAG_HIDDEN);
        }
        created++;
    }
}

// =====================================================================
// 球拍
// =====================================================================

static void set_paddle_width(int new_w) {
    int center = s_paddle_x + s_paddle_w / 2;
    s_paddle_w = new_w;
    s_paddle_x = center - new_w / 2;
    if (s_paddle_x < 0) s_paddle_x = 0;
    if (s_paddle_x + s_paddle_w > SCREEN_W) s_paddle_x = SCREEN_W - s_paddle_w;
    if (s_paddle) {
        lv_obj_set_width(s_paddle, s_paddle_w);
        lv_obj_set_x(s_paddle, s_paddle_x);
    }
}

static void update_paddle_pos(int touch_x) {
    // 触摸抖动保护: AXS15260 在快速滑动时偶尔报告跨屏的异常坐标
    //   一帧 (33ms) 正常滑动最多 ~150 px, 跳变 > 400 px 视为抖动忽略
    if (s_last_touch_x >= 0) {
        int t_dx = touch_x - s_last_touch_x;
        if (t_dx > PADDLE_TOUCH_JUMP_LIMIT || t_dx < -PADDLE_TOUCH_JUMP_LIMIT) {
            return;
        }
    }
    s_last_touch_x = touch_x;

    int new_x = touch_x - s_paddle_w / 2;
    if (new_x < 0) new_x = 0;
    if (new_x > SCREEN_W - s_paddle_w) new_x = SCREEN_W - s_paddle_w;
    int dx = new_x - s_paddle_x;
    if (dx > -PADDLE_MOVE_STEP && dx < PADDLE_MOVE_STEP) return;
    s_paddle_x = new_x;
    if (s_paddle) lv_obj_set_x(s_paddle, s_paddle_x);
    if (!s_started && !s_game_over && s_balls[0].active) {
        s_balls[0].x = s_paddle_x + s_paddle_w / 2 - BALL_SIZE / 2;
        s_balls[0].y = PADDLE_Y - BALL_SIZE - 2;
        if (s_balls[0].obj) lv_obj_set_pos(s_balls[0].obj, s_balls[0].x, s_balls[0].y);
    }
}

// =====================================================================
// 道具
// =====================================================================

static void configure_powerup_visual(int i) {
    powerup_t * p = &s_powerups[i];
    const lv_image_dsc_t * src = NULL;
    switch (p->kind) {
    case POWERUP_MULTI:  src = &breakout_power_multi; break;
    case POWERUP_WIDE:   src = &breakout_power_wide; break;
    case POWERUP_SHRINK: src = &breakout_power_shrink; break;
    case POWERUP_SLOW:   src = &breakout_power_slow; break;
    case POWERUP_LIFE:   src = &breakout_power_life; break;
    default: return;
    }
    if (p->obj && src) lv_image_set_src(p->obj, src);
}

static bool spawn_powerup(int x, int y, powerup_kind_t k) {
    for (int i = 0; i < MAX_POWERUPS; i++) {
        if (s_powerups[i].active) continue;
        s_powerups[i].x = x;
        s_powerups[i].y = y;
        s_powerups[i].kind = k;
        s_powerups[i].active = true;
        configure_powerup_visual(i);
        if (s_powerups[i].obj) {
            lv_obj_set_pos(s_powerups[i].obj, x, y);
            lv_obj_remove_flag(s_powerups[i].obj, LV_OBJ_FLAG_HIDDEN);
        }
        return true;
    }
    return false;
}

static powerup_kind_t powerup_from_brick_kind(brick_kind_t kind) {
    switch (kind) {
    case BRICK_MULTI:  return POWERUP_MULTI;
    case BRICK_WIDE:   return POWERUP_WIDE;
    case BRICK_SHRINK: return POWERUP_SHRINK;
    case BRICK_SLOW:   return POWERUP_SLOW;
    case BRICK_LIFE:   return POWERUP_LIFE;
    default:           return POWERUP_NONE;
    }
}

static void try_spawn_powerup(int x, int y, brick_kind_t source_kind) {
    powerup_kind_t k = powerup_from_brick_kind(source_kind);
    if (k != POWERUP_NONE) {
        (void)spawn_powerup(x, y, k);
        return;
    }

    if ((esp_random() % 100) >= POWERUP_DROP_PCT) return;
    uint32_t r = esp_random() % 100;
    if      (r < 28) k = POWERUP_MULTI;
    else if (r < 50) k = POWERUP_WIDE;
    else if (r < 65) k = POWERUP_SHRINK;
    else if (r < 82) k = POWERUP_SLOW;
    else if (r < 92) k = POWERUP_LIFE;
    else return;
    (void)spawn_powerup(x, y, k);
}

static void apply_powerup(powerup_kind_t k) {
    switch (k) {
    case POWERUP_MULTI:
        multi_ball_split();
        break;
    case POWERUP_WIDE:
        s_shrink_timer = 0;
        s_wide_timer = EFFECT_WIDE_FRAMES;
        set_paddle_width(PADDLE_W_WIDE);
        break;
    case POWERUP_SHRINK:
        s_wide_timer = 0;
        s_shrink_timer = EFFECT_SHRINK_FRAMES;
        set_paddle_width(PADDLE_W_SHRINK);
        break;
    case POWERUP_SLOW:
        s_slow_timer = EFFECT_SLOW_FRAMES;
        for (int i = 0; i < MAX_BALLS; i++) {
            if (!s_balls[i].active) continue;
            s_balls[i].vx /= 2;
            s_balls[i].vy /= 2;
            if (s_balls[i].vx == 0) s_balls[i].vx = 1;
            if (s_balls[i].vy == 0) s_balls[i].vy = -1;
        }
        break;
    case POWERUP_LIFE:
        s_lives++;
        break;
    default: break;
    }
    update_hud();
}

static void update_powerups(void) {
    for (int i = 0; i < MAX_POWERUPS; i++) {
        if (!s_powerups[i].active) continue;
        s_powerups[i].y += POWERUP_VY;
        // 球拍接到
        bool caught = (s_powerups[i].y + POWERUP_H >= PADDLE_Y) &&
                      (s_powerups[i].y + POWERUP_H <= PADDLE_Y + PADDLE_H + 8) &&
                      (s_powerups[i].x + POWERUP_W > s_paddle_x) &&
                      (s_powerups[i].x < s_paddle_x + s_paddle_w);
        if (caught) {
            apply_powerup(s_powerups[i].kind);
            s_powerups[i].active = false;
            if (s_powerups[i].obj) lv_obj_add_flag(s_powerups[i].obj, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        // 落地消失
        if (s_powerups[i].y > SCREEN_H) {
            s_powerups[i].active = false;
            if (s_powerups[i].obj) lv_obj_add_flag(s_powerups[i].obj, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        if (s_powerups[i].obj) lv_obj_set_pos(s_powerups[i].obj, s_powerups[i].x, s_powerups[i].y);
    }
}

// =====================================================================
// 砖块碰撞 / 爆炸
// =====================================================================

static void destroy_brick(int idx, int * cascade_count, bool spawn_drop) {
    brick_t * b = &s_bricks[idx];
    if (!b->alive) return;
    int row = idx / BRICK_COLS;
    int col = idx % BRICK_COLS;
    bool was_explode = (b->kind == BRICK_EXPLODE);

    b->alive = false;
    b->hp = 0;
    if (b->obj) lv_obj_add_flag(b->obj, LV_OBJ_FLAG_HIDDEN);
    s_alive_count--;
    s_score += 10;

    if (spawn_drop) {
        int cx = b->x + BRICK_W / 2 - POWERUP_W / 2;
        int cy = b->y + BRICK_H / 2;
        try_spawn_powerup(cx, cy, b->kind);
    }

    if (was_explode && cascade_count) {
        if (*cascade_count >= 80) return;  // 防止无限连锁
        for (int dr = -1; dr <= 1; dr++) {
            for (int dc = -1; dc <= 1; dc++) {
                if (dr == 0 && dc == 0) continue;
                int r = row + dr, c = col + dc;
                if (r < 0 || r >= BRICK_ROWS || c < 0 || c >= BRICK_COLS) continue;
                int nidx = r * BRICK_COLS + c;
                if (!s_bricks[nidx].alive) continue;
                (*cascade_count)++;
                destroy_brick(nidx, cascade_count, false);  // 连锁不再掉道具
            }
        }
    }
}

// 球击中砖, 返回是否击毁
static bool hit_brick(int idx, ball_t * ball, int hit_dx, int hit_dy) {
    brick_t * b = &s_bricks[idx];
    if (!b->alive) return false;

    // 反弹方向: 比较中心位移的"投影长度"
    int adx = (hit_dx < 0 ? -hit_dx : hit_dx) * BRICK_H;
    int ady = (hit_dy < 0 ? -hit_dy : hit_dy) * BRICK_W;
    if (adx > ady) ball->vx = -ball->vx;
    else           ball->vy = -ball->vy;

    // 加速砖击中后球速 +1
    if (b->kind == BRICK_SPEED) {
        boost_ball(ball);
    }

    b->hp--;
    if (b->hp <= 0) {
        int cascade = 0;
        destroy_brick(idx, &cascade, true);
        return true;
    }
    apply_brick_color(idx);
    return false;
}

// =====================================================================
// 球更新 (单球)
// =====================================================================

static void update_single_ball(int bi) {
    ball_t * ball = &s_balls[bi];
    if (!ball->active) return;

    ball->x += ball->vx;
    ball->y += ball->vy;

    // 左右墙
    if (ball->x <= 0) { ball->x = 0; ball->vx = -ball->vx; }
    else if (ball->x + BALL_SIZE >= SCREEN_W) { ball->x = SCREEN_W - BALL_SIZE; ball->vx = -ball->vx; }

    // 顶
    if (ball->y <= TOP_BAR_H) { ball->y = TOP_BAR_H; ball->vy = -ball->vy; }

    // 球拍
    if (ball->vy > 0 &&
        ball->y + BALL_SIZE >= PADDLE_Y &&
        ball->y + BALL_SIZE <= PADDLE_Y + PADDLE_H + 4 &&
        ball->x + BALL_SIZE > s_paddle_x &&
        ball->x < s_paddle_x + s_paddle_w) {
        ball->y = PADDLE_Y - BALL_SIZE;
        ball->vy = -ball->vy;
        int hit = (ball->x + BALL_SIZE / 2) - (s_paddle_x + s_paddle_w / 2);
        ball->vx = hit / 9;
        if (ball->vx == 0) ball->vx = (hit >= 0) ? 1 : -1;
        clamp_velocity(ball);
    }

    // 落底失活 (不立刻扣命, 等所有球都落底)
    if (ball->y > PADDLE_Y + PADDLE_H + 8) {
        ball->active = false;
        if (ball->obj) lv_obj_add_flag(ball->obj, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    // 砖块碰撞 (一帧最多碰一个)
    int ball_cx = ball->x + BALL_SIZE / 2;
    int ball_cy = ball->y + BALL_SIZE / 2;
    for (int i = 0; i < BRICK_ROWS * BRICK_COLS; i++) {
        if (!s_bricks[i].alive) continue;
        int bx0 = s_bricks[i].x, by0 = s_bricks[i].y;
        int bx1 = bx0 + BRICK_W, by1 = by0 + BRICK_H;
        if (ball->x + BALL_SIZE > bx0 && ball->x < bx1 &&
            ball->y + BALL_SIZE > by0 && ball->y < by1) {
            int dx = ball_cx - (bx0 + bx1) / 2;
            int dy = ball_cy - (by0 + by1) / 2;
            hit_brick(i, ball, dx, dy);
            break;
        }
    }

    if (ball->obj) lv_obj_set_pos(ball->obj, ball->x, ball->y);
}

// =====================================================================
// 关卡 / 砖块布置
// =====================================================================

static void setup_bricks_for_level(int level) {
    s_alive_count = 0;
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            int i = r * BRICK_COLS + c;
            brick_kind_t kind = BRICK_NORMAL;
            int hp = 1;
            int mark = (r * 7 + c * 3 + level * 5) % 29;

            if (level == 1) {
                if (r == 1 && (c % 4) == 0) kind = BRICK_MULTI;
                else if (r == 1 && (c % 4) == 1) kind = BRICK_WIDE;
                else if (r == 2 && (c % 4) == 2) kind = BRICK_LIFE;
                else if (r == 2 && (c % 4) == 3) kind = BRICK_SLOW;
                else if (mark == 11) kind = BRICK_MULTI;
                else if (mark == 20) kind = BRICK_WIDE;
                else kind = BRICK_NORMAL;
                hp = 1;
            } else if (level == 2) {
                if (mark == 2) { kind = BRICK_MULTI; hp = 1; }
                else if (mark == 8) { kind = BRICK_WIDE; hp = 1; }
                else if (mark == 15) { kind = BRICK_SLOW; hp = 1; }
                else if (mark == 23) { kind = BRICK_LIFE; hp = 1; }
                else if (r < 2) { kind = BRICK_NORMAL; hp = 1; }
                else if (r < 4) { kind = BRICK_HARD; hp = 2; }
                else {
                    if (((c + r) % 7) == 3) { kind = BRICK_SPEED; hp = 1; }
                    else { kind = BRICK_NORMAL; hp = 1; }
                }
            } else { // 3
                if (mark == 1) { kind = BRICK_MULTI; hp = 1; }
                else if (mark == 6) { kind = BRICK_WIDE; hp = 1; }
                else if (mark == 12) { kind = BRICK_SHRINK; hp = 1; }
                else if (mark == 18) { kind = BRICK_SLOW; hp = 1; }
                else if (mark == 25) { kind = BRICK_LIFE; hp = 1; }
                else if (r == 0) { kind = BRICK_TOUGH; hp = 3; }
                else if (r < 3) { kind = BRICK_HARD; hp = 2; }
                else if ((c + r * 3) % 9 == 4) { kind = BRICK_EXPLODE; hp = 1; }
                else if ((c + r) % 5 == 0) { kind = BRICK_SPEED; hp = 1; }
                else { kind = BRICK_NORMAL; hp = 1; }
            }

            s_bricks[i].kind = kind;
            s_bricks[i].hp = hp;
            s_bricks[i].max_hp = hp;
            s_bricks[i].alive = true;
            s_bricks[i].x = BRICK_OFFSET_X + c * (BRICK_W + BRICK_GAP);
            s_bricks[i].y = BRICK_OFFSET_Y + r * (BRICK_H + BRICK_GAP);
            if (s_bricks[i].obj) {
                lv_obj_set_pos(s_bricks[i].obj, s_bricks[i].x, s_bricks[i].y);
                apply_brick_color(i);
                lv_obj_remove_flag(s_bricks[i].obj, LV_OBJ_FLAG_HIDDEN);
            }
            s_alive_count++;
        }
    }
}

static void next_level(void) {
    s_level++;
    if (s_level > MAX_LEVEL) {
        s_game_over = true;
        s_won = true;
        show_status("全部通关  点击重开", 0xFFEB3B);
        return;
    }
    // 清道具/球, 重置球拍
    for (int i = 0; i < MAX_POWERUPS; i++) {
        s_powerups[i].active = false;
        if (s_powerups[i].obj) lv_obj_add_flag(s_powerups[i].obj, LV_OBJ_FLAG_HIDDEN);
    }
    s_wide_timer = s_shrink_timer = s_slow_timer = 0;
    set_paddle_width(PADDLE_W_DEFAULT);

    setup_bricks_for_level(s_level);
    s_started = false;
    place_main_ball_on_paddle();

    char buf[40];
    snprintf(buf, sizeof(buf), "第 %d 关  点击发球", s_level);
    show_status(buf, 0xF7F1E8);
    update_hud();
}

// =====================================================================
// 主循环
// =====================================================================

static void timer_cb(lv_timer_t * t) {
    (void)t;
    if (s_game_over) return;
    if (s_paused) return;
    if (!s_started) return;

    // 道具效果倒计时
    bool need_hud = false;
    if (s_wide_timer > 0) {
        if (--s_wide_timer == 0) set_paddle_width(PADDLE_W_DEFAULT);
        need_hud = true;
    }
    if (s_shrink_timer > 0) {
        if (--s_shrink_timer == 0) set_paddle_width(PADDLE_W_DEFAULT);
        need_hud = true;
    }
    if (s_slow_timer > 0) {
        if (--s_slow_timer == 0) {
            // 球速恢复 (x2)
            for (int i = 0; i < MAX_BALLS; i++) {
                if (!s_balls[i].active) continue;
                s_balls[i].vx *= 2;
                s_balls[i].vy *= 2;
                clamp_velocity(&s_balls[i]);
            }
        }
        need_hud = true;
    }

    // 球
    for (int i = 0; i < MAX_BALLS; i++) update_single_ball(i);

    // 道具下落
    update_powerups();

    // 全球出底 → 扣命
    if (active_ball_count() == 0) {
        s_lives--;
        if (s_lives <= 0) {
            s_game_over = true;
            show_status("游戏结束  点击重开", 0xFF6B6B);
        } else {
            // 清道具 + 重置球拍 + 重置一颗球
            for (int i = 0; i < MAX_POWERUPS; i++) {
                s_powerups[i].active = false;
                if (s_powerups[i].obj) lv_obj_add_flag(s_powerups[i].obj, LV_OBJ_FLAG_HIDDEN);
            }
            s_wide_timer = s_shrink_timer = s_slow_timer = 0;
            set_paddle_width(PADDLE_W_DEFAULT);
            s_started = false;
            place_main_ball_on_paddle();
            show_status("点击发球", 0xF7F1E8);
        }
        update_hud();
        return;
    }

    // 关卡过关
    if (s_alive_count <= 0) {
        next_level();
        return;
    }

    if (need_hud || s_rendered_score != s_score ||
        s_rendered_lives != s_lives || s_rendered_level != s_level) {
        update_hud();
    }
}

// =====================================================================
// 事件
// =====================================================================

static void screen_event_cb(lv_event_t * e) {
    lv_event_stop_bubbling(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t * indev = lv_event_get_indev(e);

    if (code == LV_EVENT_PRESSED) {
        // 新一次按下: 清掉历史触摸基准, 让首帧不被跳变过滤误伤
        s_last_touch_x = -1;
    }
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        if (indev && !s_paused) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            update_paddle_pos(p.x);
        }
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_last_touch_x = -1;  // 抬起后清空, 下次按下重新计起点
    }
    if (code == LV_EVENT_PRESSED) {
        if (s_paused) {
            set_paused(false);
        } else if (s_game_over) {
            ui_breakout_reset();
        } else if (!s_started) {
            launch_main_ball();
        }
    }
}

static void back_event_cb(lv_event_t * e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    app_back_to_menu();
}

static void pause_event_cb(lv_event_t * e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    set_paused(!s_paused);
}

static void sound_event_cb(lv_event_t * e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    s_sound_on = !s_sound_on;
    update_sound_icon();
}

// =====================================================================
// reset / create / destroy
// =====================================================================

void ui_breakout_reset(void) {
    s_paddle_w = PADDLE_W_DEFAULT;
    s_paddle_x = (SCREEN_W - s_paddle_w) / 2;
    if (s_paddle) {
        lv_obj_set_width(s_paddle, s_paddle_w);
        lv_obj_set_x(s_paddle, s_paddle_x);
        lv_obj_set_y(s_paddle, PADDLE_Y - PADDLE_LANE_Y);
    }

    s_score = 0;
    s_lives = INITIAL_LIVES;
    s_level = 1;
    s_game_over = false;
    s_won = false;
    s_started = false;
    s_paused = false;
    if (s_pause_label) lv_label_set_text(s_pause_label, "暂停");
    s_wide_timer = s_shrink_timer = s_slow_timer = 0;

    for (int i = 0; i < MAX_POWERUPS; i++) {
        s_powerups[i].active = false;
        if (s_powerups[i].obj) lv_obj_add_flag(s_powerups[i].obj, LV_OBJ_FLAG_HIDDEN);
    }

    setup_bricks_for_level(s_level);
    place_main_ball_on_paddle();
    invalidate_hud_cache();
    update_hud();
    show_status("第 1 关  点击发球", 0xF7F1E8);
}

static lv_obj_t * make_simple_block(lv_obj_t * parent, int w, int h, int radius) {
    lv_obj_t * o = lv_obj_create(parent);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

void ui_breakout_create(lv_obj_t * parent) {
    s_root = lv_obj_create(parent);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    // 🎮 高频移动精灵会频繁重绘脏矩形，纯色背景比渐变更稳。
    lv_obj_set_style_bg_color(s_root, lv_color_hex(0x080B16), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_root);
    lv_obj_add_event_cb(s_root, screen_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_root, screen_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_root, screen_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_root, screen_event_cb, LV_EVENT_PRESS_LOST, NULL);

    // 星星
    for (int i = 0; i < NUM_STARS; i++) {
        int sz = 2 + (int)(esp_random() % 3);
        int x = (int)(esp_random() % SCREEN_W);
        int y = TOP_BAR_H + 20 + (int)(esp_random() % (PADDLE_Y - TOP_BAR_H - 60));
        lv_obj_t * star = make_simple_block(s_root, sz, sz, sz / 2);
        lv_obj_set_pos(star, x, y);
        lv_obj_set_style_bg_color(star, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(star, (i % 3 == 0) ? LV_OPA_80 : LV_OPA_50, 0);
    }

    // 顶部状态栏
    lv_obj_t * top = lv_obj_create(s_root);
    lv_obj_set_size(top, SCREEN_W - 24, TOP_BAR_H);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_set_style_bg_color(top, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(top, LV_OPA_10, 0);
    lv_obj_set_style_radius(top, 12, 0);
    lv_obj_set_style_border_width(top, 1, 0);
    lv_obj_set_style_border_color(top, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(top, LV_OPA_20, 0);
    lv_obj_set_style_shadow_width(top, 0, 0);
    lv_obj_set_style_pad_all(top, 6, 0);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE);

    s_lives_label = lv_label_create(top);
    lv_label_set_text(s_lives_label, "生命 3");
    lv_obj_set_style_text_color(s_lives_label, lv_color_hex(0xFFB74D), 0);
    lv_obj_set_style_text_font(s_lives_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_lives_label, 106, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(s_lives_label, LV_ALIGN_LEFT_MID, 12, 0);

    s_level_label = lv_label_create(top);
    lv_label_set_text(s_level_label, "第 1/3 关");
    lv_obj_set_style_text_color(s_level_label, lv_color_hex(0xCFD8DC), 0);
    lv_obj_set_style_text_font(s_level_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_level_label, 116, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(s_level_label, LV_ALIGN_LEFT_MID, 140, 0);

    s_effect_label = lv_label_create(top);
    lv_label_set_text(s_effect_label, "");
    lv_obj_set_style_text_font(s_effect_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_effect_label, 160, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(s_effect_label, LV_ALIGN_LEFT_MID, 260, 0);
    lv_obj_add_flag(s_effect_label, LV_OBJ_FLAG_HIDDEN);

    s_score_label = lv_label_create(top);
    lv_label_set_text(s_score_label, "00000");
    lv_obj_set_style_text_color(s_score_label, lv_color_hex(0xF7F1E8), 0);
    lv_obj_set_style_text_font(s_score_label, app_assets_font_title_40(), 0);
    label_fit_box(s_score_label, 220, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(s_score_label, LV_ALIGN_CENTER, 0, -2);

    lv_obj_t * sound_btn = lv_button_create(top);
    lv_obj_set_size(sound_btn, 44, 36);
    lv_obj_align(sound_btn, LV_ALIGN_RIGHT_MID, -238, 0);
    lv_obj_set_style_radius(sound_btn, 8, 0);
    lv_obj_set_style_bg_color(sound_btn, lv_color_hex(0x263238), 0);
    lv_obj_set_style_bg_color(sound_btn, lv_color_hex(0x37474F), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(sound_btn, 0, 0);
    lv_obj_set_style_shadow_width(sound_btn, 0, 0);
    lv_obj_add_event_cb(sound_btn, sound_event_cb, LV_EVENT_CLICKED, NULL);
    s_sound_icon = lv_image_create(sound_btn);
    lv_image_set_antialias(s_sound_icon, false);
    lv_obj_center(s_sound_icon);
    update_sound_icon();

    lv_obj_t * pause_btn = lv_button_create(top);
    lv_obj_set_size(pause_btn, 96, 36);
    lv_obj_align(pause_btn, LV_ALIGN_RIGHT_MID, -140, 0);
    lv_obj_set_style_radius(pause_btn, 8, 0);
    lv_obj_set_style_bg_color(pause_btn, lv_color_hex(0x455A64), 0);
    lv_obj_set_style_bg_color(pause_btn, lv_color_hex(0x37474F), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(pause_btn, 0, 0);
    lv_obj_set_style_shadow_width(pause_btn, 0, 0);
    lv_obj_add_event_cb(pause_btn, pause_event_cb, LV_EVENT_CLICKED, NULL);
    s_pause_label = lv_label_create(pause_btn);
    lv_label_set_text(s_pause_label, "暂停");
    lv_obj_set_style_text_color(s_pause_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(s_pause_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_pause_label, 78, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_pad_all(s_pause_label, 0, 0);
    lv_obj_center(s_pause_label);

    lv_obj_t * back_btn = lv_button_create(top);
    lv_obj_set_size(back_btn, 110, 36);
    lv_obj_align(back_btn, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_set_style_radius(back_btn, 8, 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(0x546E7A), 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(0x37474F), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_add_event_cb(back_btn, back_event_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * back_text = lv_label_create(back_btn);
    lv_label_set_text(back_text, "菜单");
    lv_obj_set_style_text_color(back_text, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(back_text, app_assets_font_ui_25(), 0);
    label_fit_box(back_text, 92, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_pad_all(back_text, 0, 0);
    lv_obj_center(back_text);

    // 砖块对象池
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            int i = r * BRICK_COLS + c;
            lv_obj_t * brick = make_image_obj(s_root, &breakout_brick_blue);
            s_bricks[i].obj = brick;
        }
    }

    // 球拍轨道使用纯色背景，快速擦除旧位置，降低横向拖动残影。
    s_paddle_lane = make_simple_block(s_root, SCREEN_W, PADDLE_LANE_H, 0);
    lv_obj_set_pos(s_paddle_lane, 0, PADDLE_LANE_Y);
    lv_obj_set_style_bg_color(s_paddle_lane, lv_color_hex(0x050814), 0);
    lv_obj_set_style_bg_opa(s_paddle_lane, LV_OPA_COVER, 0);

    // 球拍
    s_paddle = make_simple_block(s_paddle_lane, PADDLE_W_DEFAULT, PADDLE_H, PADDLE_H / 2);
    lv_obj_set_style_bg_color(s_paddle, lv_color_hex(0xEAF1F8), 0);
    lv_obj_set_style_bg_opa(s_paddle, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_paddle, 0, 0);
    lv_obj_set_pos(s_paddle, (SCREEN_W - PADDLE_W_DEFAULT) / 2, PADDLE_Y - PADDLE_LANE_Y);

    // 球对象池
    for (int i = 0; i < MAX_BALLS; i++) {
        lv_obj_t * b = make_image_obj(s_root, &breakout_ball_white);
        lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
        s_balls[i].obj = b;
    }

    // 道具对象池
    for (int i = 0; i < MAX_POWERUPS; i++) {
        lv_obj_t * p = make_image_obj(s_root, &breakout_power_multi);
        lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
        s_powerups[i].obj = p;
        s_powerups[i].label = NULL;
    }

    // 状态文字
    s_status_label = lv_label_create(s_root);
    lv_label_set_text(s_status_label, "点击发球");
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(0xF7F1E8), 0);
    lv_obj_set_style_text_font(s_status_label, app_assets_font_title_40(), 0);
    label_fit_box(s_status_label, 860, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(s_status_label, LV_ALIGN_CENTER, 0, 80);

    ui_breakout_reset();
    s_timer = app_page_runtime_timer_create(APP_PAGE_GAME, timer_cb, 16, NULL);
    ESP_LOGI(TAG, "✅ Block Breaker 已创建：网站贴图 / 3 关 / 道具 / 多球");
}

void ui_breakout_destroy(void) {
    if (s_timer) {
        app_page_runtime_timer_delete(&s_timer);
    }
    if (s_root) {
        lv_obj_delete(s_root);
        s_root = NULL;
    }
    s_paddle_lane = NULL;
    s_paddle = NULL;
    s_score_label = NULL;
    s_lives_label = NULL;
    s_level_label = NULL;
    s_status_label = NULL;
    s_effect_label = NULL;
    s_pause_label = NULL;
    s_sound_icon = NULL;
    for (int i = 0; i < BRICK_ROWS * BRICK_COLS; i++) {
        s_bricks[i].obj = NULL;
        s_bricks[i].alive = false;
    }
    for (int i = 0; i < MAX_BALLS; i++) {
        s_balls[i].obj = NULL;
        s_balls[i].active = false;
    }
    for (int i = 0; i < MAX_POWERUPS; i++) {
        s_powerups[i].obj = NULL;
        s_powerups[i].label = NULL;
        s_powerups[i].active = false;
    }
}
