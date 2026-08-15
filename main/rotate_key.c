// -*- coding: utf-8 -*-
// BOOT 按键（本板为 GPIO35）切换横屏/竖屏。与面板无关，靠 lcd_panel_desc_t 里的
// 物理长宽判定方向，任何屏选中后都可用。
//
// ⚠️ 旋转必须在 lvgl_port 锁内改：lv_display_set_rotation 会派发
//    LV_EVENT_RESOLUTION_CHANGED，esp_lvgl_port 在该事件里同步自己的
//    current_rotation（flush 回调按它决定是否走 PPA 旋转）。不加锁会与渲染任务竞态。
//
// 📝 sw_rotate=false 的面板走的是 esp_lcd_panel_swap_xy/mirror 硬件旋转，同样由
//    上面那个事件处理，所以本模块对两类面板都有效。
//
// 📝 lv_demo_widgets 的布局档位（SMALL/MEDIUM/LARGE）是创建时按当时宽度定死的，
//    旋转后控件会跟着新分辨率拉伸重排，但不会重新选档。要让两个方向都拿到各自
//    合适的版式，得在切换后重建 UI，本模块不做（重建 demo 有副作用）。

#include "rotate_key.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "rotate_key";

// 本板 BOOT 键接 GPIO35，按下为低电平（不是 P4 常见的 GPIO0，按实板接线）
#define ROTATE_KEY_GPIO         GPIO_NUM_35
#define ROTATE_KEY_DEBOUNCE_MS  30
#define ROTATE_KEY_RELEASE_MS   20
#define ROTATE_KEY_TASK_STACK   3072
#define ROTATE_KEY_TASK_PRIO    4

static lv_display_t *s_disp = NULL;
static lv_display_rotation_t s_portrait = LV_DISPLAY_ROTATION_0;
static lv_display_rotation_t s_landscape = LV_DISPLAY_ROTATION_90;
static TaskHandle_t s_task = NULL;

// ISR 里只发通知，GPIO 采样与 LVGL 操作都放到任务里做
static void IRAM_ATTR rotate_key_isr(void *arg)
{
    (void)arg;
    BaseType_t task_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &task_woken);
    portYIELD_FROM_ISR(task_woken);
}

static void rotate_key_toggle(void)
{
    if (!lvgl_port_lock(0)) {
        ESP_LOGW(TAG, "⚠️ 取 lvgl_port 锁失败，本次切换跳过");
        return;
    }
    const lv_display_rotation_t cur = lv_display_get_rotation(s_disp);
    const lv_display_rotation_t next = (cur == s_portrait) ? s_landscape : s_portrait;
    lv_display_set_rotation(s_disp, next);
    lv_obj_invalidate(lv_screen_active());   // 整屏重画，避免残留上一方向的内容
    const int32_t w = lv_display_get_horizontal_resolution(s_disp);
    const int32_t h = lv_display_get_vertical_resolution(s_disp);
    lvgl_port_unlock();

    ESP_LOGI(TAG, "🔄 已切到%s（%ld° · LVGL %ldx%ld）",
             next == s_portrait ? "竖屏" : "横屏",
             (long)next * 90, (long)w, (long)h);
}

static void rotate_key_task(void *arg)
{
    (void)arg;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        // 消抖：等电平稳定后复检，抖动引起的假边沿直接丢弃
        vTaskDelay(pdMS_TO_TICKS(ROTATE_KEY_DEBOUNCE_MS));
        if (gpio_get_level(ROTATE_KEY_GPIO) != 0) {
            continue;
        }

        rotate_key_toggle();

        // 等抬起再受理下一次，长按不会连续翻转
        while (gpio_get_level(ROTATE_KEY_GPIO) == 0) {
            vTaskDelay(pdMS_TO_TICKS(ROTATE_KEY_RELEASE_MS));
        }
        ulTaskNotifyTake(pdTRUE, 0);   // 清掉按住期间堆积的通知
    }
}

esp_err_t rotate_key_start(lv_display_t *disp, uint32_t h_res, uint32_t v_res)
{
    ESP_RETURN_ON_FALSE(disp, ESP_ERR_INVALID_ARG, TAG, "disp 为空");
    ESP_RETURN_ON_FALSE(!s_task, ESP_ERR_INVALID_STATE, TAG, "按键已启动");

    s_disp = disp;
    // 物理竖屏的面板：0° 就是竖屏；物理横屏的面板反过来。
    // ⚠️ 只在 0/90 之间切，不用 180/270：这两个角度要靠 PPA 做整块翻转，而
    //    esp_lvgl_port 在 PPA 失败时会静默拿未旋转的原图去刷，看起来就是"设了
    //    却没反应"。屏幕上下装反应该在面板侧解决（扫描方向寄存器），别叠 180。
    if (h_res <= v_res) {
        s_portrait = LV_DISPLAY_ROTATION_0;
        s_landscape = LV_DISPLAY_ROTATION_90;
    } else {
        s_portrait = LV_DISPLAY_ROTATION_90;
        s_landscape = LV_DISPLAY_ROTATION_0;
    }

    const gpio_config_t key_cfg = {
        .pin_bit_mask = 1ULL << ROTATE_KEY_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&key_cfg), TAG, "配置 BOOT 键失败");

    if (xTaskCreate(rotate_key_task, "rotate_key", ROTATE_KEY_TASK_STACK, NULL,
                    ROTATE_KEY_TASK_PRIO, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    gpio_install_isr_service(0);   // 已安装则返回 INVALID_STATE，忽略
    const esp_err_t ret = gpio_isr_handler_add(ROTATE_KEY_GPIO, rotate_key_isr, NULL);
    if (ret != ESP_OK) {
        vTaskDelete(s_task);
        s_task = NULL;
        ESP_RETURN_ON_ERROR(ret, TAG, "注册 BOOT 键中断失败");
    }

    const lv_display_rotation_t init = lv_display_get_rotation(disp);
    ESP_LOGI(TAG, "🔘 BOOT 键(GPIO%d)已就绪：按一次切换横竖屏，当前为%s",
             ROTATE_KEY_GPIO, init == s_portrait ? "竖屏" : "横屏");
    return ESP_OK;
}
