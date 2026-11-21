// -*- coding: utf-8 -*-
/**
 * @file ui_stock_viewer.c
 * @brief 🖥️ A股行情查看器 UI
 *
 * 屏幕: 1280x452 横屏
 * 布局:
 *   左侧 320px  | 右侧自适应(960px)
 *   自选股列表   | 股票详情 + 蜡烛图(lv_obj矩形) + 底部信息格
 *
 * 优化项:
 *   - 左侧列表支持长按删除自选股
 *   - 右侧 header 使用 flex 布局避免文字重叠
 *   - 底部信息栏成交量取实时行情数据
 *   - 列表行有按下态视觉反馈
 *   - 弹窗查询任务使用取消标志避免 vTaskDelete 资源泄漏
 *   - lbl_code 统一字体
 *   - 弹窗高度适配 452px 屏幕
 */

#include "ui_stock_viewer.h"
#include "app_nav_button.h"
#include "studio_style.h"
#include "app_page_runtime.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "stock_api.h"
#include "stock_store.h"
#include "kline_cache.h"
static inline bool sd_scanner_is_mounted(void) { return false; }
#include "wifi_scanner.h"
#include "app_assets.h"
#include <inttypes.h>
#include <string.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <stdint.h>

static const char *TAG = "ui_stock";

/* ─── 配置 ─────────────────────────────────────── */
#define MAX_STOCKS   5
#define KLINE_BARS   48    /* 5分钟分时,一天最多48根 */
#define DKLINE_BARS  120    /* 日K线最多120根(含SD卡历史缓存) */
#define PANEL_W      320   /* 左侧面板宽度 */
#define ITEM_H       80    /* 每支股票行高(填满452px屏幕) */
#define RT_MS        8000
#define SWIPE_THRESHOLD 60 /* 滑动切换阈值(像素) */
#define STOCK_TASK_PRIO 2  /* 🧵 股票网络任务低优先级，退出后不抢游戏/LVGL */
#define STOCK_QUERY_STACK_BYTES 6144  /* 🧵 查询任务栈放到 PSRAM，避免内部 RAM 不足 */
#define STOCK_DATA_STACK_BYTES 8192  /* 📊 实时任务栈放到 PSRAM，避免内部 RAM 连续块不足 */
#define STOCK_TIMELINE_STACK_BYTES 6144  /* 📈 分时任务栈放到 PSRAM，提升页面切换后的创建成功率 */
#define STOCK_CLEANUP_STACK_BYTES 3072  /* 🧹 清理任务栈同样使用 PSRAM，减少内部 RAM 压力 */

/* 图表模式 */
typedef enum {
    CHART_MODE_TIMELINE = 0,  /* 分时折线图(默认) */
    CHART_MODE_DAILY_K,       /* 日K蜡烛图 */
    CHART_MODE_MAX
} chart_mode_t;

/* ─── 颜色方案 ──────────────────────────────────── */
#define C_BG_MAIN   lv_color_hex(0xFAEDD6)
#define C_BG_PANEL  lv_color_hex(0xE9D5B9)
#define C_BG_CARD   lv_color_hex(0xD4B895)
#define C_BG_PRESS  lv_color_hex(0xBE9A74)  /* 按下态背景 */
#define C_BORDER    lv_color_hex(0xC8AC89)
#define C_ACCENT    lv_color_hex(0x88522C)
#define C_TEXT_PRI  lv_color_hex(0x402B1D)
#define C_TEXT_SEC  lv_color_hex(0x735943)
#define C_UP        lv_color_hex(0xAB3732)  /* 涨-KLineChart red_rise_green_fall */
#define C_DOWN      lv_color_hex(0x237451)  /* 跌-KLineChart red_rise_green_fall */
#define C_FLAT      lv_color_hex(0x735943)  /* 平盘-与次要文字统一 */
#define C_GRID      lv_color_hex(0xD4B895)  /* 网格线-更暗更沉稳 */
#define C_DEL_BG    lv_color_hex(0x89352E)  /* 删除按钮背景 */
#define C_AVG_LINE  lv_color_hex(0x946019)  /* 均价线-暖金色(TradingView风格) */
#define C_TL_LINE   lv_color_hex(0x286B71)  /* 分时折线-KLineChart area蓝 */
#define C_TL_FILL   lv_color_hex(0x286B71)  /* 分时渐变填充基色-KLineChart蓝 */

/* ─── 字体 ──────────────────────────────────────── */

/* ─── 状态 ──────────────────────────────────────── */
static char         s_codes[MAX_STOCKS][20] = {0};
static int          s_count  = 0;
static int          s_sel    = 0;
static bool         s_kline_dirty = true;

static stock_info_t           s_rt[MAX_STOCKS]       = {0};
static stock_timeline_point_t s_timeline[KLINE_BARS] = {0};
static int                    s_timeline_count       = 0;
static stock_kline_point_t    s_dkline[DKLINE_BARS]  = {0};
static int                    s_dkline_count         = 0;
static chart_mode_t           s_chart_mode           = CHART_MODE_TIMELINE;
static bool                   s_dkline_loaded        = false; /* 当前选中股票日K是否已加载 */

/* ─── UI 控件 ────────────────────────────────────── */
typedef struct {
    lv_obj_t *row;
    lv_obj_t *dot;
    lv_obj_t *lbl_name;
    lv_obj_t *lbl_code;
    lv_obj_t *lbl_price;
    lv_obj_t *lbl_pc;
} item_ui_t;

static item_ui_t  s_items[MAX_STOCKS] = {0};
static lv_obj_t  *s_left_panel = NULL;  /* 左侧面板引用(用于删除后重建) */
static lv_obj_t  *s_root = NULL;        /* 股票页根容器 */
static void (*s_back_cb)(void *user_ctx) = NULL;
static void *s_back_user_ctx = NULL;
static lv_point_t s_back_touch_start;
static bool s_back_touch_tracking = false;
static bool s_back_triggered = false;
static bool s_returning_home = false;

/* 右侧顶部 */
static lv_obj_t *s_hdr_name  = NULL;
static lv_obj_t *s_hdr_code  = NULL;
static lv_obj_t *s_hdr_price = NULL;
static lv_obj_t *s_hdr_pc    = NULL;
static lv_obj_t *s_hdr_ud    = NULL;

/* K线容器 */
static lv_obj_t *s_chart_container = NULL;
static lv_obj_t *s_no_data_label   = NULL;
static lv_obj_t *s_mode_label      = NULL;  /* 图表模式指示(分时/日K) */
static int32_t   s_swipe_start_x   = 0;     /* 滑动起始X坐标 */
static int32_t   s_swipe_start_y   = 0;     /* 滑动起始Y坐标 */

/* 📊 十字光标(触摸查看数据点) */
static bool       s_crosshair_active = false;  /* 十字光标是否激活 */
static bool       s_is_swiping       = false;  /* 是否处于滑动切换手势中 */
static lv_obj_t  *s_crosshair_lbl    = NULL;   /* 数据浮窗标签 */
static int        s_crosshair_idx    = -1;     /* 当前选中的数据点索引 */
/* 缓存的绘制参数(十字光标需要复用坐标映射) */
static float      s_draw_hi    = 0, s_draw_lo = 0, s_draw_range = 0;
static int        s_draw_left_margin = 50;
static int        s_draw_w    = 0;
static int        s_draw_ch   = 0;   /* 价格区高度 */
static int        s_draw_cvs_w = 0, s_draw_cvs_h = 0;
static float      s_draw_x_step = 0; /* 分时模式每点X步长 */
/* 日K模式专用 */
static int        s_draw_candle_w = 0, s_draw_gap = 0, s_draw_x_off = 0;

/* 📊 Canvas 绘图(替代海量小矩形, 大幅提升切换性能) */
static lv_obj_t      *s_canvas      = NULL;  /* canvas 对象(常驻, 不随切换销毁) */
static uint8_t       *s_canvas_buf  = NULL;  /* PSRAM 画布缓冲区 */
static uint8_t       *s_px_buf      = NULL;  /* LVGL true color 像素指针 */
static int32_t        s_px_stride   = 0;     /* 每行字节数 */
static int            s_cached_cw   = 0;     /* 缓存的容器内容宽度(避免重复 update_layout) */
static int            s_cached_ch   = 0;     /* 缓存的容器内容高度 */
#define CANVAS_W  920   /* 画布宽度(右侧面板内容区约 960-padding) */
#define CANVAS_H  300   /* 画布高度(图表区域) */

/* ── LVGL 9.5 RGB888 直接像素操作（与显示链路一致，零转换） ── */
#define STOCK_CANVAS_CF       LV_COLOR_FORMAT_RGB888
#define STOCK_CANVAS_PX_BYTES 3

static inline uint8_t _color_r8(lv_color_t c) { return c.red; }
static inline uint8_t _color_g8(lv_color_t c) { return c.green; }
static inline uint8_t _color_b8(lv_color_t c) { return c.blue; }

/* 按 LVGL 9 RGB888（B,G,R）格式写入 Canvas */
static inline void _px_write(uint8_t *dst, lv_color_t c) {
    dst[0] = c.blue;
    dst[1] = c.green;
    dst[2] = c.red;
}

/* 从 LVGL 9 RGB888 Canvas 读取像素 */
static inline lv_color_t _px_read(const uint8_t *src) {
    return lv_color_make(src[2], src[1], src[0]);
}

static inline void _px_blend(uint8_t *dst, lv_color_t fg, uint8_t opa) {
    lv_color_t bg = _px_read(dst);
    uint32_t a = opa, ia = 255 - opa;
    uint8_t red = (uint8_t)((_color_r8(fg) * a + _color_r8(bg) * ia) / 255);
    uint8_t green = (uint8_t)((_color_g8(fg) * a + _color_g8(bg) * ia) / 255);
    uint8_t blue = (uint8_t)((_color_b8(fg) * a + _color_b8(bg) * ia) / 255);
    _px_write(dst, lv_color_make(red, green, blue));
}

/* 设置单个像素(带边界检查) */
static inline void _px_set(int x, int y, lv_color_t c, uint8_t opa) {
    if (x < 0 || x >= CANVAS_W || y < 0 || y >= CANVAS_H) return;
    uint8_t *row = s_px_buf + y * s_px_stride;
    uint8_t *p = row + x * STOCK_CANVAS_PX_BYTES;
    if (opa >= 250) {
        _px_write(p, c);
    } else if (opa > 5) {
        _px_blend(p, c, opa);
    }
}

/* 水平线(快速, 连续内存写入) */
static void _buf_hline(int x0, int x1, int y, lv_color_t color, uint8_t opa) {
    if (y < 0 || y >= CANVAS_H) return;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (x0 < 0) x0 = 0;
    if (x1 >= CANVAS_W) x1 = CANVAS_W - 1;
    if (x0 > x1) return;
    uint8_t *row = s_px_buf + y * s_px_stride;
    if (opa >= 250) {
        /* 不透明: 先写第一个像素，后续复制同一个 true color 像素 */
        uint8_t *p = row + x0 * STOCK_CANVAS_PX_BYTES;
        _px_write(p, color);
        for (int x = x0 + 1; x <= x1; x++) {
            uint8_t *dst = row + x * STOCK_CANVAS_PX_BYTES;
            memcpy(dst, p, STOCK_CANVAS_PX_BYTES);
        }
    } else {
        for (int x = x0; x <= x1; x++) {
            uint8_t *p = row + x * STOCK_CANVAS_PX_BYTES;
            _px_blend(p, color, opa);
        }
    }
}

/* 垂直线 */
static void _buf_vline(int x, int y0, int y1, lv_color_t color, uint8_t opa) {
    if (x < 0 || x >= CANVAS_W) return;
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    if (y0 < 0) y0 = 0;
    if (y1 >= CANVAS_H) y1 = CANVAS_H - 1;
    for (int y = y0; y <= y1; y++) {
        _px_set(x, y, color, opa);
    }
}

/* Bresenham 斜线 */
static void _buf_line(int x0, int y0, int x1, int y1, lv_color_t color, uint8_t opa) {
    int dx = x1 - x0, dy = y1 - y0;
    int sx = (dx >= 0) ? 1 : -1;
    int sy = (dy >= 0) ? 1 : -1;
    dx = (dx >= 0) ? dx : -dx;
    dy = (dy >= 0) ? dy : -dy;
    int err = dx - dy;
    while (1) {
        _px_set(x0, y0, color, opa);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

/* 2px 宽斜线(画两条平行线) */
static void _buf_line2(int x0, int y0, int x1, int y1, lv_color_t color, uint8_t opa) {
    _buf_line(x0, y0, x1, y1, color, opa);
    /* 沿较短轴偏移 1px */
    int dx = (x1 - x0), dy = (y1 - y0);
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx >= dy) {
        _buf_line(x0, y0 + 1, x1, y1 + 1, color, opa);
    } else {
        _buf_line(x0 + 1, y0, x1 + 1, y1, color, opa);
    }
}

/* 填充矩形(优化: 不透明时用 memcpy 复制首行) */
static void _buf_fill(int x, int y, int w, int h, lv_color_t color, uint8_t opa) {
    if (w <= 0 || h <= 0) return;
    /* 裁剪 */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > CANVAS_W) w = CANVAS_W - x;
    if (y + h > CANVAS_H) h = CANVAS_H - y;
    if (w <= 0 || h <= 0) return;

    if (opa >= 250 && h > 1) {
        /* 不透明且多行: 先画第一行, 后续行 memcpy */
        _buf_hline(x, x + w - 1, y, color, 255);
        uint8_t *row0 = s_px_buf + y * s_px_stride + x * STOCK_CANVAS_PX_BYTES;
        int row_bytes = w * STOCK_CANVAS_PX_BYTES;
        for (int r = 1; r < h; r++) {
            uint8_t *dst = s_px_buf + (y + r) * s_px_stride + x * STOCK_CANVAS_PX_BYTES;
            memcpy(dst, row0, row_bytes);
        }
    } else {
        for (int r = 0; r < h; r++) {
            _buf_hline(x, x + w - 1, y + r, color, opa);
        }
    }
}

/* 水平虚线 */
static void _buf_dash_hline(int x0, int x1, int y, lv_color_t color, uint8_t opa,
                             int dash_w, int gap_w) {
    if (y < 0 || y >= CANVAS_H) return;
    for (int x = x0; x <= x1; x += dash_w + gap_w) {
        int end = x + dash_w - 1;
        if (end > x1) end = x1;
        _buf_hline(x, end, y, color, opa);
    }
}

/* 预混合: 将前景色与背景色按 opa 混合, 返回不透明色(避免 PSRAM 读操作) */
static inline lv_color_t _premix(lv_color_t fg, lv_color_t bg, uint8_t opa) {
    uint32_t a = opa, ia = 255 - opa;
    uint8_t red = (uint8_t)((_color_r8(fg) * a + _color_r8(bg) * ia) / 255);
    uint8_t green = (uint8_t)((_color_g8(fg) * a + _color_g8(bg) * ia) / 255);
    uint8_t blue = (uint8_t)((_color_b8(fg) * a + _color_b8(bg) * ia) / 255);
    return lv_color_make(red, green, blue);
}

/* 清空整个画布为背景色 */
static void _buf_clear(void) {
    if (!s_px_buf) return;
    lv_color_t bg = C_BG_MAIN;
    /* 先填第一行，再复制到其余行，避免 RGB565 字节布局被 memset 破坏 */
    uint8_t *row0 = s_px_buf;
    for (int x = 0; x < CANVAS_W; x++) {
        _px_write(row0 + x * STOCK_CANVAS_PX_BYTES, bg);
    }
    for (int y = 1; y < CANVAS_H; y++) {
        memcpy(s_px_buf + y * s_px_stride, row0,
               CANVAS_W * STOCK_CANVAS_PX_BYTES);
    }
}

/* 底部信息栏 */
static lv_obj_t *s_info_open  = NULL;
static lv_obj_t *s_info_high  = NULL;
static lv_obj_t *s_info_low   = NULL;
static lv_obj_t *s_info_pre   = NULL;
static lv_obj_t *s_info_vol   = NULL;

/* 弹窗 */
static lv_obj_t *s_modal       = NULL;
static lv_obj_t *s_ta_input    = NULL;
static lv_obj_t *s_lbl_result  = NULL;
static lv_obj_t *s_btn_confirm = NULL;
static char      s_input_buf[8]   = {0};
static char      s_query_code[8]  = {0};
static char      s_query_name[32] = {0};
static char      s_query_result_text[64] = {0};
static bool      s_query_result_ok = false;
static uint32_t  s_query_seq = 0;

/* 删除确认弹窗 */
static lv_obj_t *s_del_modal   = NULL;
static int       s_del_target  = -1;

/* 任务 */
static TaskHandle_t s_data_task     = NULL;
static TaskHandle_t s_query_task    = NULL;
static TaskHandle_t s_timeline_task = NULL;  /* 分时数据独立任务 */
static TaskHandle_t s_cleanup_task  = NULL;  /* 🧹 退出后异步释放股票页缓存 */
static volatile bool s_query_cancel = false;  /* 查询取消标志 */
static volatile bool s_stock_visible = false;  /* 页面可见时才允许后台刷新 UI */
static volatile bool s_stock_stop = true;      /* 页面隐藏时通知刷新任务退出 */
static volatile bool s_cleanup_pending = false;
static volatile bool s_release_async_queued = false;

/* ─── 前向声明 ───────────────────────────────────── */
static void _build_left_panel(lv_obj_t *parent);
static void _build_right_panel(lv_obj_t *parent);
static void _update_list(void);
static void _update_header(void);
static void _redraw_chart(void);
static void _redraw_kline(void);
static void _redraw_current_chart(void);
static void _update_info_bar(void);
static void _set_selected(int idx);
static lv_color_t _col(float pc);
static void _open_add_modal(void);
static void _close_modal(void);
static void _data_task_fn(void *arg);
static void _timeline_task_fn(void *arg);
static void _query_task_fn(void *arg);
static BaseType_t _start_query_task(void);
static void _start_visible_tasks(void);
static void _stop_visible_tasks(void);
static bool _stock_task_delay_ms(uint32_t ms);
static void _remove_stock(int idx);
static void _open_del_confirm(int idx);
static void _close_del_confirm(void);
static void _chart_swipe_cb(lv_event_t *e);
static void _draw_crosshair(int touch_x);
static void _clear_crosshair(void);
static void _clear_crosshair_ex(bool redraw);
static void _clear_chart_objects(void);
static void _stock_save_codes(void);
static void _stock_load_codes(void);
static void _stock_back_event_cb(lv_event_t *e);
static void _stock_enable_gesture_bubble_tree(lv_obj_t *obj);
static void _request_return_home(const char *reason);
static bool _stock_tasks_active(void);
static void _schedule_stock_cleanup(void);
static void _stock_cleanup_task_fn(void *arg);
static void _queue_stock_release_if_idle(void);
static void _stock_release_ui_async(void *user_data);
static bool _ensure_chart_canvas(void);
static void _release_chart_canvas_cache(void);
static int _timeline_slot_from_time(const char *time);
static int _timeline_x_from_slot(int left_margin, int draw_w, int slot);

static void _stock_save_codes(void) {
    stock_store_save(s_codes, s_rt, s_count, MAX_STOCKS);
}

static void _stock_load_codes(void) {
    int loaded_count = s_count;
    if (stock_store_load(s_codes, s_rt, &loaded_count, MAX_STOCKS) == ESP_OK) {
        s_count = loaded_count;
    }
}

/* ── 工具 ── */

/* 判断是否为指数代码(399xxx=深市指数) */
static bool _is_index_code(const char *code) {
    return (code && strncmp(code, "399", 3) == 0);
}

static lv_color_t _col(float pc) {
    if (pc >  0.001f) return C_UP;
    if (pc < -0.001f) return C_DOWN;
    return C_FLAT;
}

/* 📊 A股 5 分钟分时横轴槽位：09:35~11:30 共24点，13:05~15:00 共24点 */
static int _timeline_slot_from_time(const char *time) {
    if (!time || !*time) return -1;

    int h = -1;
    int m = -1;
    const char *p = strchr(time, ' ');
    if (p) {
        p++;
    } else {
        p = time;
    }

    if (sscanf(p, "%d:%d", &h, &m) != 2) {
        return -1;
    }

    int minutes = h * 60 + m;
    int slot = -1;
    if (minutes >= 9 * 60 + 35 && minutes <= 11 * 60 + 30) {
        slot = (minutes - (9 * 60 + 35)) / 5;
    } else if (minutes >= 13 * 60 + 5 && minutes <= 15 * 60) {
        slot = 24 + (minutes - (13 * 60 + 5)) / 5;
    } else if (minutes < 9 * 60 + 35) {
        slot = 0;
    } else if (minutes > 15 * 60) {
        slot = 47;
    }

    if (slot < 0) return -1;
    if (slot > 47) slot = 47;
    return slot;
}

static int _timeline_x_from_slot(int left_margin, int draw_w, int slot) {
    if (slot < 0) slot = 0;
    if (slot > 47) slot = 47;
    return left_margin + (int)((float)slot * (float)draw_w / 47.0f + 0.5f);
}

/* 格式化成交量/成交额为可读字符串 */
static void _fmt_volume(char *buf, int buf_sz, float vol) {
    if (vol <= 0.001f) {
        snprintf(buf, buf_sz, "--");
    } else if (vol >= 100000000.0f) {
        snprintf(buf, buf_sz, "%.2f亿", vol / 100000000.0f);
    } else if (vol >= 10000.0f) {
        snprintf(buf, buf_sz, "%.1f万", vol / 10000.0f);
    } else {
        snprintf(buf, buf_sz, "%.0f", vol);
    }
}

/* ════════════════════════════════════════════════════
   公开接口
   ════════════════════════════════════════════════════ */
void ui_stock_viewer_create(lv_obj_t *parent) {
    ESP_LOGI(TAG, "🚀 创建股票查看器 UI");

    if (s_root) {
        ESP_LOGW(TAG, "⚠️ 股票查看器已创建，跳过重复创建");
        return;
    }

    lv_obj_t *root = lv_obj_create(parent);
    s_root = root;
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root, C_BG_MAIN, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(root, _stock_back_event_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);

    // 左右面板合计覆盖 100% 区域，无需在 root 底层再叠一层被完全遮挡的 backdrop。
    _build_left_panel(root);
    _build_right_panel(root);
    _stock_enable_gesture_bubble_tree(root);

    /* 从 NVS 恢复自选股, 如果没有则使用默认列表 */
    _stock_load_codes();
    if (s_count == 0) {
        static const struct { const char *code; const char *name; } defaults[] = {
            {"000001", "平安银行"},       /* 平安银行 */
            {"399006", "创业板指"},       /* 创业板指 */
            {"600519", "贵州茅台"},       /* 贵州茅台 */
            {"000858", "五粮液"},                     /* 五粮液 */
            {"000002", "万科A"},                             /* 万科A */
        };
        for (int i = 0; i < MAX_STOCKS; i++) {
            strncpy(s_codes[i],   defaults[i].code, sizeof(s_codes[0]) - 1);
            strncpy(s_rt[i].code, defaults[i].code, sizeof(s_rt[0].code) - 1);
            strncpy(s_rt[i].name, defaults[i].name, sizeof(s_rt[0].name) - 1);
        }
        s_count = MAX_STOCKS;
    }
    s_sel   = 0;

    _update_list();
    _update_header();
    _update_info_bar();
}

static bool _ensure_chart_canvas(void) {
    if (!s_chart_container) {
        return false;
    }
    if (s_canvas && s_canvas_buf && s_px_buf) {
        return true;
    }

    const uint32_t stride = lv_draw_buf_width_to_stride(CANVAS_W, STOCK_CANVAS_CF);
    const size_t buf_bytes = (size_t)stride * CANVAS_H;
    s_canvas_buf = heap_caps_aligned_calloc(64, 1, buf_bytes,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_canvas_buf) {
        ESP_LOGE(TAG, "❌ Canvas 缓冲区分配失败(需要 %u 字节 PSRAM)",
                 (unsigned)buf_bytes);
        return false;
    }

    s_canvas = lv_canvas_create(s_chart_container);
    lv_canvas_set_buffer(s_canvas, s_canvas_buf, CANVAS_W, CANVAS_H,
                         STOCK_CANVAS_CF);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_canvas_fill_bg(s_canvas, C_BG_MAIN, LV_OPA_COVER);
    lv_obj_remove_flag(s_canvas, LV_OBJ_FLAG_CLICKABLE);
    s_px_buf = s_canvas_buf;
    s_px_stride = (int32_t)lv_canvas_get_draw_buf(s_canvas)->header.stride;
    ESP_LOGI(TAG, "📊 Canvas 画布创建成功: %dx%d, RGB888, stride=%ld",
             CANVAS_W, CANVAS_H, (long)s_px_stride);
    return true;
}

static void _release_chart_canvas_cache(void) {
    _clear_crosshair_ex(false);
    _clear_chart_objects();

    if (s_canvas) {
        lv_obj_delete(s_canvas);
        s_canvas = NULL;
    }
    if (s_canvas_buf) {
        heap_caps_free(s_canvas_buf);
        s_canvas_buf = NULL;
    }
    s_px_buf = NULL;
    s_px_stride = 0;
    s_cached_cw = 0;
    s_cached_ch = 0;
    ESP_LOGI(TAG, "🧹 股票图表画布缓存已释放");
}

void ui_stock_viewer_destroy(void) {
    ui_stock_viewer_hide();
    ESP_LOGI(TAG, "✅ 股票查看器已挂起，等待后台任务退出后释放缓存");
}

void ui_stock_viewer_show(void) {
    if (!s_root) return;
    s_cleanup_pending = false;
    s_release_async_queued = false;
    s_returning_home = false;
    _ensure_chart_canvas();
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_root);
    s_stock_visible = true;
    s_stock_stop = false;
    _redraw_current_chart();
    _start_visible_tasks();
    ESP_LOGI(TAG, "🖥️ 股票查看器已显示");
}

void ui_stock_viewer_hide(void) {
    if (!s_root) return;
    _stop_visible_tasks();
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    _clear_crosshair_ex(false);
    if (s_modal) {
        _close_modal();
    }
    if (s_del_modal) {
        _close_del_confirm();
    }
    _schedule_stock_cleanup();
    ESP_LOGI(TAG, "🖥️ 股票查看器已隐藏");
}

void ui_stock_viewer_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx) {
    s_back_cb = cb;
    s_back_user_ctx = user_ctx;
}

void ui_stock_viewer_add_stock(const char *code) {
    if (!code || s_count >= MAX_STOCKS) return;
    int idx = s_count;
    strncpy(s_codes[idx], code, sizeof(s_codes[0]) - 1);
    memset(&s_rt[idx], 0, sizeof(stock_info_t));
    snprintf(s_rt[idx].code, sizeof(s_rt[0].code), "%s", code);
    snprintf(s_rt[idx].name, sizeof(s_rt[0].name), "%s", s_query_name);
    s_count++;
    s_sel         = idx;
    s_kline_dirty = true;
    _stock_save_codes();
}

/* ════════════════════════════════════════════════════
   删除自选股
   ════════════════════════════════════════════════════ */
static void _remove_stock(int idx) {
    if (idx < 0 || idx >= s_count) return;
    ESP_LOGI(TAG, "🖱️ 删除自选股 [%d] %s", idx, s_codes[idx]);
    /* 向前移动数组 */
    for (int i = idx; i < s_count - 1; i++) {
        memcpy(s_codes[i], s_codes[i + 1], sizeof(s_codes[0]));
        s_rt[i] = s_rt[i + 1];
    }
    s_count--;
    memset(s_codes[s_count], 0, sizeof(s_codes[0]));
    memset(&s_rt[s_count], 0, sizeof(stock_info_t));
    /* 修正选中索引 */
    if (s_sel >= s_count) s_sel = s_count > 0 ? s_count - 1 : 0;
    s_kline_dirty = true;
    _stock_save_codes();
}

/* ════════════════════════════════════════════════════
   删除确认弹窗
   ════════════════════════════════════════════════════ */
static void _del_yes_cb(lv_event_t *e) {
    if (s_del_target >= 0 && s_del_target < s_count) {
        _remove_stock(s_del_target);
        _update_list();
        _update_header();
        _update_info_bar();
    }
    _close_del_confirm();
}
static void _del_no_cb(lv_event_t *e) { _close_del_confirm(); }

static void _close_del_confirm(void) {
    if (s_del_modal) { lv_obj_delete(s_del_modal); s_del_modal = NULL; }
    s_del_target = -1;
}

static void _open_del_confirm(int idx) {
    if (idx < 0 || idx >= s_count) return;
    s_del_target = idx;

    s_del_modal = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_del_modal);
    lv_obj_set_size(s_del_modal, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_del_modal, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_del_modal, LV_OPA_60, 0);

    lv_obj_t *card = lv_obj_create(s_del_modal);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 340, 160);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, C_BG_CARD, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    studio_add_ivory_panel(card);
    lv_obj_set_style_border_color(card, C_UP, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, 16, 0);

    /* "删除 XXX ?" */
    lv_obj_t *msg = lv_label_create(card);
    char msg_buf[64];
    const char *name = strlen(s_rt[idx].name) > 0 ? s_rt[idx].name : s_codes[idx];
    snprintf(msg_buf, sizeof(msg_buf), "删除 %s ?", name);
    lv_label_set_text(msg, msg_buf);
    lv_obj_align(msg, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_text_font(msg, app_assets_font_body_25(), 0);
    lv_obj_set_style_text_color(msg, C_TEXT_PRI, 0);

    /* 按钮行 */
    lv_obj_t *btn_row = lv_obj_create(card);
    lv_obj_remove_style_all(btn_row);
    lv_obj_set_size(btn_row, LV_PCT(100), 50);
    lv_obj_align(btn_row, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_SPACE_EVENLY,
                           LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* "取消" 按钮 */
    lv_obj_t *btn_no = lv_obj_create(btn_row);
    lv_obj_remove_style_all(btn_no);
    lv_obj_set_size(btn_no, 120, 42);
    lv_obj_set_style_bg_color(btn_no, C_BG_PANEL, 0);
    lv_obj_set_style_bg_opa(btn_no, LV_OPA_COVER, 0);
    studio_add_wood_key(btn_no, STUDIO_KEY_MAPLE);
    lv_obj_set_style_border_color(btn_no, C_BORDER, 0);
    lv_obj_set_style_border_width(btn_no, 1, 0);
    lv_obj_set_style_radius(btn_no, 8, 0);
    lv_obj_add_flag(btn_no, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn_no, _del_no_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_no = lv_label_create(btn_no);
    lv_label_set_text(lbl_no, "取消");
    lv_obj_center(lbl_no);
    lv_obj_set_style_text_font(lbl_no, app_assets_font_body_25(), 0);
    lv_obj_set_style_text_color(lbl_no, C_TEXT_SEC, 0);

    /* "确认" 按钮 */
    lv_obj_t *btn_yes = lv_obj_create(btn_row);
    lv_obj_remove_style_all(btn_yes);
    lv_obj_set_size(btn_yes, 120, 42);
    lv_obj_set_style_bg_color(btn_yes, C_DEL_BG, 0);
    lv_obj_set_style_bg_opa(btn_yes, LV_OPA_COVER, 0);
    studio_add_wood_key(btn_yes, STUDIO_KEY_CLAY);
    lv_obj_set_style_radius(btn_yes, 8, 0);
    lv_obj_add_flag(btn_yes, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn_yes, _del_yes_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_yes = lv_label_create(btn_yes);
    lv_label_set_text(lbl_yes, "确认");
    lv_obj_center(lbl_yes);
    lv_obj_set_style_text_font(lbl_yes, app_assets_font_body_25(), 0);
    lv_obj_set_style_text_color(lbl_yes, lv_color_hex(STUDIO_PAPER), 0);
}

/* ════════════════════════════════════════════════════
   左侧面板构建
   ════════════════════════════════════════════════════ */
static void _on_row_click(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < s_count) _set_selected(idx);
}
static void _on_row_long(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < s_count) _open_del_confirm(idx);
}
static void _on_add_click(lv_event_t *e) { _open_add_modal(); }
static void _on_back_click(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    _request_return_home("按钮");
}

static void _build_left_panel(lv_obj_t *parent) {
    lv_obj_t *left = lv_obj_create(parent);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, PANEL_W, LV_PCT(100));
    lv_obj_set_style_bg_color(left, C_BG_PANEL, 0);
    lv_obj_set_style_bg_opa(left, LV_OPA_COVER, 0);
    studio_add_ivory_panel(left);
    lv_obj_set_style_border_side(left, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_color(left, C_BORDER, 0);
    lv_obj_set_style_border_width(left, 1, 0);
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    s_left_panel = left;

    /* 标题行 */
    lv_obj_t *hdr = lv_obj_create(left);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 46);
    lv_obj_set_style_bg_color(hdr, C_BG_PANEL, 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_left(hdr, 12, 0);
    lv_obj_set_style_pad_right(hdr, 10, 0);

    app_nav_button_create_home(hdr, LV_ALIGN_LEFT_MID, 0, 0, _on_back_click,
                               NULL);

    lv_obj_t *hdr_lbl = lv_label_create(hdr);
    /* "自选股" */
    lv_label_set_text(hdr_lbl, "自选股");
    lv_obj_align(hdr_lbl, LV_ALIGN_LEFT_MID, 126, 0);
    lv_obj_set_style_text_color(hdr_lbl, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(hdr_lbl, app_assets_font_body_25(), 0);

    /* 标题栏右侧 + 按钮 */
    lv_obj_t *btn_add = lv_obj_create(hdr);
    lv_obj_remove_style_all(btn_add);
    lv_obj_set_size(btn_add, 36, 26);
    lv_obj_align(btn_add, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(btn_add, C_BG_CARD, 0);
    lv_obj_set_style_bg_opa(btn_add, LV_OPA_COVER, 0);
    studio_add_wood_key(btn_add, STUDIO_KEY_HONEY);
    lv_obj_set_style_border_color(btn_add, C_ACCENT, 0);
    lv_obj_set_style_border_width(btn_add, 1, 0);
    lv_obj_set_style_radius(btn_add, 6, 0);
    lv_obj_add_flag(btn_add, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn_add, _on_add_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *btn_lbl = lv_label_create(btn_add);
    lv_label_set_text(btn_lbl, "+");
    lv_obj_center(btn_lbl);
    lv_obj_set_style_text_color(btn_lbl, C_ACCENT, 0);
    lv_obj_set_style_text_font(btn_lbl, app_assets_font_body_25(), 0);

    /* 分隔线 */
    lv_obj_t *sep0 = lv_obj_create(left);
    lv_obj_remove_style_all(sep0);
    lv_obj_set_size(sep0, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep0, C_BORDER, 0);
    lv_obj_set_style_bg_opa(sep0, LV_OPA_COVER, 0);

    /* 股票条目 */
    for (int i = 0; i < MAX_STOCKS; i++) {
        lv_obj_t *row = lv_obj_create(left);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), ITEM_H);
        lv_obj_set_style_bg_color(row, C_BG_PANEL, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_left(row, 12, 0);
        lv_obj_set_style_pad_right(row, 10, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        /* 按下态反馈 */
        lv_obj_set_style_bg_color(row, C_BG_PRESS, LV_STATE_PRESSED);
        /* 点击选中 + 长按删除 */
        lv_obj_add_event_cb(row, _on_row_click, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, _on_row_long, LV_EVENT_LONG_PRESSED,
                            (void *)(intptr_t)i);

        lv_obj_t *d = lv_obj_create(row);
        lv_obj_set_size(d, 7, 7);
        lv_obj_align(d, LV_ALIGN_LEFT_MID, 0, -8);
        lv_obj_set_style_bg_color(d, C_TEXT_SEC, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(d, 0, 0);

        lv_obj_t *lname = lv_label_create(row);
        lv_obj_align(lname, LV_ALIGN_TOP_LEFT, 16, 6);
        lv_obj_set_style_text_color(lname, C_TEXT_PRI, 0);
        lv_obj_set_style_text_font(lname, app_assets_font_body_25(), 0);
        lv_label_set_text(lname, "--");

        lv_obj_t *lcode = lv_label_create(row);
        lv_obj_align(lcode, LV_ALIGN_BOTTOM_LEFT, 16, -6);
        lv_obj_set_style_text_color(lcode, C_TEXT_SEC, 0);
        lv_obj_set_style_text_font(lcode, app_assets_font_number_24(), 0);
        lv_label_set_text(lcode, "--");

        lv_obj_t *lprice = lv_label_create(row);
        lv_obj_align(lprice, LV_ALIGN_TOP_RIGHT, -8, 6);
        lv_obj_set_style_text_color(lprice, C_TEXT_PRI, 0);
        lv_obj_set_style_text_font(lprice, app_assets_font_number_24(), 0);
        lv_label_set_text(lprice, "--");

        lv_obj_t *lpc = lv_label_create(row);
        lv_obj_align(lpc, LV_ALIGN_BOTTOM_RIGHT, -8, -6);
        lv_obj_set_style_text_color(lpc, C_TEXT_SEC, 0);
        lv_obj_set_style_text_font(lpc, app_assets_font_number_24(), 0);
        lv_label_set_text(lpc, "--");

        /* 分隔线 */
        lv_obj_t *sep = lv_obj_create(left);
        lv_obj_remove_style_all(sep);
        lv_obj_set_size(sep, LV_PCT(100), 1);
        lv_obj_set_style_bg_color(sep, C_BORDER, 0);
        lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);

        s_items[i] = (item_ui_t){ row, d, lname, lcode, lprice, lpc };
    }
}

/* ════════════════════════════════════════════════════
   右侧面板构建
   ════════════════════════════════════════════════════ */
static void _build_right_panel(lv_obj_t *parent) {
    lv_obj_t *right = lv_obj_create(parent);
    lv_obj_remove_style_all(right);
    lv_obj_set_flex_grow(right, 1);
    lv_obj_set_height(right, LV_PCT(100));
    lv_obj_set_style_bg_color(right, C_BG_MAIN, 0);
    lv_obj_set_style_bg_opa(right, LV_OPA_COVER, 0);
    studio_add_ivory_panel(right);
    lv_obj_set_style_pad_hor(right, 16, 0);
    lv_obj_set_style_pad_top(right, 6, 0);
    lv_obj_set_style_pad_bottom(right, 4, 0);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(right, 2, 0);

    /* ── 顶部 header: 名称/代码 + 价格/涨跌幅/涨跌额 ── */
    lv_obj_t *hdr = lv_obj_create(right);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 60);
    lv_obj_set_style_bg_color(hdr, C_BG_MAIN, 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_TRANSP, 0);

    /* 左侧: 名称 + 代码 */
    s_hdr_name = lv_label_create(hdr);
    lv_obj_align(s_hdr_name, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_text_color(s_hdr_name, C_TEXT_PRI, 0);
    lv_obj_set_style_text_font(s_hdr_name, app_assets_font_body_25(), 0);
    lv_label_set_text(s_hdr_name, "--");

    s_hdr_code = lv_label_create(hdr);
    lv_obj_align(s_hdr_code, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_text_color(s_hdr_code, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_hdr_code, app_assets_font_number_24(), 0);
    lv_label_set_text(s_hdr_code, "--");

    /* 右侧: flex 行 -> 价格 | 涨跌幅 | 涨跌额 */
    lv_obj_t *hdr_right = lv_obj_create(hdr);
    lv_obj_remove_style_all(hdr_right);
    lv_obj_set_size(hdr_right, 560, 60);
    lv_obj_align(hdr_right, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_flex_flow(hdr_right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr_right, LV_FLEX_ALIGN_END,
                           LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hdr_right, 24, 0);

    s_hdr_price = lv_label_create(hdr_right);
    lv_obj_set_style_text_color(s_hdr_price, C_TEXT_PRI, 0);
    lv_obj_set_style_text_font(s_hdr_price, app_assets_font_number_24(), 0);
    lv_label_set_text(s_hdr_price, "--");

    s_hdr_pc = lv_label_create(hdr_right);
    lv_obj_set_style_text_color(s_hdr_pc, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_hdr_pc, app_assets_font_number_24(), 0);
    lv_label_set_text(s_hdr_pc, "--");

    s_hdr_ud = lv_label_create(hdr_right);
    lv_obj_set_style_text_color(s_hdr_ud, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_hdr_ud, app_assets_font_number_24(), 0);
    lv_label_set_text(s_hdr_ud, "--");

    /* ── 分隔线 ── */
    lv_obj_t *sep = lv_obj_create(right);
    lv_obj_remove_style_all(sep);
    lv_obj_set_size(sep, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep, C_BORDER, 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);

    /* ── K线图容器 ── */
    s_chart_container = lv_obj_create(right);
    lv_obj_remove_style_all(s_chart_container);
    lv_obj_set_width(s_chart_container, LV_PCT(100));
    lv_obj_set_flex_grow(s_chart_container, 1);
    lv_obj_set_style_bg_color(s_chart_container, C_BG_MAIN, 0);
    lv_obj_set_style_bg_opa(s_chart_container, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_chart_container, C_BORDER, 0);
    lv_obj_set_style_border_width(s_chart_container, 1, 0);
    lv_obj_set_style_radius(s_chart_container, 6, 0);
    lv_obj_set_style_pad_all(s_chart_container, 8, 0);
    lv_obj_clear_flag(s_chart_container, LV_OBJ_FLAG_SCROLLABLE);
    /* 滑动手势 + 十字光标检测 */
    lv_obj_add_flag(s_chart_container, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_chart_container, _chart_swipe_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_chart_container, _chart_swipe_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_chart_container, _chart_swipe_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_chart_container, _stock_back_event_cb, LV_EVENT_GESTURE, NULL);

    /* 📊 Canvas 画布按需创建，退出股票页后仅释放大画布缓存，保留页面骨架 */
    _ensure_chart_canvas();

    /* 网格线改为 canvas 虚线绘制(见 _redraw_chart/_redraw_kline) */

    /* "暂无数据" 标签 */
    s_no_data_label = lv_label_create(s_chart_container);
    /* "暂无数据" */
    lv_label_set_text(s_no_data_label, "暂无数据");
    lv_obj_center(s_no_data_label);
    lv_obj_set_style_text_color(s_no_data_label, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_no_data_label, app_assets_font_body_25(), 0);

    /* 模式指示标签(右上角) "分时" / "日K" */
    s_mode_label = lv_label_create(hdr);
    /* "分时" */
    lv_label_set_text(s_mode_label, "分时");
    lv_obj_align(s_mode_label, LV_ALIGN_LEFT_MID, 214, 0);
    lv_obj_set_style_text_color(s_mode_label, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_mode_label, app_assets_font_body_25(), 0);

    /* ── 底部信息栏(横排1行5格, 每格: 标签+数值横排, 20px) ── */
    lv_obj_t *info_bar = lv_obj_create(right);
    lv_obj_remove_style_all(info_bar);
    lv_obj_set_size(info_bar, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(info_bar, C_BG_CARD, 0);
    lv_obj_set_style_bg_opa(info_bar, LV_OPA_COVER, 0);
    studio_add_ivory_panel(info_bar);
    lv_obj_set_style_radius(info_bar, 6, 0);
    lv_obj_set_style_pad_all(info_bar, 4, 0);
    lv_obj_set_flex_flow(info_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(info_bar, LV_FLEX_ALIGN_SPACE_EVENLY,
                           LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* 每格: 标签+数值 横排, 20px */
    #define MAKE_INFO_CELL(parent, title_hex, var_lbl) do { \
        lv_obj_t *cell = lv_obj_create(parent); \
        lv_obj_remove_style_all(cell); \
        lv_obj_set_flex_grow(cell, 1); \
        lv_obj_set_height(cell, LV_SIZE_CONTENT); \
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_ROW); \
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, \
                               LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER); \
        lv_obj_set_style_pad_column(cell, 4, 0); \
        lv_obj_t *t = lv_label_create(cell); \
        lv_label_set_text(t, title_hex); \
        lv_obj_set_style_text_color(t, C_TEXT_SEC, 0); \
        lv_obj_set_style_text_font(t, app_assets_font_body_25(), 0); \
        var_lbl = lv_label_create(cell); \
        lv_label_set_text(var_lbl, "--"); \
        lv_obj_set_style_text_color(var_lbl, C_TEXT_PRI, 0); \
        lv_obj_set_style_text_font(var_lbl, app_assets_font_number_24(), 0); \
    } while(0)

    MAKE_INFO_CELL(info_bar, "开", s_info_open);
    MAKE_INFO_CELL(info_bar, "高", s_info_high);
    MAKE_INFO_CELL(info_bar, "低", s_info_low);
    MAKE_INFO_CELL(info_bar, "昨收", s_info_pre);
    MAKE_INFO_CELL(info_bar, "量", s_info_vol);
    lv_obj_set_style_text_font(s_info_vol, app_assets_font_body_25(), 0);

    #undef MAKE_INFO_CELL
}


/* ════════════════════════════════════════════════════
   列表/头部/信息栏 刷新
   ════════════════════════════════════════════════════ */
static void _update_list(void) {
    for (int i = 0; i < MAX_STOCKS; i++) {
        if (i < s_count) {
            lv_obj_clear_flag(s_items[i].row, LV_OBJ_FLAG_HIDDEN);
            const stock_info_t *r = &s_rt[i];
            lv_label_set_text(s_items[i].lbl_name,
                              strlen(r->name) > 0 ? r->name : "--");
            lv_label_set_text(s_items[i].lbl_code,
                              strlen(r->code) > 0 ? r->code : "--");

            if (r->current_price > 0.001f) {
                char buf[16];
                snprintf(buf, sizeof(buf), "%.2f", r->current_price);
                lv_label_set_text(s_items[i].lbl_price, buf);
                lv_obj_set_style_text_color(s_items[i].lbl_price,
                                            _col(r->pc), 0);
                snprintf(buf, sizeof(buf), "%+.2f%%", r->pc);
                lv_label_set_text(s_items[i].lbl_pc, buf);
                lv_obj_set_style_text_color(s_items[i].lbl_pc,
                                            _col(r->pc), 0);
            } else {
                lv_label_set_text(s_items[i].lbl_price, "--");
                lv_label_set_text(s_items[i].lbl_pc, "--");
                lv_obj_set_style_text_color(s_items[i].lbl_price,
                                            C_TEXT_PRI, 0);
                lv_obj_set_style_text_color(s_items[i].lbl_pc,
                                            C_TEXT_SEC, 0);
            }

            /* 选中态圆点 */
            lv_color_t dot_c = (i == s_sel) ? C_ACCENT : C_TEXT_SEC;
            lv_obj_set_style_bg_color(s_items[i].dot, dot_c, 0);
            /* 选中态左边框 */
            if (i == s_sel) {
                lv_obj_set_style_border_side(s_items[i].row,
                                             LV_BORDER_SIDE_LEFT, 0);
                lv_obj_set_style_border_color(s_items[i].row, C_ACCENT, 0);
                lv_obj_set_style_border_width(s_items[i].row, 3, 0);
            } else {
                lv_obj_set_style_border_width(s_items[i].row, 0, 0);
            }
        } else {
            lv_obj_add_flag(s_items[i].row, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void _update_header(void) {
    if (s_count == 0) {
        lv_label_set_text(s_hdr_name, "--");
        lv_label_set_text(s_hdr_code, "--");
        lv_label_set_text(s_hdr_price, "--");
        lv_label_set_text(s_hdr_pc, "--");
        lv_label_set_text(s_hdr_ud, "--");
        return;
    }
    const stock_info_t *r = &s_rt[s_sel];
    lv_label_set_text(s_hdr_name, strlen(r->name) > 0 ? r->name : "--");
    lv_label_set_text(s_hdr_code, strlen(r->code) > 0 ? r->code : "--");

    if (r->current_price > 0.001f) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%.2f", r->current_price);
        lv_label_set_text(s_hdr_price, buf);
        lv_obj_set_style_text_color(s_hdr_price, _col(r->pc), 0);

        snprintf(buf, sizeof(buf), "%+.2f%%", r->pc);
        lv_label_set_text(s_hdr_pc, buf);
        lv_obj_set_style_text_color(s_hdr_pc, _col(r->pc), 0);

        snprintf(buf, sizeof(buf), "%+.2f", r->ud);
        lv_label_set_text(s_hdr_ud, buf);
        lv_obj_set_style_text_color(s_hdr_ud, _col(r->pc), 0);
    } else {
        lv_label_set_text(s_hdr_price, "--");
        lv_label_set_text(s_hdr_pc, "--");
        lv_label_set_text(s_hdr_ud, "--");
    }
}

static void _update_info_bar(void) {
    if (s_count == 0) return;
    const stock_info_t *r = &s_rt[s_sel];
    char buf[24];

    if (r->open > 0.001f) {
        snprintf(buf, sizeof(buf), "%.2f", r->open);
        lv_label_set_text(s_info_open, buf);
    } else {
        lv_label_set_text(s_info_open, "--");
    }

    if (r->high > 0.001f) {
        snprintf(buf, sizeof(buf), "%.2f", r->high);
        lv_label_set_text(s_info_high, buf);
        lv_obj_set_style_text_color(s_info_high, _col(r->high - r->pre_close), 0);
    } else {
        lv_label_set_text(s_info_high, "--");
    }

    if (r->low > 0.001f) {
        snprintf(buf, sizeof(buf), "%.2f", r->low);
        lv_label_set_text(s_info_low, buf);
        lv_obj_set_style_text_color(s_info_low, _col(r->low - r->pre_close), 0);
    } else {
        lv_label_set_text(s_info_low, "--");
    }

    if (r->pre_close > 0.001f) {
        snprintf(buf, sizeof(buf), "%.2f", r->pre_close);
        lv_label_set_text(s_info_pre, buf);
    } else {
        lv_label_set_text(s_info_pre, "--");
    }

    /* 成交量: 优先使用实时行情的 volume */
    if (r->volume > 0.001f) {
        _fmt_volume(buf, sizeof(buf), r->volume);
        lv_label_set_text(s_info_vol, buf);
    } else {
        lv_label_set_text(s_info_vol, "--");
    }
}


/* ── 图表对象标记: 用 USER_1 标记所有动态绘制的图表标签对象 ── */
#define CHART_OBJ_FLAG  LV_OBJ_FLAG_USER_1

/** 清除图表容器中所有带 CHART_OBJ_FLAG 标记的标签 + 清空 canvas */
static void _clear_chart_objects(void) {
    /* 直接清空像素缓冲区(纯内存操作, 极快) */
    _buf_clear();
    /* 仅删除少量价格刻度标签(~10个) */
    if (!s_chart_container) return;
    uint32_t cnt = lv_obj_get_child_count(s_chart_container);
    for (int i = (int)cnt - 1; i >= 0; i--) {
        lv_obj_t *ch = lv_obj_get_child(s_chart_container, i);
        if (lv_obj_has_flag(ch, CHART_OBJ_FLAG)) {
            lv_obj_delete(ch);
        }
    }
}

/* ════════════════════════════════════════════════════
   分时折线图绘制 (直接像素操作版, 零 LVGL draw pipeline 开销)
   ════════════════════════════════════════════════════ */
static void _redraw_chart(void) {
    if (!s_chart_container || !s_canvas || !s_px_buf) return;

    _clear_chart_objects();

    if (s_timeline_count < 2) {
        lv_obj_clear_flag(s_no_data_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(s_canvas);
        return;
    }
    lv_obj_add_flag(s_no_data_label, LV_OBJ_FLAG_HIDDEN);

    /* 使用缓存的容器尺寸(避免每次 lv_obj_update_layout 的开销) */
    if (s_cached_cw == 0) {
        lv_obj_update_layout(s_chart_container);
        s_cached_cw = lv_obj_get_content_width(s_chart_container);
        s_cached_ch = lv_obj_get_content_height(s_chart_container);
    }
    int cw = s_cached_cw;
    int ch_full = s_cached_ch;
    if (cw < 10 || ch_full < 10) return;

    int cvs_w = (cw < CANVAS_W) ? cw : CANVAS_W;
    int cvs_h = (ch_full < CANVAS_H) ? ch_full : CANVAS_H;

    int left_margin = 50;
    int draw_w = cvs_w - left_margin;
    if (draw_w < 20) draw_w = cvs_w;

    int vol_h = cvs_h / 5;
    int ch = cvs_h - vol_h - 4;
    if (ch < 30) { ch = cvs_h; vol_h = 0; }

    /* 计算价格范围 */
    float hi = -1e9f, lo = 1e9f;
    float pre = (s_sel < s_count) ? s_rt[s_sel].pre_close : 0.0f;
    float vol_max = 0.0f;
    for (int i = 0; i < s_timeline_count; i++) {
        float p = s_timeline[i].price;
        if (p > hi) hi = p;
        if (p < lo) lo = p;
        if (s_timeline[i].avg > 0.001f) {
            if (s_timeline[i].avg > hi) hi = s_timeline[i].avg;
            if (s_timeline[i].avg < lo) lo = s_timeline[i].avg;
        }
        if (s_timeline[i].volume > vol_max) vol_max = s_timeline[i].volume;
    }
    if (pre > 0.001f) {
        if (pre > hi) hi = pre;
        if (pre < lo) lo = pre;
    }
    float range = hi - lo;
    if (range < 0.01f) range = 0.01f;
    float mf = range * 0.05f;
    hi += mf; lo -= mf; range = hi - lo;

    /* 左侧价格刻度(LVGL label, 仅 5 个) */
    for (int i = 0; i <= 4; i++) {
        float tick_p = hi - range * i / 4.0f;
        int tick_y = (int)((float)i / 4.0f * ch);
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%.2f", tick_p);
        lv_obj_t *tl = lv_label_create(s_chart_container);
        lv_label_set_text(tl, tbuf);
        lv_obj_set_pos(tl, 0, tick_y - 8);
        lv_color_t tc = C_TEXT_SEC;  /* 分时图刻度统一次要色(专业风格) */
        lv_obj_set_style_text_color(tl, tc, 0);
        lv_obj_set_style_text_font(tl, app_assets_font_body_25(), 0);
        lv_obj_add_flag(tl, CHART_OBJ_FLAG);
        lv_obj_clear_flag(tl, LV_OBJ_FLAG_CLICKABLE);
    }

    /* ── 直接像素绘制 ── */
    float x_step = (float)draw_w / 47.0f;

    /* 缓存绘制参数(十字光标复用) */
    s_draw_hi = hi; s_draw_lo = lo; s_draw_range = range;
    s_draw_left_margin = left_margin; s_draw_w = draw_w;
    s_draw_ch = ch; s_draw_cvs_w = cvs_w; s_draw_cvs_h = cvs_h;
    s_draw_x_step = x_step;

    /* 昨收参考线(白色虚线, 专业分时图标配) — 预混合避免 PSRAM 读 */
    if (pre > 0.001f) {
        int y_pre = (int)((hi - pre) / range * ch);
        if (y_pre >= 0 && y_pre < ch) {
            lv_color_t pre_pm = _premix(C_TEXT_SEC, C_BG_MAIN, 120);
            _buf_dash_hline(left_margin, cvs_w - 1, y_pre, pre_pm, 255, 8, 6);
        }
    }

    /* 水平网格虚线(4条, 在渐变填充之前绘制, 被填充覆盖后若隐若现) */
    {
        lv_color_t grid_pm = _premix(C_GRID, C_BG_MAIN, 180);
        for (int gi = 1; gi <= 4; gi++) {
            int gy = (int)((float)gi / 5.0f * cvs_h);
            _buf_dash_hline(left_margin, cvs_w - 1, gy, grid_pm, 255, 4, 4);
        }
    }

    /* 渐变填充 — 逐列插值, 从折线到底部渐变加深(KLineChart area风格)
     * KLineChart: offset 0(折线处) = rgba(33,150,243, 0.01)
     *             offset 1(底部)   = rgba(33,150,243, 0.2)
     * 预计算渐变色查找表(按高度分 ch 级), 避免逐像素 _premix */
    #define GRAD_STEPS 64
    lv_color_t grad_lut[GRAD_STEPS];
    for (int g = 0; g < GRAD_STEPS; g++) {
        /* opa: 3(折线处) → 50(底部) */
        uint8_t opa = (uint8_t)(3 + 47 * g / (GRAD_STEPS - 1));
        grad_lut[g] = _premix(C_TL_FILL, C_BG_MAIN, opa);
    }
    for (int i = 0; i < s_timeline_count - 1; i++) {
        float p0 = s_timeline[i].price;
        float p1 = s_timeline[i + 1].price;
        int slot0 = _timeline_slot_from_time(s_timeline[i].time);
        int slot1 = _timeline_slot_from_time(s_timeline[i + 1].time);
        if (slot0 < 0) slot0 = i;
        if (slot1 < 0) slot1 = i + 1;
        int x0 = _timeline_x_from_slot(left_margin, draw_w, slot0);
        int x1 = _timeline_x_from_slot(left_margin, draw_w, slot1);
        int y0 = (int)((hi - p0) / range * ch);
        int y1 = (int)((hi - p1) / range * ch);
        int seg_w = x1 - x0;
        if (seg_w < 1) seg_w = 1;
        for (int dx = 0; dx < seg_w; dx++) {
            int px = x0 + dx;
            if (px < left_margin || px >= cvs_w) continue;
            int py = y0 + (y1 - y0) * dx / seg_w;
            if (py < 0) py = 0;
            int fh = ch - py;
            if (fh < 1) continue;
            /* 逐像素写入渐变色(查表, 无乘除) */
            for (int fy = py; fy < ch; fy++) {
                int gi = (fy - py) * (GRAD_STEPS - 1) / fh;
                _px_write(s_px_buf + fy * s_px_stride +
                              px * STOCK_CANVAS_PX_BYTES,
                          grad_lut[gi]);
            }
        }
    }
    /* 最后一个点的单列渐变填充 */
    {
        int last_slot = _timeline_slot_from_time(s_timeline[s_timeline_count - 1].time);
        if (last_slot < 0) last_slot = s_timeline_count - 1;
        int last_x = _timeline_x_from_slot(left_margin, draw_w, last_slot);
        float lp = s_timeline[s_timeline_count - 1].price;
        int ly = (int)((hi - lp) / range * ch);
        if (ly < 0) ly = 0;
        if (last_x >= left_margin && last_x < cvs_w && ch - ly > 0) {
            int fh = ch - ly;
            for (int fy = ly; fy < ch; fy++) {
                int gi = (fy - ly) * (GRAD_STEPS - 1) / fh;
                _px_write(s_px_buf + fy * s_px_stride +
                              last_x * STOCK_CANVAS_PX_BYTES,
                          grad_lut[gi]);
            }
        }
    }
    #undef GRAD_STEPS

    /* 折线(价格线, 2px 宽) — 统一蓝色(专业分时图风格) */
    for (int i = 0; i < s_timeline_count - 1; i++) {
        float p0 = s_timeline[i].price;
        float p1 = s_timeline[i + 1].price;
        int slot0 = _timeline_slot_from_time(s_timeline[i].time);
        int slot1 = _timeline_slot_from_time(s_timeline[i + 1].time);
        if (slot0 < 0) slot0 = i;
        if (slot1 < 0) slot1 = i + 1;
        int x0 = _timeline_x_from_slot(left_margin, draw_w, slot0);
        int x1 = _timeline_x_from_slot(left_margin, draw_w, slot1);
        int y0 = (int)((hi - p0) / range * ch);
        int y1 = (int)((hi - p1) / range * ch);
        _buf_line2(x0, y0, x1, y1, C_TL_LINE, 255);
    }

    /* 均价线(橙色, 1px) */
    bool has_avg = false;
    for (int i = 0; i < s_timeline_count && !has_avg; i++) {
        if (s_timeline[i].avg > 0.001f) has_avg = true;
    }
    if (has_avg) {
        for (int i = 0; i < s_timeline_count - 1; i++) {
            float a0 = s_timeline[i].avg;
            float a1 = s_timeline[i + 1].avg;
            if (a0 < 0.001f || a1 < 0.001f) continue;
            int slot0 = _timeline_slot_from_time(s_timeline[i].time);
            int slot1 = _timeline_slot_from_time(s_timeline[i + 1].time);
            if (slot0 < 0) slot0 = i;
            if (slot1 < 0) slot1 = i + 1;
            int x0 = _timeline_x_from_slot(left_margin, draw_w, slot0);
            int x1 = _timeline_x_from_slot(left_margin, draw_w, slot1);
            int y0 = (int)((hi - a0) / range * ch);
            int y1 = (int)((hi - a1) / range * ch);
            _buf_line(x0, y0, x1, y1, C_AVG_LINE, 255);
        }
    }

    /* 底部成交量柱状图 */
    if (vol_h > 0 && vol_max > 0.001f) {
        int bar_w = (int)(x_step);
        if (bar_w < 1) bar_w = 1;
        if (bar_w > 12) bar_w = 12;
        for (int i = 0; i < s_timeline_count; i++) {
            float v = s_timeline[i].volume;
            if (v < 0.001f) continue;
            int bar_h = (int)(v / vol_max * vol_h);
            if (bar_h < 1) bar_h = 1;
            int slot = _timeline_slot_from_time(s_timeline[i].time);
            if (slot < 0) slot = i;
            int bx = _timeline_x_from_slot(left_margin, draw_w, slot);
            int by = cvs_h - bar_h;
            lv_color_t vc = (pre > 0.001f && s_timeline[i].price >= pre) ? C_UP : C_DOWN;
            lv_color_t vc_pm = _premix(vc, C_BG_MAIN, 100);
            _buf_fill(bx, by, bar_w, bar_h, vc_pm, 255);
        }
    }

    /* 通知 LVGL 刷新 canvas 显示 */
    lv_obj_invalidate(s_canvas);

    /* 最新价格标注(LVGL label) */
    float last_p = s_timeline[s_timeline_count - 1].price;
    int y_last = (int)((hi - last_p) / range * ch);
    if (y_last >= 0 && y_last < ch) {
        char pbuf[16];
        snprintf(pbuf, sizeof(pbuf), "%.2f", last_p);
        lv_obj_t *lbl = lv_label_create(s_chart_container);
        lv_label_set_text(lbl, pbuf);
        int ly = y_last - 10;
        if (ly < 0) ly = 0;
        if (ly > ch - 20) ly = ch - 20;
        lv_obj_set_pos(lbl, cw - 60, ly);
        lv_obj_set_style_text_color(lbl, C_TL_LINE, 0);
        lv_obj_set_style_text_font(lbl, app_assets_font_body_25(), 0);
        lv_obj_add_flag(lbl, CHART_OBJ_FLAG);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    }
}

/* ════════════════════════════════════════════════════
   日K蜡烛图绘制 (直接像素操作版本, 零 LVGL draw 开销)
   ════════════════════════════════════════════════════ */
static void _redraw_kline(void) {
    if (!s_chart_container || !s_canvas || !s_px_buf) return;

    _clear_chart_objects();

    if (s_dkline_count < 2) {
        lv_obj_clear_flag(s_no_data_label, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(s_no_data_label, LV_OBJ_FLAG_HIDDEN);

    /* 使用缓存的容器尺寸(避免每次 lv_obj_update_layout 的开销) */
    if (s_cached_cw == 0) {
        lv_obj_update_layout(s_chart_container);
        s_cached_cw = lv_obj_get_content_width(s_chart_container);
        s_cached_ch = lv_obj_get_content_height(s_chart_container);
    }
    int cw = s_cached_cw;
    int ch_full = s_cached_ch;
    if (cw < 10 || ch_full < 10) return;

    int cvs_w = (cw < CANVAS_W) ? cw : CANVAS_W;
    int cvs_h = (ch_full < CANVAS_H) ? ch_full : CANVAS_H;

    /* 左侧留 50px 给价格刻度 */
    int left_margin = 50;
    int draw_w = cvs_w - left_margin;
    if (draw_w < 20) draw_w = cvs_w;

    /* 底部 20% 留给成交量柱状图 */
    int vol_h = cvs_h / 5;
    int ch = cvs_h - vol_h - 4;  /* 蜡烛区高度, 4px 间隔 */
    if (ch < 20) { ch = cvs_h; vol_h = 0; }

    /* 计算价格范围 */
    float hi = -1e9f, lo = 1e9f;
    float vol_max = 0.0f;
    for (int i = 0; i < s_dkline_count; i++) {
        if (s_dkline[i].high > hi) hi = s_dkline[i].high;
        if (s_dkline[i].low  < lo) lo = s_dkline[i].low;
        if (s_dkline[i].volume > vol_max) vol_max = s_dkline[i].volume;
    }
    float range = hi - lo;
    if (range < 0.01f) range = 0.01f;
    float margin_f = range * 0.05f;
    hi += margin_f;
    lo -= margin_f;
    range = hi - lo;

    /* ── 左侧价格刻度(LVGL label, 仅 5 个) ── */
    for (int i = 0; i <= 4; i++) {
        float tick_p = hi - range * i / 4.0f;
        int tick_y = (int)((float)i / 4.0f * ch);
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%.2f", tick_p);
        lv_obj_t *tl = lv_label_create(s_chart_container);
        lv_label_set_text(tl, tbuf);
        lv_obj_set_pos(tl, 0, tick_y - 8);
        lv_obj_set_style_text_color(tl, C_TEXT_SEC, 0);
        lv_obj_set_style_text_font(tl, app_assets_font_body_25(), 0);
        lv_obj_add_flag(tl, CHART_OBJ_FLAG);
        lv_obj_clear_flag(tl, LV_OBJ_FLAG_CLICKABLE);
    }

    /* ── 直接像素绘制(纯内存操作) ── */
    int n = s_dkline_count;
    int gap = 2;
    int candle_w = (draw_w - gap * (n + 1)) / n;
    if (candle_w < 3) candle_w = 3;
    if (candle_w > 14) candle_w = 14;
    int total_w = n * candle_w + (n - 1) * gap;
    int x_off = left_margin + (draw_w - total_w) / 2;

    /* 缓存绘制参数(十字光标复用) */
    s_draw_hi = hi; s_draw_lo = lo; s_draw_range = range;
    s_draw_left_margin = left_margin; s_draw_w = draw_w;
    s_draw_ch = ch; s_draw_cvs_w = cvs_w; s_draw_cvs_h = cvs_h;
    s_draw_candle_w = candle_w; s_draw_gap = gap; s_draw_x_off = x_off;

    /* 水平网格虚线(4条) */
    {
        lv_color_t grid_pm = _premix(C_GRID, C_BG_MAIN, 180);
        for (int gi = 1; gi <= 4; gi++) {
            int gy = (int)((float)gi / 5.0f * cvs_h);
            _buf_dash_hline(left_margin, cvs_w - 1, gy, grid_pm, 255, 4, 4);
        }
    }

    /* 最新收盘价水平参考线(虚线) — 预混合 */
    float last_close = s_dkline[n - 1].close;
    int y_last = (int)((hi - last_close) / range * ch);
    if (y_last >= 0 && y_last < ch) {
        lv_color_t acc_pm = _premix(C_ACCENT, C_BG_MAIN, 100);
        _buf_dash_hline(left_margin, cvs_w - 1, y_last, acc_pm, 255, 6, 4);
    }

    for (int i = 0; i < n; i++) {
        const stock_kline_point_t *k = &s_dkline[i];
        /* 涨跌判断: 相对前一日收盘价(与 Web 端一致) */
        float prev_close = (i > 0) ? s_dkline[i - 1].close : k->open;
        bool is_up = (k->close >= prev_close);
        lv_color_t col = is_up ? C_UP : C_DOWN;

        int x = x_off + i * (candle_w + gap);

        /* 影线(上下引线): 蜡烛中心 2px 宽 */
        int y_high = (int)((hi - k->high) / range * ch);
        int y_low  = (int)((hi - k->low)  / range * ch);
        int wick_x = x + candle_w / 2;
        _buf_vline(wick_x, y_high, y_low, col, 255);
        if (candle_w >= 5) {
            _buf_vline(wick_x - 1, y_high, y_low, col, 255);
        }

        /* 实体(开盘-收盘) */
        float body_top = is_up ? k->close : k->open;
        float body_bot = is_up ? k->open  : k->close;
        int y_top = (int)((hi - body_top) / range * ch);
        int y_bot = (int)((hi - body_bot) / range * ch);
        int body_h = y_bot - y_top;
        if (body_h < 2) body_h = 2;  /* 十字星至少2px */
        _buf_fill(x, y_top, candle_w, body_h, col, 255);

        /* 成交量柱状图(底部区域) — 预混合 opa=100 */
        if (vol_h > 0 && vol_max > 0.001f) {
            int bar_h = (int)(k->volume / vol_max * vol_h);
            if (bar_h < 1) bar_h = 1;
            int bar_y = cvs_h - bar_h;
            lv_color_t col_pm = _premix(col, C_BG_MAIN, 100);
            _buf_fill(x, bar_y, candle_w, bar_h, col_pm, 255);
        }
    }

    /* 通知 LVGL 刷新 canvas 显示 */
    lv_obj_invalidate(s_canvas);

    /* 右侧价格标注(LVGL label) */
    if (y_last >= 0 && y_last < ch) {
        char price_buf[16];
        snprintf(price_buf, sizeof(price_buf), "%.2f", last_close);
        lv_obj_t *lbl = lv_label_create(s_chart_container);
        lv_label_set_text(lbl, price_buf);
        lv_obj_set_pos(lbl, cw - 60, y_last - 10);
        lv_obj_set_style_text_color(lbl, C_ACCENT, 0);
        lv_obj_set_style_text_font(lbl, app_assets_font_body_25(), 0);
        lv_obj_add_flag(lbl, CHART_OBJ_FLAG);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    }
}

/* ════════════════════════════════════════════════════
   根据当前模式绘制对应图表
   ════════════════════════════════════════════════════ */
static void _redraw_current_chart(void) {
    if (s_chart_mode == CHART_MODE_DAILY_K) {
        _redraw_kline();
    } else {
        _redraw_chart();
    }
    /* 更新模式指示标签(含数据根数) */
    if (s_mode_label) {
        char mode_buf[32];
        if (s_chart_mode == CHART_MODE_DAILY_K) {
            /* "日K 60" */
            snprintf(mode_buf, sizeof(mode_buf), "日K %d", s_dkline_count);
        } else {
            /* "分时 48" */
            snprintf(mode_buf, sizeof(mode_buf), "分时 %d", s_timeline_count);
        }
        lv_label_set_text(s_mode_label, mode_buf);
    }
}

/* ════════════════════════════════════════════════════
   十字光标: 触摸查看数据点(类似东方财富/同花顺)
   ════════════════════════════════════════════════════ */

/** 清除十字光标，可选择是否重绘原图 */
static void _clear_crosshair_ex(bool redraw) {
    if (!s_crosshair_active) return;
    s_crosshair_active = false;
    s_crosshair_idx = -1;
    /* 删除浮窗标签 */
    if (s_crosshair_lbl) {
        lv_obj_delete(s_crosshair_lbl);
        s_crosshair_lbl = NULL;
    }
    if (redraw) {
        _redraw_current_chart();
    }
}

/** 清除十字光标(重绘原图 + 删除浮窗) */
static void _clear_crosshair(void) {
    _clear_crosshair_ex(true);
}

/** 根据触摸X坐标(相对于 chart_container 内容区)绘制十字光标 */
static void _draw_crosshair(int touch_x) {
    if (!s_canvas || !s_px_buf || s_draw_range < 0.001f) return;

    int idx = -1;
    float price = 0, vol = 0;
    const char *time_str = NULL;
    float open_p = 0, high_p = 0, low_p = 0, close_p = 0;
    bool is_kline = (s_chart_mode == CHART_MODE_DAILY_K);

    if (is_kline) {
        /* 日K模式: 根据蜡烛位置映射 */
        if (s_dkline_count < 2) return;
        int step = s_draw_candle_w + s_draw_gap;
        if (step < 1) step = 1;
        idx = (touch_x - s_draw_x_off + step / 2) / step;
        if (idx < 0) idx = 0;
        if (idx >= s_dkline_count) idx = s_dkline_count - 1;
        const stock_kline_point_t *k = &s_dkline[idx];
        price = k->close; open_p = k->open; high_p = k->high;
        low_p = k->low; vol = k->volume; close_p = k->close;
        time_str = k->date;
    } else {
        /* 分时模式: 根据 48 个交易时段槽位映射，触摸时吸附到最近已有数据点 */
        if (s_timeline_count < 2 || s_draw_x_step < 0.1f) return;
        int target_slot = (int)((float)(touch_x - s_draw_left_margin) * 47.0f /
                                (float)s_draw_w + 0.5f);
        if (target_slot < 0) target_slot = 0;
        if (target_slot > 47) target_slot = 47;
        int best_dist = 1000;
        for (int i = 0; i < s_timeline_count; i++) {
            int slot = _timeline_slot_from_time(s_timeline[i].time);
            if (slot < 0) slot = i;
            int dist = slot - target_slot;
            if (dist < 0) dist = -dist;
            if (dist < best_dist) {
                best_dist = dist;
                idx = i;
            }
        }
        if (idx < 0) idx = 0;
        price = s_timeline[idx].price;
        vol = s_timeline[idx].volume;
        time_str = s_timeline[idx].time;
    }

    /* 如果索引没变, 不重绘 */
    if (idx == s_crosshair_idx && s_crosshair_active) return;
    s_crosshair_idx = idx;
    s_crosshair_active = true;

    /* 先重绘原图(清除上一次的十字线) */
    if (is_kline) {
        _redraw_kline();
    } else {
        _redraw_chart();
    }

    /* 计算十字线坐标 */
    int cx, cy;
    if (is_kline) {
        cx = s_draw_x_off + idx * (s_draw_candle_w + s_draw_gap) + s_draw_candle_w / 2;
        cy = (int)((s_draw_hi - price) / s_draw_range * s_draw_ch);
    } else {
        int slot = _timeline_slot_from_time(s_timeline[idx].time);
        if (slot < 0) slot = idx;
        cx = _timeline_x_from_slot(s_draw_left_margin, s_draw_w, slot);
        cy = (int)((s_draw_hi - price) / s_draw_range * s_draw_ch);
    }

    /* 画竖虚线 */
    lv_color_t line_c = _premix(C_TEXT_PRI, C_BG_MAIN, 180);
    for (int y = 0; y < s_draw_cvs_h; y += 4) {
        int ye = y + 2;
        if (ye >= s_draw_cvs_h) ye = s_draw_cvs_h - 1;
        _buf_vline(cx, y, ye, line_c, 255);
    }
    /* 画横虚线 */
    if (cy >= 0 && cy < s_draw_ch) {
        _buf_dash_hline(s_draw_left_margin, s_draw_cvs_w - 1, cy, line_c, 255, 4, 3);
    }

    /* 十字交叉点小圆(5x5 实心方块近似) */
    lv_color_t dot_c = C_ACCENT;
    _buf_fill(cx - 2, cy - 2, 5, 5, dot_c, 255);

    lv_obj_invalidate(s_canvas);

    /* ── 浮窗数据标签 ── */
    if (!s_crosshair_lbl) {
        s_crosshair_lbl = lv_obj_create(s_chart_container);
        lv_obj_remove_style_all(s_crosshair_lbl);
        lv_obj_set_style_bg_color(s_crosshair_lbl, lv_color_hex(0xD4B895), 0);
        lv_obj_set_style_bg_opa(s_crosshair_lbl, LV_OPA_90, 0);
        lv_obj_set_style_border_color(s_crosshair_lbl, C_ACCENT, 0);
        lv_obj_set_style_border_width(s_crosshair_lbl, 1, 0);
        lv_obj_set_style_radius(s_crosshair_lbl, 6, 0);
        lv_obj_set_style_pad_all(s_crosshair_lbl, 6, 0);
        lv_obj_set_size(s_crosshair_lbl, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(s_crosshair_lbl, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(s_crosshair_lbl, 2, 0);
        lv_obj_clear_flag(s_crosshair_lbl, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }

    /* 清除旧内容 */
    lv_obj_clean(s_crosshair_lbl);

    /* 构建浮窗内容 */
    char buf[48];

    /* 时间/日期 */
    if (time_str && strlen(time_str) > 0) {
        lv_obj_t *l = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(l, time_str);
        lv_obj_set_style_text_color(l, C_TEXT_SEC, 0);
        lv_obj_set_style_text_font(l, app_assets_font_body_25(), 0);
    }

    if (is_kline) {
        /* 日K: 开/高/低/收 */
        /* "开" */
        snprintf(buf, sizeof(buf), "开 %.2f", open_p);
        lv_obj_t *lo1 = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(lo1, buf);
        lv_obj_set_style_text_color(lo1, C_TEXT_PRI, 0);
        lv_obj_set_style_text_font(lo1, app_assets_font_body_25(), 0);

        /* "高" */
        snprintf(buf, sizeof(buf), "高 %.2f", high_p);
        lv_obj_t *lh = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(lh, buf);
        lv_obj_set_style_text_color(lh, (close_p >= open_p) ? C_UP : C_DOWN, 0);
        lv_obj_set_style_text_font(lh, app_assets_font_body_25(), 0);

        /* "低" */
        snprintf(buf, sizeof(buf), "低 %.2f", low_p);
        lv_obj_t *ll = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(ll, buf);
        lv_obj_set_style_text_color(ll, (close_p >= open_p) ? C_UP : C_DOWN, 0);
        lv_obj_set_style_text_font(ll, app_assets_font_body_25(), 0);

        /* "收" */
        snprintf(buf, sizeof(buf), "收 %.2f", close_p);
        lv_obj_t *lc = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(lc, buf);
        lv_obj_set_style_text_color(lc, (close_p >= open_p) ? C_UP : C_DOWN, 0);
        lv_obj_set_style_text_font(lc, app_assets_font_body_25(), 0);
    } else {
        /* 分时: 价格 */
        float pre = (s_sel < s_count) ? s_rt[s_sel].pre_close : 0.0f;
        snprintf(buf, sizeof(buf), "%.2f", price);
        lv_obj_t *lp = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(lp, buf);
        lv_color_t pc = (pre > 0.001f) ? ((price >= pre) ? C_UP : C_DOWN) : C_TEXT_PRI;
        lv_obj_set_style_text_color(lp, pc, 0);
        lv_obj_set_style_text_font(lp, app_assets_font_body_25(), 0);

        /* 涨跌幅 */
        if (pre > 0.001f) {
            float pct = (price - pre) / pre * 100.0f;
            snprintf(buf, sizeof(buf), "%+.2f%%", pct);
            lv_obj_t *lpct = lv_label_create(s_crosshair_lbl);
            lv_label_set_text(lpct, buf);
            lv_obj_set_style_text_color(lpct, pc, 0);
            lv_obj_set_style_text_font(lpct, app_assets_font_body_25(), 0);
        }
    }

    /* 成交量 */
    if (vol > 0.001f) {
        char vbuf[24];
        _fmt_volume(vbuf, sizeof(vbuf), vol);
        /* "量" */
        snprintf(buf, sizeof(buf), "量%s", vbuf);
        lv_obj_t *lv = lv_label_create(s_crosshair_lbl);
        lv_label_set_text(lv, buf);
        lv_obj_set_style_text_color(lv, C_TEXT_SEC, 0);
        lv_obj_set_style_text_font(lv, app_assets_font_body_25(), 0);
    }

    /* 🖥️ 浮窗定位: 先布局获取实际尺寸, 再精确钳位到画布内部 */
    lv_obj_update_layout(s_crosshair_lbl);
    int lbl_w = lv_obj_get_width(s_crosshair_lbl);
    int lbl_h = lv_obj_get_height(s_crosshair_lbl);
    if (lbl_w < 80) lbl_w = 120;   /* 首次 SIZE_CONTENT 可能还没算好, 给安全默认值 */
    if (lbl_h < 40) lbl_h = is_kline ? 160 : 110;

    int margin = 8;  /* 浮窗与画布边缘的最小间距 */
    int gap = 12;    /* 浮窗与十字竖线的间距 */

    /* X: 放在十字线对侧, 但钳位在画布有效区域内 */
    int lbl_x;
    if (cx > s_draw_cvs_w / 2) {
        /* 十字线在右半边 → 浮窗放左侧 */
        lbl_x = cx - lbl_w - gap;
    } else {
        /* 十字线在左半边 → 浮窗放右侧 */
        lbl_x = cx + gap;
    }
    int x_min = s_draw_left_margin + margin;
    int x_max = s_draw_cvs_w - lbl_w - margin;
    if (x_max < x_min) x_max = x_min;
    if (lbl_x < x_min) lbl_x = x_min;
    if (lbl_x > x_max) lbl_x = x_max;

    /* Y: 垂直居中于十字横线, 钳位在画布内 */
    int lbl_y = cy - lbl_h / 2;
    int y_min = margin;
    int y_max = s_draw_cvs_h - lbl_h - margin;
    if (y_max < y_min) y_max = y_min;
    if (lbl_y < y_min) lbl_y = y_min;
    if (lbl_y > y_max) lbl_y = y_max;

    lv_obj_set_pos(s_crosshair_lbl, lbl_x, lbl_y);
}

/* ════════════════════════════════════════════════════
   图表区域触摸事件(十字光标 + 滑动切换)
   ════════════════════════════════════════════════════ */
static void _chart_swipe_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        s_swipe_start_x = p.x;
        s_swipe_start_y = p.y;
        s_is_swiping = false;  /* 🖱️ 新触摸开始, 重置滑动标志 */
    } else if (code == LV_EVENT_PRESSING) {
        /* 🖱️ 已锁定为滑动手势, 后续帧直接跳过 */
        if (s_is_swiping) return;

        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        int32_t dx = p.x - s_swipe_start_x;
        int32_t dy = p.y - s_swipe_start_y;
        int32_t abs_dx = dx > 0 ? dx : -dx;
        int32_t abs_dy = dy > 0 ? dy : -dy;

        /* 垂直滑动优先识别为退出手势，避免进入十字光标重绘路径 */
        if (!s_crosshair_active && abs_dy > SWIPE_THRESHOLD &&
            abs_dy > abs_dx + 20) {
            s_is_swiping = true;
            return;
        }

        /* 水平位移超过阈值且十字光标尚未激活 → 判定为滑动切换手势 */
        if (!s_crosshair_active && abs_dx > SWIPE_THRESHOLD) {
            s_is_swiping = true;  /* 🖱️ 锁定为滑动, 不再激活十字光标 */
            return;
        }

        /* 否则进入十字光标模式: 将屏幕坐标转换为 chart_container 内容区坐标 */
        lv_area_t cont_area;
        lv_obj_get_coords(s_chart_container, &cont_area);
        int rel_x = p.x - cont_area.x1 - lv_obj_get_style_pad_left(s_chart_container, 0);
        _draw_crosshair(rel_x);
    } else if (code == LV_EVENT_RELEASED) {
        lv_point_t p;
        lv_indev_t *indev = lv_indev_active();
        if (indev) {
            lv_indev_get_point(indev, &p);
            int32_t dx = p.x - s_swipe_start_x;
            int32_t dy = p.y - s_swipe_start_y;
            if (LV_ABS(dy) > SWIPE_THRESHOLD && LV_ABS(dy) > LV_ABS(dx) + 20) {
                _clear_crosshair_ex(false);
                _request_return_home(dy < 0 ? "上滑" : "下滑");
                lv_indev_wait_release(indev);
                s_is_swiping = false;
                return;
            }
        }
        if (s_crosshair_active) {
            /* 🖱️ 松手: 清除十字光标 */
            _clear_crosshair();
            return;
        }
        if (s_is_swiping) {
            /* 🖱️ 滑动手势完成: 切换图表模式 */
            int32_t dx = p.x - s_swipe_start_x;
            if (dx > SWIPE_THRESHOLD || dx < -SWIPE_THRESHOLD) {
                if (s_chart_mode == CHART_MODE_TIMELINE) {
                    s_chart_mode = CHART_MODE_DAILY_K;
                } else {
                    s_chart_mode = CHART_MODE_TIMELINE;
                }
                ESP_LOGI(TAG, "🖱️ 图表模式切换: %s",
                         s_chart_mode == CHART_MODE_DAILY_K ? "日K" : "分时");
                _redraw_current_chart();
            }
            s_is_swiping = false;
        }
    }
}

static void _stock_back_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev || s_modal || s_del_modal) {
        return;
    }

    if (code == LV_EVENT_GESTURE) {
        lv_dir_t dir = lv_indev_get_gesture_dir(indev);
        if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
            _clear_crosshair_ex(false);
            _request_return_home(dir == LV_DIR_TOP ? "上滑" : "下滑");
            lv_indev_wait_release(indev);
            lv_event_stop_bubbling(e);
        }
        return;
    }

    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &s_back_touch_start);
        s_back_touch_tracking = true;
        s_back_triggered = false;
        return;
    }

    if (code == LV_EVENT_PRESSING && s_back_touch_tracking &&
        !s_back_triggered) {
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        int32_t dx = point.x - s_back_touch_start.x;
        int32_t dy = point.y - s_back_touch_start.y;
        if (LV_ABS(dy) > SWIPE_THRESHOLD && LV_ABS(dy) > LV_ABS(dx) + 20) {
            s_back_triggered = true;
            s_back_touch_tracking = false;
            _clear_crosshair_ex(false);
            _request_return_home(dy < 0 ? "上滑" : "下滑");
            lv_indev_wait_release(indev);
            lv_event_stop_bubbling(e);
        }
        return;
    }

    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_back_touch_tracking = false;
    }
}

static void _stock_enable_gesture_bubble_tree(lv_obj_t *obj) {
    if (!obj) return;
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);

    uint32_t child_count = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < child_count; i++) {
        _stock_enable_gesture_bubble_tree(lv_obj_get_child(obj, i));
    }
}

static void _request_return_home(const char *reason) {
    if (s_returning_home) {
        return;
    }
    s_returning_home = true;
    s_back_touch_tracking = false;
    s_back_triggered = true;
    ESP_LOGI(TAG, "🖱️ 股票页%s返回主页面", reason ? reason : "请求");
    if (s_back_cb) {
        s_back_cb(s_back_user_ctx);
    } else {
        ui_stock_viewer_hide();
    }
}

/* ════════════════════════════════════════════════════
   选中切换
   ════════════════════════════════════════════════════ */
static void _set_selected(int idx) {
    if (idx < 0 || idx >= s_count || idx == s_sel) return;
    int64_t t0 = esp_timer_get_time();
    s_sel = idx;
    s_kline_dirty = true;
    s_dkline_loaded = false;  /* 切换股票时重置日K加载标志 */

    /* 💾 从 SD 卡加载日K缓存，实现秒显 */
    int cached = kline_cache_load(s_codes[idx], s_dkline, DKLINE_BARS);
    int64_t t1 = esp_timer_get_time();
    if (cached > 0) {
        s_dkline_count = cached;
    } else {
        s_dkline_count = 0;
    }

    /* 不清空旧分时数据(保留上一支的图表避免空白闪烁, 新数据到后立即覆盖) */

    _update_list();
    _update_header();
    _update_info_bar();
    int64_t t2 = esp_timer_get_time();
    /* 立即用缓存数据绘制(如果有) */
    _redraw_current_chart();
    int64_t t3 = esp_timer_get_time();
    ESP_LOGI(TAG, "⏰ 切换耗时: SD=%lldms UI=%lldms 绘制=%lldms 总=%lldms",
             (t1 - t0) / 1000, (t2 - t1) / 1000, (t3 - t2) / 1000, (t3 - t0) / 1000);

    /* ⚡ 唤醒分时任务立即拉取新股票分时(独立任务, 不被日K阻塞) */
    if (s_stock_visible && !s_stock_stop && s_timeline_task) {
        xTaskNotifyGive(s_timeline_task);
    }
}


/* ════════════════════════════════════════════════════
   添加自选股弹窗
   ════════════════════════════════════════════════════ */
static lv_obj_t *_make_btn(lv_obj_t *parent, const char *txt, int w, int h,
                            lv_color_t bg, lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_20, LV_PART_MAIN);
    studio_add_wood_key(btn, STUDIO_KEY_MAPLE);
    lv_obj_set_style_bg_opa(btn, LV_OPA_50, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_radius(btn, 12, LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(btn, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_border_opa(btn, 26, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(btn, 0, LV_PART_MAIN);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_center(lbl);
    lv_obj_set_style_text_color(lbl, C_TEXT_PRI, LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, app_assets_font_ui_25(), LV_PART_MAIN);
    return btn;
}

static void _numkey_press(lv_event_t *e);
static void _numkey_del(lv_event_t *e);
static void _numkey_query(lv_event_t *e);
static void _close_modal(void);
static void _close_modal_event(lv_event_t *e);
static void _confirm_add(lv_event_t *e);
static void _refresh_input_display(void);
static void _query_result_async(void *user_data);

static void _open_add_modal(void) {
    if (s_count >= MAX_STOCKS) {
        ESP_LOGW(TAG, "⚠️ 自选股已满");
        /* 自选股已满 */
        return;
    }
    memset(s_input_buf, 0, sizeof(s_input_buf));
    memset(s_query_code, 0, sizeof(s_query_code));
    memset(s_query_name, 0, sizeof(s_query_name));

    s_modal = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_modal);
    lv_obj_set_size(s_modal, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_modal, LV_OPA_60, 0);

    lv_obj_t *card = lv_obj_create(s_modal);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 430, 414);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(0xF6E5CC), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    studio_add_ivory_panel(card);
    lv_obj_set_style_border_color(card, C_ACCENT, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, 16, 0);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "添加自选股");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_set_style_text_font(title, app_assets_font_body_25(), 0);

    /* 输入显示区 */
    s_ta_input = lv_label_create(card);
    lv_label_set_text(s_ta_input, "______");
    lv_obj_set_width(s_ta_input, 220);
    lv_obj_align(s_ta_input, LV_ALIGN_TOP_MID, 0, 38);
    lv_obj_set_style_text_color(s_ta_input, C_TEXT_PRI, 0);
    lv_obj_set_style_text_font(s_ta_input, app_assets_font_title_40(), 0);
    lv_obj_set_style_text_align(s_ta_input, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(s_ta_input, 6, 0);

    /* 查询结果 */
    s_lbl_result = lv_label_create(card);
    lv_label_set_text(s_lbl_result, "");
    lv_obj_set_width(s_lbl_result, 300);
    lv_obj_align(s_lbl_result, LV_ALIGN_TOP_MID, 0, 86);
    lv_obj_set_style_text_color(s_lbl_result, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_lbl_result, app_assets_font_body_25(), 0);
    lv_obj_set_style_text_align(s_lbl_result, LV_TEXT_ALIGN_CENTER, 0);

    /* 🎛️ 9 宫格数字区，沿用配网页半透明按键风格 */
    lv_obj_t *kb = lv_obj_create(card);
    lv_obj_remove_style_all(kb);
    lv_obj_set_size(kb, 246, 168);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 128);

    static const char *keys[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9"};
    for (int i = 0; i < 9; i++) {
        int row = i / 3;
        int col = i % 3;
        lv_obj_t *b = _make_btn(kb, keys[i], 74, 48,
                                lv_color_hex(0xFFFFFF), _numkey_press);
        lv_obj_set_pos(b, col * 86, row * 60);
    }

    lv_obj_t *action_row = lv_obj_create(card);
    lv_obj_remove_style_all(action_row);
    lv_obj_set_size(action_row, 336, 50);
    lv_obj_align(action_row, LV_ALIGN_BOTTOM_MID, 0, -18);

    lv_obj_t *bdel = _make_btn(action_row, "退格", 100, 48,
                               lv_color_hex(0xFFFFFF), _numkey_del);
    lv_obj_set_pos(bdel, 0, 0);

    lv_obj_t *bzero = _make_btn(action_row, "0", 74, 48,
                                lv_color_hex(0xFFFFFF), _numkey_press);
    lv_obj_set_pos(bzero, 112, 0);

    lv_obj_t *bquery = _make_btn(action_row, "查询", 138, 48,
                                 C_ACCENT, _numkey_query);
    lv_obj_set_pos(bquery, 198, 0);
    lv_obj_set_style_bg_opa(bquery, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bquery, LV_OPA_COVER,
                            LV_PART_MAIN | LV_STATE_PRESSED);

    /* 确认添加按钮(初始隐藏) */
    s_btn_confirm = _make_btn(card,
        "确认添加",
        128, 36, C_ACCENT, _confirm_add);
    lv_obj_align(s_btn_confirm, LV_ALIGN_TOP_RIGHT, -4, 0);
    lv_obj_set_style_bg_opa(s_btn_confirm, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_btn_confirm, LV_OPA_COVER,
                            LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_flag(s_btn_confirm, LV_OBJ_FLAG_HIDDEN);

    /* 关闭按钮 "X" */
    lv_obj_t *bclose = lv_obj_create(card);
    lv_obj_remove_style_all(bclose);
    lv_obj_set_size(bclose, 56, 36);
    lv_obj_align(bclose, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(bclose, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bclose, _close_modal_event, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xlbl = lv_label_create(bclose);
    lv_label_set_text(xlbl, "关闭");
    lv_obj_center(xlbl);
    lv_obj_set_style_text_color(xlbl, C_TEXT_SEC, 0);
    lv_obj_set_style_text_font(xlbl, app_assets_font_body_25(), 0);
}


/* ════════════════════════════════════════════════════
   弹窗输入处理
   ════════════════════════════════════════════════════ */
static void _refresh_input_display(void) {
    if (!s_ta_input) return;
    int len = strlen(s_input_buf);
    char disp[16];
    for (int i = 0; i < 6; i++) {
        disp[i] = (i < len) ? s_input_buf[i] : '_';
    }
    disp[6] = '\0';
    lv_label_set_text(s_ta_input, disp);
}

static void _numkey_press(lv_event_t *e) {
    lv_obj_t *btn = lv_event_get_target(e);
    lv_obj_t *lbl = lv_obj_get_child(btn, 0);
    if (!lbl) return;
    const char *txt = lv_label_get_text(lbl);
    if (!txt || !txt[0]) return;

    if (s_query_task) {
        s_query_cancel = true;
    }
    if (s_lbl_result) {
        lv_label_set_text(s_lbl_result, "");
        lv_obj_set_style_text_color(s_lbl_result, C_TEXT_SEC, 0);
    }
    if (s_btn_confirm) {
        lv_obj_add_flag(s_btn_confirm, LV_OBJ_FLAG_HIDDEN);
    }

    int len = strlen(s_input_buf);
    if (len >= 6) return;
    s_input_buf[len] = txt[0];
    s_input_buf[len + 1] = '\0';
    _refresh_input_display();
}

static void _numkey_del(lv_event_t *e) {
    if (s_query_task) {
        s_query_cancel = true;
    }
    if (s_lbl_result) {
        lv_label_set_text(s_lbl_result, "");
        lv_obj_set_style_text_color(s_lbl_result, C_TEXT_SEC, 0);
    }
    if (s_btn_confirm) {
        lv_obj_add_flag(s_btn_confirm, LV_OBJ_FLAG_HIDDEN);
    }

    int len = strlen(s_input_buf);
    if (len > 0) {
        s_input_buf[len - 1] = '\0';
        _refresh_input_display();
    }
}

static void _numkey_query(lv_event_t *e) {
    int len = strlen(s_input_buf);
    if (len != 6) {
        if (s_lbl_result)
            lv_label_set_text(s_lbl_result,
                "请输入6位代码");
        return;
    }

    /* 取消之前的查询 */
    if (s_query_task) {
        s_query_cancel = true;
        if (s_lbl_result) {
            lv_label_set_text(s_lbl_result, "正在取消上次查询");
        }
        return;
    }

    if (s_lbl_result)
        lv_label_set_text(s_lbl_result, "查询中...");
    if (s_btn_confirm)
        lv_obj_add_flag(s_btn_confirm, LV_OBJ_FLAG_HIDDEN);

    snprintf(s_query_code, sizeof(s_query_code), "%s", s_input_buf);
    s_query_cancel = false;
    s_query_seq++;
    if (_start_query_task() != pdPASS) {
        s_query_task = NULL;
        if (s_lbl_result) {
            lv_label_set_text(s_lbl_result, "查询任务创建失败");
            lv_obj_set_style_text_color(s_lbl_result, C_DOWN, 0);
        }
    }
}

static void _close_modal(void) {
    /* 取消查询任务 */
    if (s_query_task) {
        s_query_cancel = true;
    }
    if (s_modal) { lv_obj_delete(s_modal); s_modal = NULL; }
    s_ta_input   = NULL;
    s_lbl_result = NULL;
    s_btn_confirm = NULL;
    s_query_seq++;
}

static void _close_modal_event(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    _close_modal();
}

static void _confirm_add(lv_event_t *e) {
    if (strlen(s_input_buf) != 6) return;
    /* 检查重复 */
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_codes[i], s_input_buf) == 0) {
            _close_modal();
            _set_selected(i);
            return;
        }
    }
    ui_stock_viewer_add_stock(s_input_buf);
    _close_modal();
    _update_list();
    _update_header();
    _update_info_bar();
}

static void _query_result_async(void *user_data) {
    uint32_t seq = (uint32_t)(uintptr_t)user_data;
    if (seq != s_query_seq || !s_stock_visible || !s_lbl_result) {
        return;
    }

    lv_label_set_text(s_lbl_result, s_query_result_text);
    lv_obj_set_style_text_color(s_lbl_result,
                                s_query_result_ok ? C_ACCENT : C_DOWN, 0);
    if (s_btn_confirm) {
        if (s_query_result_ok) {
            lv_obj_clear_flag(s_btn_confirm, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_btn_confirm, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static BaseType_t _start_query_task(void) {
    const UBaseType_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    BaseType_t ret = xTaskCreateWithCaps(_query_task_fn, "stock_q",
                                         STOCK_QUERY_STACK_BYTES, NULL,
                                         STOCK_TASK_PRIO, &s_query_task, caps);
    if (ret != pdPASS) {
        size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t int_lfb = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t ps_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        size_t ps_lfb = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_LOGE(TAG,
                 "❌ 股票查询任务创建失败: ret=%ld 内部RAM=%u/%u PSRAM=%u/%u",
                 (long)ret, (unsigned)int_free, (unsigned)int_lfb,
                 (unsigned)ps_free, (unsigned)ps_lfb);
        return ret;
    }

    ESP_LOGI(TAG, "✅ 股票查询任务已创建(PSRAM栈 %d 字节)", STOCK_QUERY_STACK_BYTES);
    app_page_runtime_track_task(APP_PAGE_STOCK, "stock_q", s_query_task);
    return ret;
}

static BaseType_t _create_stock_psram_task(TaskFunction_t task_fn,
                                           const char *name,
                                           uint32_t stack_bytes,
                                           UBaseType_t priority,
                                           TaskHandle_t *handle) {
    const UBaseType_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    BaseType_t ret = xTaskCreateWithCaps(task_fn, name, stack_bytes, NULL,
                                         priority, handle, caps);
    if (ret != pdPASS) {
        size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t int_lfb = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t ps_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        size_t ps_lfb = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_LOGE(TAG,
                 "❌ 股票任务创建失败: name=%s ret=%ld stack=%" PRIu32 " 内部RAM=%u/%u PSRAM=%u/%u",
                 name, (long)ret, stack_bytes, (unsigned)int_free,
                 (unsigned)int_lfb, (unsigned)ps_free, (unsigned)ps_lfb);
    } else {
        ESP_LOGI(TAG, "✅ 股票任务已创建: name=%s PSRAM栈=%" PRIu32 " 字节",
                 name, stack_bytes);
        if (handle && *handle) {
            app_page_runtime_track_task(APP_PAGE_STOCK, name, *handle);
        }
    }
    return ret;
}

static void _start_visible_tasks(void) {
    if (!s_root || s_stock_stop) {
        return;
    }
    if (!s_data_task) {
        if (_create_stock_psram_task(_data_task_fn, "stock_data",
                                     STOCK_DATA_STACK_BYTES, STOCK_TASK_PRIO,
                                     &s_data_task) != pdPASS) {
            s_data_task = NULL;
        }
    }
    if (!s_timeline_task) {
        if (_create_stock_psram_task(_timeline_task_fn, "timeline",
                                     STOCK_TIMELINE_STACK_BYTES, STOCK_TASK_PRIO,
                                     &s_timeline_task) != pdPASS) {
            s_timeline_task = NULL;
        }
    } else {
        xTaskNotifyGive(s_timeline_task);
    }
}

static void _stop_visible_tasks(void) {
    s_stock_visible = false;
    s_stock_stop = true;
    if (s_timeline_task) {
        xTaskNotifyGive(s_timeline_task);
    }
    if (s_query_task) {
        s_query_cancel = true;
    }
}

static bool _stock_tasks_active(void) {
    return s_data_task || s_timeline_task || s_query_task;
}

static void _schedule_stock_cleanup(void) {
    if (!s_root || s_stock_visible) {
        return;
    }

    s_cleanup_pending = true;
    _queue_stock_release_if_idle();

    if (!_stock_tasks_active() || s_cleanup_task) {
        return;
    }

    if (_create_stock_psram_task(_stock_cleanup_task_fn, "stock_clean",
                                 STOCK_CLEANUP_STACK_BYTES, 1,
                                 &s_cleanup_task) != pdPASS) {
        s_cleanup_task = NULL;
        ESP_LOGW(TAG, "⚠️ 股票缓存清理任务创建失败，等待下次页面切换重试");
    }
}

static void _stock_cleanup_task_fn(void *arg) {
    (void)arg;
    const TickType_t step = pdMS_TO_TICKS(100);
    int waited_ms = 0;

    while (s_cleanup_pending && !s_stock_visible && _stock_tasks_active() && waited_ms < 6000) {
        if (s_timeline_task) {
            xTaskNotifyGive(s_timeline_task);
        }
        s_query_cancel = true;
        vTaskDelay(step);
        waited_ms += 100;
    }

    _queue_stock_release_if_idle();

    if (s_cleanup_pending && _stock_tasks_active()) {
        ESP_LOGW(TAG, "⚠️ 股票后台任务仍在退出，暂缓释放 UI 缓存");
    }

    s_cleanup_task = NULL;
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(NULL);
}

static void _queue_stock_release_if_idle(void) {
    if (!s_cleanup_pending || s_release_async_queued || s_stock_visible || _stock_tasks_active()) {
        return;
    }

    s_release_async_queued = true;
    if (app_page_runtime_lvgl_async_call(_stock_release_ui_async, NULL) !=
        ESP_OK) {
        s_release_async_queued = false;
    }
}

static void _stock_release_ui_async(void *user_data) {
    (void)user_data;
    s_release_async_queued = false;

    if (!s_cleanup_pending || s_stock_visible || _stock_tasks_active()) {
        return;
    }

    _release_chart_canvas_cache();
    s_cleanup_pending = false;

    ESP_LOGI(TAG, "🧹 股票页面重资源已释放，页面骨架继续缓存");
}

static bool _stock_task_delay_ms(uint32_t ms) {
    uint32_t left = ms;
    while (!s_stock_stop && left > 0) {
        uint32_t step = left > 100 ? 100 : left;
        vTaskDelay(pdMS_TO_TICKS(step));
        left -= step;
    }
    return !s_stock_stop;
}


/* ════════════════════════════════════════════════════
   后台查询任务(取消标志模式,避免 vTaskDelete 泄漏)
   ════════════════════════════════════════════════════ */
static void _query_task_fn(void *arg) {
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    uint32_t seq = s_query_seq;
    char code[8];
    strncpy(code, s_query_code, sizeof(code) - 1);
    code[sizeof(code) - 1] = '\0';

    ESP_LOGI(TAG, "🔍 查询股票: %s", code);

    /* 第一步: 通过 hslt/list 查名称 */
    char name_buf[32] = {0};
    esp_err_t ret = stock_api_get_name_by_code(code, name_buf, sizeof(name_buf));

    if (s_query_cancel) goto done;

    if (ret == ESP_OK && strlen(name_buf) > 0) {
        snprintf(s_query_name, sizeof(s_query_name), "%s", name_buf);
    } else {
        /* 可能是指数,尝试直接获取实时行情 */
        stock_info_t tmp = {0};
        ret = stock_api_get_realtime(code, &tmp);
        if (s_query_cancel) goto done;

        if (ret == ESP_OK && tmp.current_price > 0.001f) {
            snprintf(s_query_name, sizeof(s_query_name), "%s",
                     strlen(tmp.name) > 0 ? tmp.name : code);
        } else {
            /* 未找到 */
            s_query_result_ok = false;
            snprintf(s_query_result_text, sizeof(s_query_result_text),
                     "未找到该股票");
            app_page_runtime_lvgl_async_call(_query_result_async,
                                             (void *)(uintptr_t)seq);
            goto done;
        }
    }

    if (s_query_cancel) goto done;

    /* 显示查询结果 */
    s_query_result_ok = true;
    snprintf(s_query_result_text, sizeof(s_query_result_text), "%s",
             s_query_name);
    app_page_runtime_lvgl_async_call(_query_result_async,
                                     (void *)(uintptr_t)seq);

done:
    if (s_query_task == self) {
        s_query_task = NULL;
    }
    _queue_stock_release_if_idle();
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(NULL);
}

/* ════════════════════════════════════════════════════
   后台数据刷新任务
   ════════════════════════════════════════════════════ */
static void _data_task_fn(void *arg) {
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "📡 股票实时任务启动");

    if (!_stock_task_delay_ms(1000)) goto done;
    while (!s_stock_stop && !wifi_scanner_is_connected()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (s_stock_stop) goto done;

    ESP_LOGI(TAG, "✅ WiFi 已连接, 开始拉取股票数据");
    if (s_timeline_task) xTaskNotifyGive(s_timeline_task);

    while (!s_stock_stop) {
        if (s_count == 0) {
            _stock_task_delay_ms(RT_MS);
            continue;
        }

        char csv[128] = {0};
        bool has_stock = false;
        for (int i = 0; i < s_count; i++) {
            if (_is_index_code(s_codes[i])) continue;
            if (has_stock) strcat(csv, ",");
            strcat(csv, s_codes[i]);
            has_stock = true;
        }

        stock_info_t batch[MAX_STOCKS] = {0};
        if (has_stock) {
            int got = stock_api_get_realtime_batch(csv, batch, s_codes, s_count);
            if (s_stock_stop) break;
            if (got > 0) {
                for (int i = 0; i < s_count; i++) {
                    if (_is_index_code(s_codes[i])) continue;
                    if (strlen(batch[i].name) > 0) {
                        memcpy(&s_rt[i], &batch[i], sizeof(stock_info_t));
                    } else {
                        char saved_name[32];
                        snprintf(saved_name, sizeof(saved_name), "%s", s_rt[i].name);
                        memcpy(&s_rt[i], &batch[i], sizeof(stock_info_t));
                        if (strlen(s_rt[i].name) == 0) {
                            snprintf(s_rt[i].name, sizeof(s_rt[0].name), "%s", saved_name);
                        }
                    }
                }
            }
        }

        for (int i = 0; i < s_count && !s_stock_stop; i++) {
            if (!_is_index_code(s_codes[i])) continue;
            stock_info_t idx_rt = {0};
            esp_err_t ret = stock_api_get_index_realtime(s_codes[i], &idx_rt);
            if (s_stock_stop) break;
            if (ret == ESP_OK && idx_rt.current_price > 0.001f) {
                char saved_name[32];
                snprintf(saved_name, sizeof(saved_name), "%s", s_rt[i].name);
                memcpy(&s_rt[i], &idx_rt, sizeof(stock_info_t));
                if (strlen(s_rt[i].name) == 0) {
                    snprintf(s_rt[i].name, sizeof(s_rt[0].name), "%s", saved_name);
                }
            }
        }

        if (s_stock_visible && !s_stock_stop) {
            if (app_page_runtime_lvgl_lock(60)) {
                _update_list();
                _update_header();
                _update_info_bar();
                app_page_runtime_lvgl_unlock();
            }
        }

        if (!s_stock_stop && s_timeline_task) xTaskNotifyGive(s_timeline_task);

        if (!s_stock_stop && s_sel < s_count && !s_dkline_loaded) {
            int snap_sel = s_sel;
            char snap_code[20];
            strncpy(snap_code, s_codes[snap_sel], sizeof(snap_code) - 1);
            snap_code[sizeof(snap_code) - 1] = '\0';

            ESP_LOGI(TAG, "📊 开始拉取日K: %s", snap_code);

            stock_kline_point_t *cached = heap_caps_malloc(
                DKLINE_BARS * sizeof(stock_kline_point_t),
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            stock_kline_point_t *fresh = heap_caps_malloc(
                60 * sizeof(stock_kline_point_t),
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

            if (!cached || !fresh) {
                ESP_LOGE(TAG, "❌ K线临时缓冲区分配失败");
                if (cached) free(cached);
                if (fresh) free(fresh);
            } else {
                int cached_cnt = 0;

                if (s_dkline_count == 0) {
                    cached_cnt = kline_cache_load(snap_code, cached, DKLINE_BARS);
                    if (cached_cnt > 0) {
                        memcpy(s_dkline, cached, cached_cnt * sizeof(stock_kline_point_t));
                        s_dkline_count = cached_cnt;
                        if (s_stock_visible && !s_stock_stop) {
                            if (app_page_runtime_lvgl_lock(60)) {
                                _redraw_current_chart();
                                app_page_runtime_lvgl_unlock();
                            }
                        }
                    }
                } else {
                    cached_cnt = s_dkline_count;
                    memcpy(cached, s_dkline, cached_cnt * sizeof(stock_kline_point_t));
                }

                int fresh_cnt = stock_api_get_kline(snap_code, fresh, 60);
                if (s_stock_stop) {
                    free(cached);
                    free(fresh);
                    break;
                }

                if (s_sel != snap_sel) {
                    ESP_LOGW(TAG, "⚠️ 日K拉取期间股票已切换，丢弃 %s 数据", snap_code);
                    free(cached);
                    free(fresh);
                    goto skip_dkline;
                }

                if (fresh_cnt > 0) {
                    s_dkline_count = kline_cache_merge(cached, cached_cnt,
                                                       fresh, fresh_cnt,
                                                       s_dkline, DKLINE_BARS);
                    s_dkline_loaded = true;
                    kline_cache_save(snap_code, s_dkline, s_dkline_count);
                    ESP_LOGI(TAG, "✅ 日K合并完成: %s, %d 根", snap_code, s_dkline_count);

                    if (s_stock_visible && !s_stock_stop) {
                        if (app_page_runtime_lvgl_lock(60)) {
                            if (s_chart_mode == CHART_MODE_DAILY_K) {
                                _redraw_current_chart();
                            }
                            _update_info_bar();
                            app_page_runtime_lvgl_unlock();
                        }
                    }
                } else {
                    ESP_LOGW(TAG, "⚠️ 日K拉取失败: %s, 下轮重试", snap_code);
                    if (s_dkline_count > 0) {
                        s_dkline_loaded = true;
                    }
                }

                free(cached);
                free(fresh);
            }
            skip_dkline: ;
        }

        _stock_task_delay_ms(RT_MS);
    }

done:
    if (s_data_task == self) {
        s_data_task = NULL;
    }
    _queue_stock_release_if_idle();
    ESP_LOGI(TAG, "✅ 股票实时任务已停止");
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(NULL);
}

/* ════════════════════════════════════════════════════
   分时数据独立任务(低优先级, 页面退出后不抢占游戏刷新)
   ════════════════════════════════════════════════════ */
static void _timeline_task_fn(void *arg) {
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "📊 分时数据任务启动");

    /* 等待 WiFi */
    while (!s_stock_stop && !wifi_scanner_is_connected()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (s_stock_stop) goto done;

    while (!s_stock_stop) {
        /* 等待唤醒: 来自 _set_selected(切换) 或 _data_task(定时) */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RT_MS));
        if (s_stock_stop) break;

        if (s_sel >= s_count || s_count == 0) continue;

        int snap_sel = s_sel;
        float pre = s_rt[snap_sel].pre_close;
        int64_t t0 = esp_timer_get_time();

        int cnt = stock_api_get_timeline(s_codes[snap_sel], pre,
                                          s_timeline, KLINE_BARS);

        int64_t t1 = esp_timer_get_time();
        if (s_stock_stop) break;

        /* 拉取期间用户可能已切换, 丢弃过期数据 */
        if (s_sel != snap_sel) {
            ESP_LOGW(TAG, "⚠️ 分时拉取期间股票已切换, 丢弃");
            continue;
        }

        s_timeline_count = cnt;
        s_kline_dirty = false;

        if (s_stock_visible && !s_stock_stop) {
            if (app_page_runtime_lvgl_lock(60)) {
                if (s_chart_mode == CHART_MODE_TIMELINE) {
                    _redraw_current_chart();
                }
                _update_info_bar();
                app_page_runtime_lvgl_unlock();
            }
        }

        ESP_LOGI(TAG, "📊 分时刷新: %s, %d 点, %lldms",
                 s_codes[snap_sel], cnt, (t1 - t0) / 1000);
    }

done:
    if (s_timeline_task == self) {
        s_timeline_task = NULL;
    }
    _queue_stock_release_if_idle();
    ESP_LOGI(TAG, "✅ 股票分时任务已停止");
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(NULL);
}
