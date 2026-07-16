#ifndef _SILA_P4C5_2_8IN_BOARD_CONFIG_H_
#define _SILA_P4C5_2_8IN_BOARD_CONFIG_H_

#include <driver/gpio.h>

// ============================================================================
// 音频 ES8389（codec I2C0 + I2S）
// ============================================================================
#define AUDIO_INPUT_SAMPLE_RATE   16000
#define AUDIO_OUTPUT_SAMPLE_RATE  16000

#define AUDIO_I2S_GPIO_MCLK       GPIO_NUM_NC
#define AUDIO_I2S_GPIO_BCLK       GPIO_NUM_12
#define AUDIO_I2S_GPIO_WS         GPIO_NUM_10
#define AUDIO_I2S_GPIO_DOUT       GPIO_NUM_9
#define AUDIO_I2S_GPIO_DIN        GPIO_NUM_11

#define AUDIO_CODEC_I2C_SDA_PIN   GPIO_NUM_7
#define AUDIO_CODEC_I2C_SCL_PIN   GPIO_NUM_8
#define AUDIO_CODEC_PA_PIN        GPIO_NUM_31
#define AUDIO_CODEC_ES8389_ADDR   ES8389_CODEC_DEFAULT_ADDR

// ============================================================================
// 按键（本板未引出独立 BOOT 键）
// ============================================================================
#define BOOT_BUTTON_GPIO          GPIO_NUM_NC

// ============================================================================
// 显示 ST7701 480x480 MIPI-DSI 圆屏
// ============================================================================
#define DISPLAY_WIDTH             480
#define DISPLAY_HEIGHT            480
#define DISPLAY_MIRROR_X          false
#define DISPLAY_MIRROR_Y          false
#define DISPLAY_SWAP_XY           false
#define DISPLAY_OFFSET_X          0
#define DISPLAY_OFFSET_Y          0
#define PIN_NUM_LCD_RST           GPIO_NUM_26
#define DISPLAY_BACKLIGHT_PIN     GPIO_NUM_30
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

#define DISPLAY_MIPI_DSI_LANE_NUM           2
#define DISPLAY_MIPI_DSI_LANE_RATE_MBPS     400
#define DISPLAY_MIPI_DSI_PHY_LDO_CHAN       3
#define DISPLAY_MIPI_DSI_PHY_LDO_VOLTAGE_MV 2500
#define DISPLAY_DPI_CLK_FREQ_MHZ             20

// ============================================================================
// 触摸 CST826（与 AXP2101 共用 I2C1；RST 与 LCD 共用 GPIO26）
// ============================================================================
#define TOUCH_I2C_SDA_PIN         GPIO_NUM_28
#define TOUCH_I2C_SCL_PIN         GPIO_NUM_29
#define TOUCH_INT_GPIO            GPIO_NUM_27
#define TOUCH_I2C_FREQ_HZ         400000

// ============================================================================
// 电源管理 AXP2101（与触摸共用 I2C1，总线地址 0x34）
// ============================================================================
#define PMU_I2C_ADDR              0x34
#define PMU_I2C_FREQ_HZ           400000
#define PMU_IRQ_PIN               GPIO_NUM_6
#define PMU_ALDO2_MV              1800
#define PMU_ALDO3_MV              1500
#define PMU_ALDO4_MV              3300

// ============================================================================
// SD 卡（SDMMC 4 线）
// ============================================================================
#define SDMMC_CLK_PIN             43
#define SDMMC_CMD_PIN             44
#define SDMMC_D0_PIN              39
#define SDMMC_D1_PIN              40
#define SDMMC_D2_PIN              41
#define SDMMC_D3_PIN              42

#endif // _SILA_P4C5_2_8IN_BOARD_CONFIG_H_
