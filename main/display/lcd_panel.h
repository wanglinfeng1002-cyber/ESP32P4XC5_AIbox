// -*- coding: utf-8 -*-
// 🖥️ 面板抽象：把"一块屏" = 显示接入参数 + 上电初始化 + 触摸挂载，统一成一个
//    描述结构体 lcd_panel_desc_t。每块屏在自己的 .c 里填一份并 export。
//
// 新增一块屏：
//   1) 在 display/panels/ 写 xxx_lcd.c/.h：实现 lcd_init / touch_attach，按需实现 touch_prepare；
//   2) 在本文件末尾加一行 extern 声明；
//   3) 在 main/CMakeLists.txt 的 SRCS 中登记 display/panels/xxx_lcd.c；
//   4) 在 main/lcd_panel_select.h 把 LCD_PANEL_ACTIVE 指向它。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// 触摸 I2C 4 脚（LCD 的 RST/BL 由 main.c 直接传给面板 lcd_init，不在此列）
typedef struct {
    gpio_num_t sda;
    gpio_num_t scl;
    gpio_num_t irq;
    gpio_num_t rst;   // 无则填 GPIO_NUM_NC
} lcd_touch_pins_t;

// 原始多点触摸点（物理坐标，未做显示旋转；id 用于跨帧跟踪同一根手指）
typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t id;
} lcd_touch_point_t;

// 多点监听回调：每个触摸帧调用一次，count=0 表示全部抬起。
// 在触摸驱动的事件任务上下文执行（非 ISR），可用队列/锁，但不要长时间阻塞。
typedef void (*lcd_touch_listen_cb_t)(const lcd_touch_point_t *points, int count,
                                      void *user_data);

// 一块屏的完整描述
typedef struct {
    const char *name;                 // 日志用名字
    const char *video_id;             // 屏幕型号标识；素材按分辨率从 videos 根目录匹配
    uint32_t h_res;                   // 物理水平分辨率
    uint32_t v_res;                   // 物理垂直分辨率
    // 可选：DPI 每行实际发送像素数与可见区起始列（0 = 与 h_res 相同 / 无偏移）。
    // 用于源极只接驱动 IC 中间一段的窄屏：IC 按 dpi_h_res 列排布，面板只显示
    // [dpi_x_offset, dpi_x_offset + h_res)，LVGL 仍按 h_res 绘制。
    uint32_t dpi_h_res;
    uint32_t dpi_x_offset;

    // ---- LVGL 显示接入参数 ----
    // 缓冲、旋转与防撕裂统一由 lcd_display.c 处理（整屏 DIRECT 渲染 + PPA 整帧旋转 +
    // DPI 双帧缓冲场同步），面板只需保证 DPI num_fbs = 2，并把真正的 DPI 句柄交出来。
    lv_color_format_t color_format;   // 必须与面板 DPI 输入一致（RGB565/RGB888）
    lv_display_rotation_t init_rotation;  // 初始旋转（横屏用 LV_DISPLAY_ROTATION_90）
    uint32_t task_stack;              // lvgl_port 任务栈（图表 printf 吃栈，≥16K 稳）

    // ---- 面板上电 + 初始化：配好 RST/BL，必要时协调共享复位后的触摸时序，再建 DSI 面板 ----
    // 返回：*panel 绘制面板(DPI)、*ctrl 控制面板(可与 panel 相同)、*io 命令口
    esp_err_t (*lcd_init)(gpio_num_t rst, gpio_num_t bl,
                          const lcd_touch_pins_t *touch_pins,
                          esp_lcd_panel_handle_t *panel,
                          esp_lcd_panel_handle_t *ctrl,
                          esp_lcd_panel_io_handle_t *io);

    // ---- 可选触摸预初始化：可由面板在共享复位后立即调用，主流程会在 LVGL 前兜底调用。无需则填 NULL ----
    esp_err_t (*touch_prepare)(const lcd_touch_pins_t *pins,
                               uint32_t h_res, uint32_t v_res);

    // ---- 触摸：创建并挂到 LVGL（非致命，失败仅无触摸）。无触摸填 NULL ----
    void (*touch_attach)(lv_display_t *disp, const lcd_touch_pins_t *pins,
                         uint32_t h_res, uint32_t v_res);

    // ---- 可选：原始多点直连（绕过 LVGL 单指针 indev，供需要完整触点数据的应用使用）。
    //      LVGL pointer indev 是单指针模型，只会消费 points[0]；支持多点上报的
    //      面板实现本函数把完整触点集合推给监听者。不支持填 NULL ----
    esp_err_t (*touch_listen)(lcd_touch_listen_cb_t cb, void *user_data);
} lcd_panel_desc_t;

// 各屏在自己的 .c 里定义并导出
extern const lcd_panel_desc_t lcd_panel_st7703_4in;     // 4    寸 720x720  RGB565 GT911
extern const lcd_panel_desc_t lcd_panel_axs15260_6_2in; // 6.2  寸 452x1280 RGB888 CST826，兼容内置触摸
extern const lcd_panel_desc_t lcd_panel_st7701s_2_8in;  // 2.8 寸 480x480 RGB888 HL028BWV8541DCT4，CST836U
extern const lcd_panel_desc_t lcd_panel_st7701_2_76in;  // 2.76 寸 480x480  RGB565 CST826
extern const lcd_panel_desc_t lcd_panel_st7701_2_1in;   // 2.1  寸 480x480  RGB565 无触摸
extern const lcd_panel_desc_t lcd_panel_gx610_12in;     // 12 寸 140x1920 RGB565 内置触摸（横屏旋转90°）
extern const lcd_panel_desc_t lcd_panel_gx610_12in_notouch; // 12 寸 140x1920 RGB565 无触摸（横屏旋转90°）
extern const lcd_panel_desc_t lcd_panel_jd9366_10_1in;  // 10.1 寸 800x1280 RGB565 JD9366T 触摸
extern const lcd_panel_desc_t lcd_panel_jd9365_10_1in;  // 10.1 寸 800x1280 RGB565 无触摸
extern const lcd_panel_desc_t lcd_panel_fl7703_4in;     // 4    寸 720x720  RGB565 触摸 FT6336U
extern const lcd_panel_desc_t lcd_panel_st7703_4in_round; // 4  寸圆屏 720x720 RGB565 无触摸(8685 模组)
extern const lcd_panel_desc_t lcd_panel_jd9365_5in;     // 5    寸 720x1280 RGB565 无触摸(8862A 模组)
extern const lcd_panel_desc_t lcd_panel_jd9365tx_5_08in; // 5.08 寸 720x720 RGB565 In-Cell 触摸(IVO G050PH, JD9365TX)
extern const lcd_panel_desc_t lcd_panel_fl5893_7in;     // 7 寸 1080x1080 RGB888 FL5893DC 圆屏，GT9271 触摸
extern const lcd_panel_desc_t lcd_panel_jd9365tx_11_6in; // 11.6 寸 408x1920 RGB888 In-Cell 触摸
extern const lcd_panel_desc_t lcd_panel_fl7707n_9_2in;  // 9.2  寸 462x1920 RGB565 无触摸(AV092K5U-N10, FL7707N 反扫)
extern const lcd_panel_desc_t lcd_panel_jd9365da_3_4in; // 3.4  寸 800x800  RGB565 GT911(BOE QV034LDQ-N80, JD9365DA-H3)
extern const lcd_panel_desc_t lcd_panel_hl034bhd8893ant; // 3.4 寸圆屏 800x800 RGB888 JD9365DA-H3，无触摸
extern const lcd_panel_desc_t lcd_panel_hl040bhd8904act; // 4 寸方屏 720x720 RGB888 JD9365DA-H3，FT6336U
extern const lcd_panel_desc_t lcd_panel_jd9365da_4in;   // 4    寸 720x720  RGB565 GT911(BOE QV040LDQ-N80, JD9365DA-H3)
extern const lcd_panel_desc_t lcd_panel_jd9365tn_9_3in; // 9.3  寸 600x1600 RGB565 In-Cell 触摸(天马 TM093XYKS01-00, JD9365TN)
extern const lcd_panel_desc_t lcd_panel_jd9366tc_10_25in; // 10.25 寸 720x1920 RGB888 In-Cell 触摸(INX A325, JD9366TC)
extern const lcd_panel_desc_t lcd_panel_jd9366tc_12_3in;  // 12.3  寸 720x1920 RGB888 In-Cell 触摸(高信 GX123-40MB-A1, JD9366TC)
extern const lcd_panel_desc_t lcd_panel_fl51277_10_2in; // 10.2 寸 440x1920 RGB888 TDDI 触摸 Sitronix(GX1011S20217, IVO G102CH)
extern const lcd_panel_desc_t lcd_panel_st7701s_4_58in; // 4.58 寸 320x960 RGB565 无触摸(海量视界 HL046AQV8844ANT, ST7701S)
extern const lcd_panel_desc_t lcd_panel_fl7707_6_9in;   // 6.9  寸 280x1424 RGB565 无触摸(海量视界 HL070BFW8639ANT, FL7707-G5)
extern const lcd_panel_desc_t lcd_panel_hd69005_6_9in;  // 6.9  寸 280x1424 RGB565 GT9110(华迪创显 HD69005C30-V1)
extern const lcd_panel_desc_t lcd_panel_gc9503_6_36in;  // 6.36 寸 360x960 RGB565 无触摸(JBS636VAN01-P2, GC9503)

extern const lcd_panel_desc_t lcd_panel_hx8279_7_6in;   // 7.6 寸 1200x1200 RGB888 触摸 GT911(GX076F-30MB-A1 + HX8279)
extern const lcd_panel_desc_t lcd_panel_ili9881c_7_6in; // 7.6 寸 800x800 RGB888 无触摸(GX076-30MB-A1 + ILI9881C)
extern const lcd_panel_desc_t lcd_panel_ili9881c_7_6in_gt911; // 7.6 寸 800x800 RGB888 GT911 触摸
extern const lcd_panel_desc_t lcd_panel_jd9365da_3_49in; // 3.49 寸 640x480 RGB565 无触摸(海量视界 HL035BVG8899ANT, JD9365DA-H3 最小初始化)
extern const lcd_panel_desc_t lcd_panel_gh7002_4_5in;    // 4.5  寸 1024x768 RGB888 无触摸(海量视界 HL045SG001-M / ZH043IA-02A, GH7002-01)

#ifdef __cplusplus
}
#endif
