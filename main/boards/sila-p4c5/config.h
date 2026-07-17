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
// 显示 ST7701 480x480 MIPI-DSI 2.76 寸圆屏
// ============================================================================
#define DISPLAY_WIDTH             480
#define DISPLAY_HEIGHT            480
#define DISPLAY_MIRROR_X          false
#define DISPLAY_MIRROR_Y          false
#define DISPLAY_SWAP_XY           false
#define DISPLAY_OFFSET_X          0
#define DISPLAY_OFFSET_Y          0
#define PIN_NUM_LCD_RST           GPIO_NUM_26   // LCD_RST
#define DISPLAY_BACKLIGHT_PIN     GPIO_NUM_30   // LCD_BL（高=亮）
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

#define DISPLAY_MIPI_DSI_LANE_NUM           2
#define DISPLAY_MIPI_DSI_LANE_RATE_MBPS     400
#define DISPLAY_MIPI_DSI_PHY_LDO_CHAN       3
#define DISPLAY_MIPI_DSI_PHY_LDO_VOLTAGE_MV 2500
#define DISPLAY_DPI_CLK_FREQ_MHZ             20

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
#define PMU_ALDO2_MV              1800          // C1V8，诊断模式唯一开启的 LDO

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
