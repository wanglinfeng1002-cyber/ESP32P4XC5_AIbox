#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// ============================================================================
// 音频 ES8389（codec I2C0 + I2S）
// ============================================================================
#define AUDIO_INPUT_SAMPLE_RATE   16000
#define AUDIO_OUTPUT_SAMPLE_RATE  16000

#define AUDIO_I2S_GPIO_MCLK       GPIO_NUM_NC   // ES8389 使用 BCLK/LRCK 派生时钟，本板不接 MCLK
#define AUDIO_I2S_GPIO_BCLK       GPIO_NUM_12   // I2S_BCK
#define AUDIO_I2S_GPIO_WS         GPIO_NUM_10   // I2S_WS
#define AUDIO_I2S_GPIO_DOUT       GPIO_NUM_9    // I2S_DO  (ESP -> 功放)
#define AUDIO_I2S_GPIO_DIN        GPIO_NUM_11   // I2S_DI  (麦克风 -> ESP)

#define AUDIO_CODEC_I2C_SDA_PIN   GPIO_NUM_7    // I2C_SDA0
#define AUDIO_CODEC_I2C_SCL_PIN   GPIO_NUM_8    // I2C_SCL0
#define AUDIO_CODEC_PA_PIN        GPIO_NUM_31   // PA_CTRL
#define AUDIO_CODEC_ES8389_ADDR   ES8389_CODEC_DEFAULT_ADDR

// ============================================================================
// 按键（本板未引出独立 BOOT 键）
// ============================================================================
#define BOOT_BUTTON_GPIO          GPIO_NUM_NC

// ============================================================================
// 显示 AXS15260D 452x1280 MIPI-DSI（2 lane / 1000Mbps / RGB888）
// ============================================================================
// 🖥️ AXS15260D：物理 452x1280（竖），横屏使用，由 LVGL 软件旋转 90°
//    这里填【物理】分辨率，逻辑分辨率由旋转后得到 1280x452。
#define DISPLAY_WIDTH             452
#define DISPLAY_HEIGHT            1280
#define DISPLAY_MIRROR_X          false
#define DISPLAY_MIRROR_Y          false
#define DISPLAY_SWAP_XY           true    // 横屏：交换 XY 得到 1280x452
#define DISPLAY_OFFSET_X          0
#define DISPLAY_OFFSET_Y          0
#define PIN_NUM_LCD_RST           GPIO_NUM_26   // LCD_RST
#define DISPLAY_BACKLIGHT_PIN     GPIO_NUM_30   // LCD_BL（高=亮）
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

// ============================================================================
// 触摸：AXS15260 面板内置（I2C 地址 0x3B，驱动自建 I2C1 总线）
// ============================================================================
#define TOUCH_I2C_SDA_PIN         GPIO_NUM_28   // TP_SDA
#define TOUCH_I2C_SCL_PIN         GPIO_NUM_29   // TP_SCL
#define TOUCH_INT_GPIO            GPIO_NUM_27   // TP_INT（TP_RST 与 LCD_RST 共用 GPIO26）
// AXS15260 触摸内置于面板，I2C 地址 0x3B，与 LCD 共用复位脚

// ============================================================================
// 说明：本板 6.2 寸链路不初始化 AXP2101，也不挂 SD 卡。
//   AXP2101（TP I2C 上 0x34）上电默认已把面板/触摸/codec 需要的轨打开，
//   6.2in-desk-setup 分支全程未碰它即可正常点屏，故这里不引入 PMU 依赖。
// ============================================================================

#endif // _BOARD_CONFIG_H_
