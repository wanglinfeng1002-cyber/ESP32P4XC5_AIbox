// -*- coding: utf-8 -*-
// ES8389 音频驱动：开机提示音播放实现
#include "es8389_sound.h"
#include "sdkconfig.h"

#include <math.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"

static const char *TAG = "ES8389_SOUND";

#define AUDIO_I2S_PORT        I2S_NUM_0
#define AUDIO_SAMPLE_RATE     16000

#define I2S_GPIO_BCLK         ((gpio_num_t)CONFIG_P4_ES8389_I2S_BCLK_GPIO)
#define I2S_GPIO_WS           ((gpio_num_t)CONFIG_P4_ES8389_I2S_WS_GPIO)
#define I2S_GPIO_DOUT         ((gpio_num_t)CONFIG_P4_ES8389_I2S_DOUT_GPIO)
#define CODEC_PA_PIN          ((gpio_num_t)CONFIG_P4_ES8389_PA_GPIO)

static i2s_chan_handle_t s_tx_chan = NULL;
static esp_codec_dev_handle_t s_codec = NULL;
static bool s_inited = false;

static esp_err_t pa_ctrl_init(void)
{
    if (CODEC_PA_PIN == GPIO_NUM_NC) {
        return ESP_OK;
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << CODEC_PA_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "❌ 配置 PA 使能引脚失败");
    return gpio_set_level(CODEC_PA_PIN, 0);
}

static void pa_ctrl_enable(bool on)
{
    if (CODEC_PA_PIN != GPIO_NUM_NC) {
        gpio_set_level(CODEC_PA_PIN, on ? 1 : 0);
    }
}

static esp_err_t i2s_tx_init(void)
{
    if (s_tx_chan != NULL) {
        return ESP_OK;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx_chan, NULL), TAG, "❌ 创建 I2S TX 通道失败");

    const i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = AUDIO_SAMPLE_RATE,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,        // 本板 MCLK 未连线，Codec 从 BCLK/WS 派生
            .bclk = I2S_GPIO_BCLK,
            .ws   = I2S_GPIO_WS,
            .dout = I2S_GPIO_DOUT,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = { false, false, false },
        },
    };
    esp_err_t ret = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
    // esp_codec_dev 1.5.11 的数据接口接管时会先禁用通道；沿用组件示例先启用的时序。
    if (ret == ESP_OK) ret = i2s_channel_enable(s_tx_chan);
    if (ret != ESP_OK) {
        i2s_del_channel(s_tx_chan);
        s_tx_chan = NULL;
        ESP_LOGE(TAG, "初始化或启用 I2S 标准模式失败：%s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t es8389_sound_init(i2c_master_bus_handle_t i2c0_bus)
{
    if (s_inited) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(i2c0_bus != NULL, ESP_ERR_INVALID_ARG, TAG, "❌ I2C 总线句柄为空");

    ESP_RETURN_ON_ERROR(pa_ctrl_init(), TAG, "❌ PA GPIO 初始化失败");
    ESP_RETURN_ON_ERROR(i2s_tx_init(), TAG, "❌ I2S TX 初始化失败");

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = AUDIO_I2S_PORT,
        .tx_handle = s_tx_chan,
        .rx_handle = NULL,
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    ESP_RETURN_ON_FALSE(data_if, ESP_FAIL, TAG, "❌ 创建 I2S 数据接口失败");

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = 0,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c0_bus,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    ESP_RETURN_ON_FALSE(ctrl_if, ESP_FAIL, TAG, "❌ 创建 ES8389 控制接口失败");

    es8389_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = GPIO_NUM_NC,
        .master_mode = false,
        .use_mclk = false,
        .no_dac_ref = true,
        .hw_gain = { .pa_voltage = 5.0f, .codec_dac_voltage = 3.3f },
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec_if, ESP_FAIL, TAG, "❌ 创建 ES8389 Codec 驱动失败");

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    ESP_RETURN_ON_FALSE(s_codec, ESP_FAIL, TAG, "❌ 创建 Codec 设备句柄失败");

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .sample_rate = AUDIO_SAMPLE_RATE,
    };
    const int open_ret = esp_codec_dev_open(s_codec, &fs);
    ESP_RETURN_ON_FALSE(open_ret == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "❌ 打开 Codec 设备失败: %d", open_ret);

    const int volume_ret = esp_codec_dev_set_out_vol(s_codec, 75);
    ESP_RETURN_ON_FALSE(volume_ret == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "设置提示音音量失败：%d", volume_ret);
    s_inited = true;

    ESP_LOGI(TAG, "✅ ES8389 音频初始化完成（BCLK=%d WS=%d DOUT=%d PA=%d）",
             I2S_GPIO_BCLK, I2S_GPIO_WS, I2S_GPIO_DOUT, CODEC_PA_PIN);
    return ESP_OK;
}

esp_err_t es8389_sound_play_boot_sound(void)
{
    if (!s_inited || s_codec == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    // 生成开机提示和弦：两段清脆音调（587Hz D5 80ms + 1175Hz D6 220ms 指数衰减）
    const int total_samples = AUDIO_SAMPLE_RATE * 300 / 1000; // 300ms
    int16_t *pcm = heap_caps_malloc(total_samples * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (pcm == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const float f1 = 587.33f; // D5
    const float f2 = 1174.66f; // D6
    const int t1_samples = AUDIO_SAMPLE_RATE * 80 / 1000;

    for (int i = 0; i < total_samples; i++) {
        float sample = 0.0f;
        if (i < t1_samples) {
            float env = (float)i / (float)t1_samples;
            sample = sinf(2.0f * (float)M_PI * f1 * (float)i / (float)AUDIO_SAMPLE_RATE) * env;
        } else {
            int t2 = i - t1_samples;
            float decay = expf(-6.0f * (float)t2 / (float)(total_samples - t1_samples));
            sample = sinf(2.0f * (float)M_PI * f2 * (float)t2 / (float)AUDIO_SAMPLE_RATE) * decay;
        }
        int16_t val = (int16_t)(sample * 24000.0f);
        pcm[i * 2]     = val; // 左声道
        pcm[i * 2 + 1] = val; // 右声道
    }

    pa_ctrl_enable(true);
    vTaskDelay(pdMS_TO_TICKS(15)); // 等 PA 偏置稳定

    ESP_LOGI(TAG, "开始播放开机提示音...");
    const int write_ret = esp_codec_dev_write(s_codec, pcm, total_samples * 2 * sizeof(int16_t));
    if (write_ret != ESP_CODEC_DEV_OK) {
        pa_ctrl_enable(false);
        free(pcm);
        ESP_LOGE(TAG, "写入开机提示音失败：%d", write_ret);
        return ESP_FAIL;
    }
    vTaskDelay(pdMS_TO_TICKS(80)); // 保证 DMA 缓冲播完

    pa_ctrl_enable(false); // 提示音播毕关闭 PA，避免静止底噪
    free(pcm);

    ESP_LOGI(TAG, "✅ 开机提示音播放完成");
    return ESP_OK;
}
