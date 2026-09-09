// -*- coding: utf-8 -*-
// 🖥️ 6.2 寸桌搭板级显示层。
//
// 与范例工程 esp32p4_6.2in_axs15260d 的区别：范例把 DSI 建总线、面板初始化和
// 触摸挂载全写死在本文件里；本工程已有面板描述表（lcd_panel.h 的
// lcd_panel_desc_t），换屏只改 lcd_panel_select.h。所以这里只做三件事：
//   1. 板级引脚与背光（范例只有 GPIO 开关，桌搭需要 PWM 调光和开机延后点亮）；
//   2. 调用 LCD_PANEL_ACTIVE 完成面板上电、LVGL 接入和触摸挂载；
//   3. 保留应用侧要用的直刷锁与直刷帧率统计（USB 副屏绕过 LVGL 直接刷面板）。

#include "board_display.h"

#include <stdint.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/axi_icm_ll.h"
#include "lvgl.h"

#include "lcd_panel.h"
#include "lcd_panel_select.h"

static const char *TAG = "board_display";

// ============================================================================
// 🔌 屏幕 + 触摸引脚（依据 AIbox 原理图，与工程 main.c 原有定义一致）
// ============================================================================
#define PIN_LCD_RST GPIO_NUM_26   // LCD 与触摸共用复位
#define PIN_LCD_BL  GPIO_NUM_30   // LCD 背光（高=亮）
#define PIN_TP_SDA  GPIO_NUM_28   // 触摸 I2C SDA
#define PIN_TP_SCL  GPIO_NUM_29   // 触摸 I2C SCL
#define PIN_TP_INT  GPIO_NUM_27   // 触摸中断
#define PIN_TP_RST  PIN_LCD_RST   // 触摸复位与 LCD 共用 GPIO26

// ============================================================================
// 💡 背光 PWM
// ============================================================================
#define BL_LEDC_TIMER    LEDC_TIMER_0
#define BL_LEDC_MODE     LEDC_LOW_SPEED_MODE
#define BL_LEDC_CHANNEL  LEDC_CHANNEL_0
#define BL_LEDC_DUTY_RES LEDC_TIMER_13_BIT
#define BL_LEDC_FREQ     5000
#define BL_LEDC_DUTY_MAX 8191

static esp_lcd_panel_handle_t s_panel = NULL;       // 控制面板（vendor 包装，draw_bitmap 会转发到 DPI）
static esp_lcd_panel_handle_t s_dpi_panel = NULL;   // 绘制面板（DPI）
static esp_lcd_panel_io_handle_t s_panel_io = NULL;
static lv_display_t *s_disp = NULL;
static SemaphoreHandle_t s_panel_draw_lock = NULL;
static bool s_backlight_inited = false;

// ============================================================================
// 📊 直刷性能统计（USB 副屏等绕过 LVGL 的直刷路径）
// ============================================================================
typedef struct {
  uint32_t count;
  uint64_t pixels;
  uint64_t bytes;
  uint64_t total_us;
  uint32_t max_us;
  int64_t interval_start_us;
} display_perf_stats_t;

static const char *s_perf_page_name = "boot";
static display_perf_stats_t s_direct_frame_perf = {0};

// ============================================================================
// ⏱️ 单帧渲染耗时打点（调优用，稳定后置 0 关掉）
//    打印每次实际重绘的耗时和失效面积，用来判断"整屏刷 vs 局部刷"的差距，
//    以及图标缩放这类逐帧软件变换到底吃掉多少时间。
// ============================================================================
#ifndef BOARD_DISPLAY_PERF_LOG
#define BOARD_DISPLAY_PERF_LOG 1
#endif

#if BOARD_DISPLAY_PERF_LOG
static int64_t s_render_start_us = 0;
static uint32_t s_inval_px = 0;
static uint32_t s_inval_cnt = 0;

static void on_invalidate_area(lv_event_t *e) {
  const lv_area_t *a = lv_event_get_param(e);
  if (!a) {
    return;
  }
  s_inval_px += (uint32_t)lv_area_get_width(a) * (uint32_t)lv_area_get_height(a);
  s_inval_cnt++;
}

static void on_render_start(lv_event_t *e) {
  LV_UNUSED(e);
  s_render_start_us = esp_timer_get_time();
}

static void on_render_ready(lv_event_t *e) {
  LV_UNUSED(e);
  if (s_render_start_us == 0) {
    return;
  }
  const int64_t cost_us = esp_timer_get_time() - s_render_start_us;
  s_render_start_us = 0;
  ESP_LOGI(TAG, "⏱️ 渲染[%s]: %lld.%02llu ms | 失效 %lu px (%lu 块, 整屏的 %lu%%)",
           s_perf_page_name, (long long)(cost_us / 1000),
           (unsigned long long)((cost_us % 1000) / 10), (unsigned long)s_inval_px,
           (unsigned long)s_inval_cnt,
           (unsigned long)(s_inval_px * 100ULL /
                           (LCD_PANEL_ACTIVE.h_res * LCD_PANEL_ACTIVE.v_res)));
  s_inval_px = 0;
  s_inval_cnt = 0;
}
#endif

void board_display_perf_set_page(const char *page_name) {
  s_perf_page_name = (page_name && page_name[0]) ? page_name : "unknown";
}

static void display_perf_maybe_report(display_perf_stats_t *stats,
                                      const char *kind, const char *source,
                                      int64_t now_us) {
  if (!stats || stats->count == 0) {
    return;
  }

  if (stats->interval_start_us == 0) {
    stats->interval_start_us = now_us;
    return;
  }

  const int64_t elapsed_us = now_us - stats->interval_start_us;
  if (elapsed_us < 2000000) {
    return;
  }

  const uint32_t fps_x10 =
      (uint32_t)((stats->count * 10000000ULL) / (uint64_t)elapsed_us);
  const uint32_t avg_total_x10 =
      (uint32_t)((stats->total_us * 10ULL) / stats->count);

  ESP_LOGI(TAG,
           "📊 显示性能[%s/%s/%s]: fps=%u.%u count=%u pixels=%llu bytes=%llu "
           "avg=%u.%ums max=%ums",
           s_perf_page_name, kind ? kind : "-", source ? source : "-",
           fps_x10 / 10, fps_x10 % 10, (unsigned)stats->count,
           (unsigned long long)stats->pixels, (unsigned long long)stats->bytes,
           avg_total_x10 / 10000, (avg_total_x10 / 1000) % 10,
           (unsigned)(stats->max_us / 1000));

  stats->count = 0;
  stats->pixels = 0;
  stats->bytes = 0;
  stats->total_us = 0;
  stats->max_us = 0;
  stats->interval_start_us = now_us;
}

void board_display_perf_record_direct_frame(const char *source, uint32_t pixels,
                                            uint32_t bytes, int64_t total_us) {
  display_perf_stats_t *stats = &s_direct_frame_perf;
  stats->count++;
  stats->pixels += pixels;
  stats->bytes += bytes;
  stats->total_us += (uint64_t)total_us;
  if (total_us > (int64_t)stats->max_us) {
    stats->max_us = (uint32_t)total_us;
  }
  display_perf_maybe_report(stats, "direct_frame", source, esp_timer_get_time());
}

bool board_display_panel_lock(uint32_t timeout_ms) {
  if (!s_panel_draw_lock) {
    return true;
  }
  TickType_t ticks;
  if (timeout_ms == UINT32_MAX ||
      timeout_ms > (UINT32_MAX / configTICK_RATE_HZ)) {
    ticks = portMAX_DELAY;
  } else {
    ticks = pdMS_TO_TICKS(timeout_ms);
  }
  return xSemaphoreTakeRecursive(s_panel_draw_lock, ticks) == pdTRUE;
}

void board_display_panel_unlock(void) {
  if (s_panel_draw_lock) {
    xSemaphoreGiveRecursive(s_panel_draw_lock);
  }
}

// ============================================================================
// 💡 背光
// ============================================================================

// ⚠️ 面板描述表的 lcd_init 在初始化结束时会把背光脚拉高（多屏 demo 需要这样），
//    桌搭要求首帧渲染完成后再点亮。这里在 lcd_init 之后立刻用 LEDC 接管该脚并
//    把占空比设为 0，把亮屏推迟到 main.c 调用 board_display_backlight_set()。
//    此时 DPI 帧缓冲由 esp_lcd 用 calloc 分配（全 0＝黑），不会闪白屏。
static esp_err_t backlight_init(void) {
  ledc_timer_config_t timer = {
      .speed_mode = BL_LEDC_MODE,
      .timer_num = BL_LEDC_TIMER,
      .duty_resolution = BL_LEDC_DUTY_RES,
      .freq_hz = BL_LEDC_FREQ,
      .clk_cfg = LEDC_AUTO_CLK,
  };
  ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "❌ 背光 LEDC 定时器配置失败");

  ledc_channel_config_t channel = {
      .speed_mode = BL_LEDC_MODE,
      .channel = BL_LEDC_CHANNEL,
      .timer_sel = BL_LEDC_TIMER,
      .gpio_num = PIN_LCD_BL,
      .duty = 0,
  };
  ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "❌ 背光 LEDC 通道配置失败");

  s_backlight_inited = true;
  ESP_LOGI(TAG, "💡 背光 PWM 已接管 GPIO%d（当前 0%%）", PIN_LCD_BL);
  return ESP_OK;
}

esp_err_t board_display_backlight_set(uint8_t percent) {
  if (!s_backlight_inited) {
    return ESP_ERR_INVALID_STATE;
  }
  if (percent > 100) {
    percent = 100;
  }
  const uint32_t duty = (BL_LEDC_DUTY_MAX * percent) / 100;
  ESP_RETURN_ON_ERROR(ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, duty), TAG,
                      "❌ 背光占空比设置失败");
  ESP_RETURN_ON_ERROR(ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL), TAG,
                      "❌ 背光占空比生效失败");
  ESP_LOGI(TAG, "💡 背光: %d%%", percent);
  return ESP_OK;
}

// ============================================================================
// 🖥️ 显示初始化
// ============================================================================

// 📡 DSI 持续从 PSRAM 读取帧缓冲，RGB888 输出时必须优先保证读带宽
static void display_bus_qos_init(void) {
  axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 15, 15);
  axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 15, 15);
  ESP_LOGI(TAG, "📡 DSI DW-GDMA AXI QoS 已提升");
}

static esp_err_t lvgl_init(const lcd_panel_desc_t *pd) {
  // ⚠️ 不要在这里调 lv_init()：esp_lvgl_port 会在它自己的 LVGL 任务里调用。
  lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
  port_cfg.task_priority = 5;
  port_cfg.task_stack = pd->task_stack;
  port_cfg.task_max_sleep_ms = 15;
  ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "❌ lvgl_port_init 失败");

  const lvgl_port_display_cfg_t disp_cfg = {
      .io_handle = s_panel_io,
      .panel_handle = s_dpi_panel,
      .control_handle = s_panel,
      .buffer_size = pd->buffer_px,
      .double_buffer = pd->double_buffer,
      .hres = pd->h_res,
      .vres = pd->v_res,
      .monochrome = false,
      .color_format = pd->color_format,
      .rotation = {.swap_xy = false, .mirror_x = false, .mirror_y = false},
      .flags =
          {
              .buff_dma = pd->buff_dma,
              .buff_spiram = pd->buff_spiram,
              .sw_rotate = pd->sw_rotate,
              .direct_mode = pd->direct_mode,
          },
  };
  const lvgl_port_display_dsi_cfg_t dsi_cfg = {
      .flags = {.avoid_tearing = pd->avoid_tearing},
  };
  s_disp = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
  ESP_RETURN_ON_FALSE(s_disp, ESP_FAIL, TAG, "❌ lvgl_port_add_disp_dsi 失败");

  // ⚠️ 所有 LVGL API 必须在 lvgl_port 锁内调用，否则与渲染任务竞态
  if (lvgl_port_lock(0)) {
    lv_display_set_rotation(s_disp, pd->init_rotation);
    lvgl_port_unlock();
  }

#if BOARD_DISPLAY_PERF_LOG
  lv_display_add_event_cb(s_disp, on_invalidate_area, LV_EVENT_INVALIDATE_AREA, NULL);
  lv_display_add_event_cb(s_disp, on_render_start, LV_EVENT_RENDER_START, NULL);
  lv_display_add_event_cb(s_disp, on_render_ready, LV_EVENT_RENDER_READY, NULL);
  ESP_LOGI(TAG, "⏱️ 单帧渲染打点已启用（BOARD_DISPLAY_PERF_LOG=1）");
#endif

  ESP_LOGI(TAG, "🖥️ LVGL 逻辑分辨率 %lux%lu（旋转 %d°）",
           (unsigned long)lv_display_get_horizontal_resolution(s_disp),
           (unsigned long)lv_display_get_vertical_resolution(s_disp),
           pd->init_rotation * 90);
  return ESP_OK;
}

esp_lcd_panel_handle_t board_display_get_panel(void) { return s_panel; }

lv_display_t *board_display_get_lvgl_display(void) { return s_disp; }

esp_err_t board_display_init(void) {
  const lcd_panel_desc_t *pd = &LCD_PANEL_ACTIVE;

  if (!s_panel_draw_lock) {
    s_panel_draw_lock = xSemaphoreCreateRecursiveMutex();
    ESP_RETURN_ON_FALSE(s_panel_draw_lock, ESP_ERR_NO_MEM, TAG,
                        "❌ LCD 面板直刷锁创建失败");
  }

  ESP_LOGI(TAG, "🚀 板级显示初始化：%s（%lux%lu）", pd->name,
           (unsigned long)pd->h_res, (unsigned long)pd->v_res);
  display_bus_qos_init();

  const lcd_touch_pins_t tp_pins = {
      .sda = PIN_TP_SDA,
      .scl = PIN_TP_SCL,
      .irq = PIN_TP_INT,
      .rst = PIN_TP_RST,
  };

  // 1. 面板上电 + 初始化；共用复位脚会同时复位 LCD 与触摸控制器
  ESP_RETURN_ON_ERROR(pd->lcd_init(PIN_LCD_RST, PIN_LCD_BL, &tp_pins,
                                   &s_dpi_panel, &s_panel, &s_panel_io),
                      TAG, "❌ 面板初始化失败");
  if (!s_panel) {
    s_panel = s_dpi_panel;
  }

  // 2. 立刻用 PWM 接管背光并熄灭，等首帧渲染完成后再由 main.c 点亮
  ESP_RETURN_ON_ERROR(backlight_init(), TAG, "❌ 背光初始化失败");

  // 3. LVGL 接入
  ESP_RETURN_ON_ERROR(lvgl_init(pd), TAG, "❌ LVGL 初始化失败");

  // 4. 触摸（非致命：失败只是没有触摸，显示照常）
  if (pd->touch_prepare) {
    const esp_err_t ret = pd->touch_prepare(&tp_pins, pd->h_res, pd->v_res);
    if (ret != ESP_OK) {
      ESP_LOGW(TAG, "⚠️ 触摸预初始化失败：%s", esp_err_to_name(ret));
    }
  }
  if (pd->touch_attach) {
    pd->touch_attach(s_disp, &tp_pins, pd->h_res, pd->v_res);
  } else {
    ESP_LOGW(TAG, "⚠️ 当前面板无触摸实现");
  }

  ESP_LOGI(TAG, "✅ 板级显示初始化完成");
  return ESP_OK;
}
