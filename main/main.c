/**
 * @file main.c
 * @brief ESP32-P4 + AXS15260D 的 Codex Pet USB 终端
 * @note 物理分辨率: 452x1280, 2 Lane MIPI DSI, RGB888 24位色
 * @note Sila P4+C5 板固定使用横屏 1280x452
 * @note AXS15260 触摸与 AXP2101 共用 I2C1
 *
 * SPDX-FileCopyrightText: 2025
 * SPDX-License-Identifier: Apache-2.0
 */

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

// 🖥️ LCD 和触摸屏驱动
#include "esp_lcd_axs15260.h"
#include "esp_lcd_touch_axs15260.h"
#include "axs15260_lcd.h"
#include "boards/sila-p4c5/config.h"
#include "boards/sila-p4c5/pmu_axp2101.h"

// 🖥️ LVGL
#include "esp_lvgl_port.h"
#include "lvgl.h"

// 🧩 Codex 宠物
#include "codex_feed.h"
#include "codex_link.h"
#include "codex_bubble.h"
#include "codex_pet.h"
#include "codex_quota_bar.h"
#include "codex_pet_font.h"
#include "codex_sound.h"

static const char *TAG = "CodexPet";

// ============================================================================
// 🔧 硬件配置
// ============================================================================

#define TOUCH_I2C_PORT I2C_NUM_1
/* LVGL 点击回调 (强度/闪电/logo) 在这个任务里同步执行, 会经过 snprintf 与
 * ESP_LOGI 的 newlib 格式化路径 (各约 1.2~1.5 KB), 4 KB 余量不足。 */
#define TOUCH_TASK_STACK_SIZE 6144
#define TOUCH_TASK_PRIORITY 5
#define LVGL_TASK_STACK_SIZE (16 * 1024)

// ============================================================================
// ⚙️ 显示方向配置
// ============================================================================
#define DEFAULT_ORIENTATION 1

// ============================================================================
// 🧱 全局变量
// ============================================================================

static esp_lcd_panel_handle_t s_panel = NULL;
static esp_lcd_panel_handle_t s_dpi_panel = NULL;
static esp_lcd_panel_io_handle_t s_mipi_io = NULL;
static i2c_master_bus_handle_t s_touch_pmu_i2c_bus = NULL;
static axs15260_touch_handle_t s_touch = NULL;
static TaskHandle_t s_touch_task = NULL;
static lv_indev_t *s_indev = NULL;
static lv_display_t *s_disp = NULL;
static bool s_is_landscape = (DEFAULT_ORIENTATION == 1);
static lv_obj_t *s_pet = NULL;
static lv_obj_t *s_feed = NULL;
static lv_obj_t *s_bubble = NULL;
static lv_obj_t *s_sound_button = NULL;
static lv_obj_t *s_sound_icon = NULL;
static lv_obj_t *s_token_total = NULL;
static lv_obj_t *s_weekly_quota_bar = NULL;
static lv_obj_t *s_weekly_quota_label = NULL;
static lv_obj_t *s_weekly_reset_label = NULL;
static lv_obj_t *s_quota_card = NULL;
static lv_obj_t *s_weekly_quota_row = NULL;
static lv_obj_t *s_five_quota_cell = NULL;
static lv_obj_t *s_five_caption_label = NULL;
static lv_obj_t *s_five_quota_bar = NULL;
static lv_obj_t *s_five_quota_label = NULL;
static lv_obj_t *s_five_reset_label = NULL;
static lv_obj_t *s_plan_label = NULL;
static lv_obj_t *s_session_model_label = NULL;
static lv_obj_t *s_session_effort_label = NULL;
static lv_obj_t *s_fast_icon = NULL;
static lv_obj_t *s_logo_icon = NULL;
static codex_link_ui_t s_link_ui = {0};

/* 额度卡两档布局。左栏 420 像素高要装下标题 48 + 宠物 208 + 额度卡:
 * 单窗口时行距宽松; 双窗口三行时收紧行距并把宠物/气泡上提, 避免重叠。 */
#define QUOTA_ROW_H_ROOMY 40
#define QUOTA_ROW_H_COMPACT 34

static void apply_quota_layout(bool dual) {
  int32_t pad = dual ? 10 : 12;
  int32_t row_gap = dual ? 8 : 10;
  int32_t row_h = dual ? QUOTA_ROW_H_COMPACT : QUOTA_ROW_H_ROOMY;
  if (s_quota_card) {
    lv_obj_set_style_pad_all(s_quota_card, pad, 0);
    lv_obj_set_style_pad_row(s_quota_card, row_gap, 0);
  }
  if (s_weekly_quota_row) lv_obj_set_height(s_weekly_quota_row, row_h);
  if (s_five_quota_cell) lv_obj_set_height(s_five_quota_cell, row_h);
  if (s_is_landscape) {
    if (s_pet) lv_obj_align(s_pet, LV_ALIGN_CENTER, 0, dual ? -34 : -16);
    if (s_bubble) lv_obj_align(s_bubble, LV_ALIGN_CENTER, 70, dual ? -144 : -126);
  }
}

static void sync_codex_link_ui(void) {
  s_link_ui = (codex_link_ui_t){
      .pet = s_pet,
      .feed = s_feed,
      .bubble = s_bubble,
      .token_total_label = s_token_total,
      .weekly_quota_bar = s_weekly_quota_bar,
      .weekly_quota_label = s_weekly_quota_label,
      .weekly_reset_label = s_weekly_reset_label,
      .five_quota_cell = s_five_quota_cell,
      .five_caption_label = s_five_caption_label,
      .five_quota_bar = s_five_quota_bar,
      .five_quota_label = s_five_quota_label,
      .five_reset_label = s_five_reset_label,
      .plan_label = s_plan_label,
      .session_model_label = s_session_model_label,
      .session_effort_label = s_session_effort_label,
      .fast_icon = s_fast_icon,
      .logo_icon = s_logo_icon,
      .set_dual_quota = apply_quota_layout,
  };
  codex_link_update_ui(&s_link_ui);
}

static void refresh_sound_button(void) {
  if (!s_sound_button || !s_sound_icon) return;
  bool enabled = codex_sound_is_enabled();
  lv_obj_set_style_bg_color(s_sound_button,
                            lv_color_hex(enabled ? 0xFFFFFF : 0xE2E8F0), 0);
  lv_obj_set_style_border_color(s_sound_button,
                                lv_color_hex(enabled ? 0x93C5FD : 0xCBD5E1), 0);
  lv_image_set_src(s_sound_icon,
                   enabled ? &codex_sound_icon_on_28 : &codex_sound_icon_off_28);
}

static void effort_label_event_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  codex_link_cycle_effort();
}

static void fast_label_event_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  codex_link_toggle_fast();
}

static void logo_event_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  codex_link_toggle_dictation();
}

static void sound_button_event_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  bool enabled = codex_sound_toggle_enabled();
  refresh_sound_button();
  if (enabled) {
    codex_sound_play(CODEX_SOUND_CONNECT);
  }
}

// ============================================================================
// ⚡ 板级电源与共享 I2C
// ============================================================================

static i2c_master_bus_handle_t create_touch_pmu_i2c_bus(void) {
  const i2c_master_bus_config_t i2c_cfg = {
      .i2c_port = TOUCH_I2C_PORT,
      .sda_io_num = TOUCH_I2C_SDA_PIN,
      .scl_io_num = TOUCH_I2C_SCL_PIN,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = true,
  };

  i2c_master_bus_handle_t bus = NULL;
  esp_err_t ret = i2c_new_master_bus(&i2c_cfg, &bus);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "❌ 创建触摸与电源共享 I2C%d 失败：%s",
             TOUCH_I2C_PORT, esp_err_to_name(ret));
    return NULL;
  }

  ESP_LOGI(TAG, "✅ 触摸与 AXP2101 共享 I2C%d 已就绪：SDA=%d SCL=%d",
           TOUCH_I2C_PORT, TOUCH_I2C_SDA_PIN, TOUCH_I2C_SCL_PIN);
  return bus;
}

// ============================================================================
// 🖱️ 触摸屏
// ============================================================================

// LVGL 回调只读取缓存，I2C 访问全部收敛到 INT 唤醒的独立任务。
static int16_t s_last_x = 0;
static int16_t s_last_y = 0;
static lv_indev_state_t s_touch_state = LV_INDEV_STATE_RELEASED;

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
  (void)indev;
  data->point.x = s_last_x;
  data->point.y = s_last_y;
  data->state = s_touch_state;
}

static void IRAM_ATTR touch_interrupt_cb(axs15260_touch_handle_t handle,
                                         void *user_data) {
  (void)handle;
  (void)user_data;
  if (s_touch_task != NULL) {
    BaseType_t task_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_touch_task, &task_woken);
    portYIELD_FROM_ISR(task_woken);
  }
}

static void touch_task(void *arg) {
  (void)arg;
  int64_t error_since_us = 0;
  ESP_LOGI(TAG, "✅ 触摸 INT 任务已启动");

  while (true) {
    uint32_t notified = ulTaskNotifyTake(pdTRUE, error_since_us ? pdMS_TO_TICKS(50) : portMAX_DELAY);
    if (error_since_us && esp_timer_get_time() - error_since_us >= 200000) {
      if (s_touch_state == LV_INDEV_STATE_PRESSED && lvgl_port_lock(0)) {
        s_touch_state = LV_INDEV_STATE_RELEASED;
        if (s_indev) lv_indev_read(s_indev);
        lvgl_port_unlock();
        ESP_LOGW(TAG, "触摸读取异常持续 200ms，已恢复松开状态");
      }
      error_since_us = 0;
    }
    if (!notified) continue;
    do {
      axs15260_touch_data_t touch = {0};
      esp_err_t ret = axs15260_touch_read(s_touch, &touch);
      if (ret != ESP_OK && ret != ESP_ERR_NOT_FOUND) {
        if (!error_since_us) error_since_us = esp_timer_get_time();
        continue;
      }
      if (ret == ESP_ERR_NOT_FOUND || touch.point_num == 0) continue;
      error_since_us = 0;

      const axs15260_touch_point_t *point = &touch.points[0];
      if (s_indev != NULL && lvgl_port_lock(0)) {
        s_last_x = point->x;
        s_last_y = point->y;
        s_touch_state = point->event == AXS15260_TOUCH_EVT_UP
                            ? LV_INDEV_STATE_RELEASED : LV_INDEV_STATE_PRESSED;
        lv_indev_read(s_indev);
        lvgl_port_unlock();
      }
    } while (ulTaskNotifyTake(pdTRUE, 0) > 0);
  }
}

static esp_err_t touch_init(void) {
  ESP_RETURN_ON_FALSE(s_touch_pmu_i2c_bus != NULL, ESP_ERR_INVALID_STATE, TAG,
                      "❌ 触摸初始化失败：共享 I2C 总线未创建");
  ESP_LOGI(TAG, "🖱️ 初始化 AXS15260D 触摸...");

  axs15260_touch_config_t cfg = {
      .i2c_bus = s_touch_pmu_i2c_bus,
      .rst_gpio = GPIO_NUM_NC,
      .int_gpio = TOUCH_INT_GPIO,
      .i2c_freq_hz = AXS15260_TOUCH_I2C_FREQ_HZ,
  };

  esp_err_t ret = axs15260_touch_new(&cfg, &s_touch);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "❌ AXS15260D 触摸初始化失败：%s", esp_err_to_name(ret));
    return ret;
  }

  uint16_t ver = 0;
  if (axs15260_touch_get_version(s_touch, &ver) == ESP_OK) {
    ESP_LOGI(TAG, "✅ AXS15260D 触摸固件版本：0x%04X", ver);
  }

  BaseType_t task_ret = xTaskCreatePinnedToCore(
      touch_task, "codex_touch", TOUCH_TASK_STACK_SIZE, NULL,
      TOUCH_TASK_PRIORITY, &s_touch_task, 1);
  if (task_ret != pdPASS) {
    ESP_LOGE(TAG, "❌ 创建触摸 INT 任务失败：内存不足");
    axs15260_touch_del(s_touch);
    s_touch = NULL;
    return ESP_ERR_NO_MEM;
  }

  return ESP_OK;
}

static esp_err_t touch_register_lvgl(void) {
  s_indev = lv_indev_create();
  if (!s_indev) {
    ESP_LOGE(TAG, "❌ 创建输入设备失败");
    return ESP_FAIL;
  }
  lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(s_indev, s_disp);
  lv_indev_set_read_cb(s_indev, touch_read_cb);
  lv_indev_set_mode(s_indev, LV_INDEV_MODE_EVENT);

  esp_err_t ret = axs15260_touch_register_cb(s_touch, touch_interrupt_cb, NULL);
  if (ret != ESP_OK) {
    lv_indev_delete(s_indev);
    s_indev = NULL;
    ESP_LOGE(TAG, "❌ 注册触摸 INT 回调失败：%s", esp_err_to_name(ret));
    return ret;
  }

  ESP_LOGI(TAG, "✅ 触摸已按 INT 事件模式注册到 LVGL");
  return ESP_OK;
}

// ============================================================================
// 🧩 Codex 宠物场景
// ============================================================================

/* codex_link 兼容入口: 当前开机不再注入演示消息, 只接收电脑端真实事件. */
void codex_demo_stop(void) {
}

/* ---- 两栏场景 ---- */

/* 额度卡顶行: 当前会话的模型 / 推理强度 / 输出速度, 由 session_status 事件刷新. */
static void build_session_status_row(lv_obj_t *card) {
  /* flex 行: 模型名按内容宽, 强度标签撑满中间并居中, 闪电固定在右——
   * 这样强度永远在模型名和闪电的正中间, 不随模型名长短漂移。 */
  lv_obj_t *row = lv_obj_create(card);
  lv_obj_set_size(row, LV_PCT(100), 32);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(row, 0, 0);
  lv_obj_set_style_pad_all(row, 0, 0);
  lv_obj_set_style_pad_column(row, 12, 0);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  s_session_model_label = lv_label_create(row);
  lv_label_set_text(s_session_model_label, "--");
  lv_obj_set_width(s_session_model_label, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(s_session_model_label, 170, 0);
  lv_label_set_long_mode(s_session_model_label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(s_session_model_label, lv_color_hex(0x111827), 0);

  /* 透明容器撑满模型名与闪电之间, 强度标签在其中居中 —— 闪电因此贴右边。 */
  lv_obj_t *mid = lv_obj_create(row);
  lv_obj_set_flex_grow(mid, 1);
  lv_obj_set_height(mid, 32);
  lv_obj_set_style_bg_opa(mid, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(mid, 0, 0);
  lv_obj_set_style_pad_all(mid, 0, 0);
  lv_obj_clear_flag(mid, LV_OBJ_FLAG_SCROLLABLE);

  s_session_effort_label = lv_label_create(mid);
  lv_label_set_text(s_session_effort_label, "--");
  lv_obj_set_size(s_session_effort_label, LV_SIZE_CONTENT, 26);
  lv_obj_set_style_pad_hor(s_session_effort_label, 14, 0);
  lv_obj_center(s_session_effort_label);
  lv_label_set_long_mode(s_session_effort_label, LV_LABEL_LONG_CLIP);
  lv_obj_set_style_text_align(s_session_effort_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(s_session_effort_label, lv_color_hex(0x475569), 0);
  /* 强度标签可点击: 低→中→高→极高循环, 浅底色提示可触摸, 按下加深。 */
  lv_obj_add_flag(s_session_effort_label, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(s_session_effort_label, lv_color_hex(0xE0E7FF), 0);
  lv_obj_set_style_bg_opa(s_session_effort_label, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(s_session_effort_label, lv_color_hex(0xBFD7FA),
                            LV_STATE_PRESSED);
  lv_obj_set_style_radius(s_session_effort_label, 13, 0);
  lv_obj_set_style_pad_ver(s_session_effort_label, 2, 0);
  lv_obj_add_event_cb(s_session_effort_label, effort_label_event_cb,
                      LV_EVENT_CLICKED, NULL);

  /* 倍速开关: 与 Desktop 相同的闪电图标, 镜像 service_tier, 点击切换;
   * 颜色由 codex_link 按状态 recolor (灰=关, 琥珀=开)。 */
  s_fast_icon = lv_image_create(row);
  lv_image_set_src(s_fast_icon, &codex_zap_icon_32);
  lv_obj_set_size(s_fast_icon, 32, 32);
  lv_obj_set_style_image_recolor(s_fast_icon, lv_color_hex(0x94A3B8), 0);
  lv_obj_set_style_image_recolor_opa(s_fast_icon, LV_OPA_COVER, 0);
  lv_obj_add_flag(s_fast_icon, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(s_fast_icon, 8);
  lv_obj_add_event_cb(s_fast_icon, fast_label_event_cb, LV_EVENT_CLICKED, NULL);
}

/* 左下额度卡片: 替代旧状态卡, 只显示真实 Token 剩余额度. */
static void build_quota_meter(lv_obj_t *parent) {
  lv_obj_t *card = lv_obj_create(parent);
  s_quota_card = card;
  /* 高度自适应: 单窗口两行(会话/1周)更矮, Plus 双窗口显示短窗口行时向上
   * 长高; 底部对齐保持整体靠下。行距/内边距由 apply_quota_layout 按档位设置。 */
  lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
  lv_obj_set_style_radius(card, 14, 0);
  lv_obj_set_style_bg_color(card, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_border_color(card, lv_color_hex(0xD1D5DB), 0);
  lv_obj_set_style_shadow_width(card, 8, 0);
  lv_obj_set_style_shadow_opa(card, LV_OPA_20, 0);
  lv_obj_set_style_shadow_color(card, lv_color_hex(0x93A8B8), 0);
  lv_obj_set_style_pad_all(card, 12, 0);
  lv_obj_align(card, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(card, 10, 0);
  lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

  build_session_status_row(card);

  /* 额度行: 5 小时与 1 周各占整行堆叠。5 小时行默认隐藏, Plus 等双窗口
   * 套餐的数据到达后显示; flex 列布局下卡片高度随之自动伸缩。 */
  struct {
    const char *label;
    lv_obj_t **row_out;
    lv_obj_t **caption_out;
    lv_obj_t **bar;
    lv_obj_t **pct_label;
    lv_obj_t **reset_label;
    bool hidden;
  } rows[] = {
      {"5 小时剩余", &s_five_quota_cell, &s_five_caption_label,
       &s_five_quota_bar, &s_five_quota_label, &s_five_reset_label, true},
      {"1 周剩余", NULL, NULL, &s_weekly_quota_bar, &s_weekly_quota_label,
       &s_weekly_reset_label, false},
  };

  for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
    lv_obj_t *row = lv_obj_create(card);
    lv_obj_set_size(row, LV_PCT(100), QUOTA_ROW_H_ROOMY);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    if (rows[i].hidden) lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    if (rows[i].row_out) *rows[i].row_out = row;
    else s_weekly_quota_row = row;

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, rows[i].label);
    lv_obj_set_width(lbl, 112);
    lv_obj_set_height(lbl, 22);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x4B5563), 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);
    if (rows[i].caption_out) *rows[i].caption_out = lbl;

    *rows[i].bar = codex_quota_bar_create(row);
    lv_obj_align(*rows[i].bar, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    *rows[i].pct_label = lv_label_create(row);
    lv_label_set_text(*rows[i].pct_label, "--");
    lv_obj_set_width(*rows[i].pct_label, 46);
    lv_obj_set_style_text_align(*rows[i].pct_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_text_color(*rows[i].pct_label, lv_color_hex(0x111827), 0);
    lv_obj_align(*rows[i].pct_label, LV_ALIGN_TOP_LEFT, 122, 0);

    *rows[i].reset_label = lv_label_create(row);
    lv_label_set_text(*rows[i].reset_label, "--");
    lv_obj_set_width(*rows[i].reset_label, 92);
    lv_label_set_long_mode(*rows[i].reset_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(*rows[i].reset_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(*rows[i].reset_label, lv_color_hex(0x475569), 0);
    lv_obj_align(*rows[i].reset_label, LV_ALIGN_TOP_RIGHT, 0, 0);
  }
}

static lv_obj_t *build_left_panel(lv_obj_t *root, int32_t w, int32_t h) {
  lv_obj_t *panel = lv_obj_create(root);
  lv_obj_set_size(panel, w, h);
  if (!s_is_landscape) lv_obj_set_flex_grow(panel, 0);
  lv_obj_set_style_pad_all(panel, 16, 0);
  lv_obj_set_style_radius(panel, 0, 0);
  lv_obj_set_style_border_width(panel, 0, 0);
  /* 浅蓝渐变 */
  lv_obj_set_style_bg_color(panel, lv_color_hex(0xDCEAFE), 0);
  lv_obj_set_style_bg_grad_color(panel, lv_color_hex(0xBFD7FA), 0);
  lv_obj_set_style_bg_grad_dir(panel, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *logo = lv_image_create(panel);
  lv_image_set_src(logo, &chatgpt_logo_48);
  /* 使用原生 48x48 资源，并与消息中心共用 Y=32 中心线。 */
  lv_obj_align(logo, LV_ALIGN_TOP_LEFT, 8, -8);
  /* logo 可点击: 让 Desktop 开始听写 / 转录并发送; 听写中由 codex_link 染红呼吸。 */
  lv_obj_add_flag(logo, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(logo, 10);
  lv_obj_add_event_cb(logo, logo_event_cb, LV_EVENT_CLICKED, NULL);
  s_logo_icon = logo;

  lv_obj_t *title = lv_label_create(panel);
  lv_label_set_text(title, "Codex");
  lv_obj_set_style_text_font(title, &font_dingtalk_40, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(0x0F172A), 0);
  lv_obj_align_to(title, logo, LV_ALIGN_OUT_RIGHT_MID, 18, 0);

  /* 订阅徽章: token_count 携带 plan 后显示 Plus/Pro 等, 之前保持隐藏。 */
  lv_obj_t *plan_chip = lv_obj_create(panel);
  lv_obj_set_size(plan_chip, LV_SIZE_CONTENT, 30);
  lv_obj_set_style_radius(plan_chip, 15, 0);
  lv_obj_set_style_bg_color(plan_chip, lv_color_hex(0x1E3A8A), 0);
  lv_obj_set_style_bg_opa(plan_chip, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(plan_chip, 0, 0);
  lv_obj_set_style_pad_hor(plan_chip, 12, 0);
  lv_obj_set_style_pad_ver(plan_chip, 3, 0);
  lv_obj_clear_flag(plan_chip, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(plan_chip, LV_OBJ_FLAG_HIDDEN);
  /* 居中锚定在 "Codex" 标题(约 x189 结束)与喇叭按钮(x316 起)的间隙中点,
   * 内容区中心 184 + 68 = 252; 文字长短变化时仍保持间隙居中。 */
  lv_obj_align(plan_chip, LV_ALIGN_TOP_MID, 68, 5);

  s_plan_label = lv_label_create(plan_chip);
  lv_label_set_text(s_plan_label, "--");
  lv_obj_set_style_text_font(s_plan_label, &font_dingtalk_20, 0);
  lv_obj_set_style_text_color(s_plan_label, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(s_plan_label);

  s_sound_button = lv_button_create(panel);
  lv_obj_set_size(s_sound_button, 44, 44);
  lv_obj_align(s_sound_button, LV_ALIGN_TOP_RIGHT, -8, -6);
  lv_obj_set_style_radius(s_sound_button, 22, 0);
  lv_obj_set_style_border_width(s_sound_button, 1, 0);
  lv_obj_set_style_shadow_width(s_sound_button, 8, 0);
  lv_obj_set_style_shadow_opa(s_sound_button, LV_OPA_20, 0);
  lv_obj_set_style_shadow_color(s_sound_button, lv_color_hex(0x93A8B8), 0);
  lv_obj_set_style_pad_all(s_sound_button, 0, 0);
  lv_obj_set_style_bg_color(s_sound_button, lv_color_hex(0xDBEAFE), LV_STATE_PRESSED);
  lv_obj_clear_flag(s_sound_button, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(s_sound_button, sound_button_event_cb, LV_EVENT_CLICKED, NULL);

  s_sound_icon = lv_image_create(s_sound_button);
  lv_obj_set_size(s_sound_icon, 28, 28);
  lv_obj_set_style_bg_opa(s_sound_icon, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(s_sound_icon, 0, 0);
  lv_obj_set_style_pad_all(s_sound_icon, 0, 0);
  lv_obj_clear_flag(s_sound_icon, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(s_sound_icon, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_center(s_sound_icon);
  refresh_sound_button();

  /* 额度卡加高到 88 后，宠物相对旧位置上移 24 像素，与卡顶仍留 24 像素间距。 */
  s_pet = codex_pet_create(panel);
  /* I8 素材从 48x52 提升为 96x104；缩放减半后屏幕占位仍保持不变。 */
  lv_image_set_scale(s_pet, s_is_landscape ? 512 : 320);
  if (s_is_landscape) {
    lv_obj_align(s_pet, LV_ALIGN_CENTER, 0, -16);
  } else {
    lv_obj_align(s_pet, LV_ALIGN_CENTER, 0, 8);
  }

  s_bubble = codex_bubble_create(panel);
  if (s_bubble) {
    lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_IGNORE_LAYOUT);
    if (s_is_landscape) {
      /* 与横屏宠物同步上移 24 像素，保持气泡相对宠物的位置不变。 */
      lv_obj_align(s_bubble, LV_ALIGN_CENTER, 70, -126);
    } else {
      lv_obj_align(s_bubble, LV_ALIGN_CENTER, 78, -76);
    }
  }

  build_quota_meter(panel);

  return panel;
}

/* Token 累计指标: 放在消息中心标题栏右侧, 不占用消息列表高度. */
static void build_token_header_metric(lv_obj_t *feed) {
  lv_obj_t *metric = lv_obj_create(feed);
  lv_obj_add_flag(metric, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_set_size(metric, 300, 32);
  lv_obj_set_style_bg_opa(metric, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(metric, 0, 0);
  lv_obj_set_style_pad_all(metric, 0, 0);
  lv_obj_set_style_pad_column(metric, 8, 0);
  lv_obj_set_flex_flow(metric, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(metric, LV_FLEX_ALIGN_END,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_align(metric, LV_ALIGN_TOP_RIGHT, -4, 4);
  lv_obj_clear_flag(metric, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(metric);
  lv_label_set_text(title, "Token 累计消耗");
  lv_obj_set_style_text_font(title, &font_dingtalk_20, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(0x64748B), 0);

  s_token_total = lv_label_create(metric);
  lv_label_set_text(s_token_total, "0M");
  lv_obj_set_width(s_token_total, 96);
  lv_label_set_long_mode(s_token_total, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(s_token_total, &font_dingtalk_20, 0);
  lv_obj_set_style_text_align(s_token_total, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_style_text_color(s_token_total, lv_color_hex(0x1E3A8A), 0);
}

static lv_obj_t *build_right_panel(lv_obj_t *root) {
  lv_obj_t *panel = lv_obj_create(root);
  if (s_is_landscape) {
    lv_obj_set_size(panel, 0, LV_PCT(100));
  } else {
    lv_obj_set_size(panel, LV_PCT(100), 0);
  }
  lv_obj_set_flex_grow(panel, 1);
  lv_obj_set_style_pad_all(panel, 12, 0);
  lv_obj_set_style_pad_row(panel, 10, 0);
  lv_obj_set_style_radius(panel, 0, 0);
  lv_obj_set_style_border_width(panel, 0, 0);
  lv_obj_set_style_bg_color(panel, lv_color_hex(0xF1F5FC), 0);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
  lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

  s_feed = codex_feed_create(panel);
  lv_obj_set_width(s_feed, LV_PCT(100));
  lv_obj_set_flex_grow(s_feed, 1);
  build_token_header_metric(s_feed);
  return panel;
}

static void build_pet_scene(void) {
  lv_obj_t *scr = lv_screen_active();
  /* 全局默认字体: HarmonyOS Sans SC Black 20px, 完整中文 + 拉丁/俄/日 */
  lv_obj_set_style_text_font(scr, &font_dingtalk_20, LV_PART_MAIN);
  lv_obj_set_style_bg_color(scr, lv_color_hex(0xE6F0FF), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_all(scr, 0, 0);
  lv_obj_set_flex_flow(scr, s_is_landscape ? LV_FLEX_FLOW_ROW
                                           : LV_FLEX_FLOW_COLUMN);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  /* 横屏: 左 400 + 右余; 竖屏: 顶部状态区 + 下方消息区. */
  int32_t left_w = s_is_landscape ? 400 : LV_PCT(100);
  int32_t left_h = s_is_landscape ? LV_PCT(100) : 260;
  build_left_panel(scr, left_w, left_h);
  build_right_panel(scr);
  sync_codex_link_ui();

  /* 开机保持安静, 后续只显示电脑端推送的真实 Codex 事件. */
  codex_pet_set_state(s_pet, CODEX_PET_STATE_IDLE);
}

// ============================================================================
// 🖥️ LVGL 初始化
// ============================================================================

static esp_err_t lvgl_init(void) {
  ESP_LOGI(TAG, "🖥️ 初始化 LVGL...");

  lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
  lvgl_cfg.task_stack = LVGL_TASK_STACK_SIZE;
  ESP_LOGI(TAG, "⏳ 创建 LVGL 任务：栈=%u 字节",
           (unsigned)lvgl_cfg.task_stack);
  ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "❌ LVGL Port 失败");
  ESP_LOGI(TAG, "✅ LVGL 任务创建完成");

  ESP_RETURN_ON_FALSE(s_panel != NULL && s_dpi_panel != NULL, ESP_FAIL, TAG,
                      "❌ AXS15260D 面板句柄无效");

  // ⚙️ 使用 SPIRAM + sw_rotate 配置 (支持运行时横竖屏切换)
  // ⚠️ 不能用 avoid_tearing + DPI帧缓冲 (旋转时行宽不匹配会越界)
  const lvgl_port_display_cfg_t disp_cfg = {
      .io_handle = s_mipi_io,
      .panel_handle = s_dpi_panel,
      .control_handle = s_panel,
      .buffer_size = AXS15260_LCD_H_RES * AXS15260_LCD_V_RES / 4,
      .double_buffer = true,
      .hres = AXS15260_LCD_H_RES,
      .vres = AXS15260_LCD_V_RES,
      .color_format = LV_COLOR_FORMAT_RGB888,
      .flags =
          {
              .buff_spiram = true,
              .sw_rotate = true,
          },
  };

  const lvgl_port_display_dsi_cfg_t dsi_cfg = {
      .flags.avoid_tearing = false,
  };

  ESP_LOGI(TAG,
           "⏳ 注册 LVGL 显示：内部内存=%u 字节，PSRAM=%u 字节，绘制缓冲=%u 像素",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)disp_cfg.buffer_size);

  /* esp_lvgl_port_add_disp_dsi() 内部会短暂持有递归锁，但返回前会释放。
   * 外层锁把显示注册和初始旋转合成一个原子步骤，避免 taskLVGL 在两者之间
   * 抢占并进入尚未完成旋转的显示对象。 */
  ESP_RETURN_ON_FALSE(lvgl_port_lock(1000), ESP_ERR_TIMEOUT, TAG,
                      "❌ 注册显示时获取 LVGL 锁超时");
  s_disp = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
  if (s_disp == NULL) {
    lvgl_port_unlock();
    ESP_LOGE(TAG, "❌ LVGL 显示注册失败");
    return ESP_FAIL;
  }
  ESP_LOGI(TAG, "✅ LVGL 显示注册完成");

  ESP_LOGI(TAG, "⏳ 设置 LVGL 横屏旋转");
  lv_display_set_rotation(s_disp, LV_DISPLAY_ROTATION_90);
  lvgl_port_unlock();
  ESP_LOGI(TAG, "✅ LVGL 横屏旋转完成");
  ESP_LOGI(TAG, "✅ LVGL 初始化完成：横屏 %dx%d，SPIRAM 双缓冲，软件旋转",
           AXS15260_LCD_V_RES, AXS15260_LCD_H_RES);
  return ESP_OK;
}

// ============================================================================
// 🚀 主函数
// ============================================================================

void app_main(void) {
  ESP_LOGI(TAG, "🚀 Sila P4+C5 Codex Pet USB 终端启动");
  ESP_LOGI(TAG, "🖥️ 面板物理分辨率：%dx%d，应用横屏：%dx%d",
           AXS15260_LCD_H_RES, AXS15260_LCD_V_RES,
           AXS15260_LCD_V_RES, AXS15260_LCD_H_RES);

  s_touch_pmu_i2c_bus = create_touch_pmu_i2c_bus();
  ESP_ERROR_CHECK(s_touch_pmu_i2c_bus != NULL ? ESP_OK : ESP_FAIL);
  ESP_ERROR_CHECK(pmu_axp2101_init(s_touch_pmu_i2c_bus));
  vTaskDelay(pdMS_TO_TICKS(20));

  ESP_ERROR_CHECK(axs15260_lcd_init(&s_dpi_panel, &s_mipi_io));
  s_panel = axs15260_lcd_get_control_panel();
  ESP_ERROR_CHECK(s_panel != NULL ? ESP_OK : ESP_FAIL);

  // 🖥️ LVGL
  ESP_ERROR_CHECK(lvgl_init());

  // 🖱️ 触摸注册必须等到 LVGL display 创建完成。
  if (touch_init() == ESP_OK) {
    lvgl_port_lock(0);
    esp_err_t reg = touch_register_lvgl();
    lvgl_port_unlock();
    if (reg == ESP_OK) {
      ESP_LOGI(TAG, "✅ 触摸屏已启用");
    } else {
      ESP_LOGW(TAG, "⚠️ 触摸屏注册到 LVGL 失败");
    }
  } else {
    ESP_LOGW(TAG, "⚠️ 触摸屏初始化失败");
  }

  // 🧩 场景必须构建完成后再启动 USB 链路。
  ESP_LOGI(TAG, "🧩 构建 Codex Pet 场景");
  lvgl_port_lock(0);
  build_pet_scene();
  lvgl_port_unlock();

  // 🔌 USB CDC 数据链路 (等 PC 端 codex_tail.py 推送)
  // 提示音是非关键功能: 失败 (如内存不足) 只降级为静音, 不能拖垮整机
  esp_err_t sound_err = codex_sound_start();
  if (sound_err != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 提示音启动失败 (%s), 继续无声运行",
             esp_err_to_name(sound_err));
  }
  codex_link_start(&s_link_ui);
  ESP_LOGI(TAG, "✅ Codex Pet USB 终端启动完成");

  while (true) {
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
