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
// 显示 ST7703 720x720 MIPI-DSI 4 寸方屏
// 注意：本板实装的是 4 寸 720p 方屏，不是 2.76 寸圆屏。DSI lane 速率、DPI 时钟
// 等参数由 st7703_lcd.c 自带，不在这里定义。
// ============================================================================
#define DISPLAY_WIDTH             720
#define DISPLAY_HEIGHT            720
#define DISPLAY_MIRROR_X          false
#define DISPLAY_MIRROR_Y          false
#define DISPLAY_SWAP_XY           false
#define DISPLAY_OFFSET_X          0
#define DISPLAY_OFFSET_Y          0
#define PIN_NUM_LCD_RST           GPIO_NUM_26   // LCD_RST
#define DISPLAY_BACKLIGHT_PIN     GPIO_NUM_30   // LCD_BL（高=亮）
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

// ============================================================================
// 触摸 GT911（独立 I2C1 总线）
// ============================================================================
#define TOUCH_I2C_SDA_PIN         GPIO_NUM_28   // TP_SDA
#define TOUCH_I2C_SCL_PIN         GPIO_NUM_29   // TP_SCL
#define TOUCH_INT_GPIO            GPIO_NUM_27   // TP_INT（无 TP_RST）

// ============================================================================
// 电源管理 AXP2101（与触摸共用 I2C1）
// ============================================================================
#define PMU_I2C_FREQ_HZ           400000
#define PMU_IRQ_PIN               GPIO_NUM_6    // AXP_IRQ，低电平有效
// 三路 ALDO 对应板级网络 C1V8/C1V5/C3V3。ALDO2(C1V8) 两颗摄像头通用，
// ALDO3/ALDO4 随型号不同，必须跟着实际插的摄像头切换：
//   OV2710：ALDO3=1.5V(C1V5)  ALDO4=3.3V(C3V3)
//   SC2336：ALDO3=2.8V        ALDO4=2.8V
//
// 上电顺序：先给「逐路最小值」这个安全点（欠压只会不工作，过压才会损伤器件），
// 在此探测 SCCB 地址认出型号，再把电压调到该型号的标称值。绝不能反过来先上
// 高压再探测——2.8V 打在 OV2710 的 1.5V DVDD 上是近 90% 过压。
#define PMU_ALDO2_MV              1800          // C1V8，两颗摄像头通用

#define PMU_CAM_OV2710_ALDO3_MV   1500
#define PMU_CAM_OV2710_ALDO4_MV   3300
#define PMU_CAM_SC2336_ALDO3_MV   2800
#define PMU_CAM_SC2336_ALDO4_MV   2800

// 探测阶段的安全电压 = 各路取两者较小值
#define PMU_CAM_PROBE_ALDO3_MV    1500          // min(1500, 2800)
#define PMU_CAM_PROBE_ALDO4_MV    2800          // min(3300, 2800)

#define PMU_CAM_POWER_SETTLE_MS   20            // 摄像头电源建立到可 SCCB 探测的等待

// 摄像头 SCCB 地址（用于认板）
#define CAM_SCCB_ADDR_OV2710      0x36
#define CAM_SCCB_ADDR_SC2336      0x30

// ============================================================================
// SD 卡（SDMMC 4 线）
// ============================================================================
#define SDMMC_CLK_PIN             43            // SDMMC_SCK
#define SDMMC_CMD_PIN             44            // SDMMC_CMD
#define SDMMC_D0_PIN              39            // SDMMC_D0
#define SDMMC_D1_PIN              40            // SDMMC_D1
#define SDMMC_D2_PIN              41            // SDMMC_D2
#define SDMMC_D3_PIN              42            // SDMMC_D3

#endif // _BOARD_CONFIG_H_
