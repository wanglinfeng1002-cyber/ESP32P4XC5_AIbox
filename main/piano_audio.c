// -*- coding: utf-8 -*-
// 钢琴发声引擎。
//
// 信号链：合成任务 → esp_codec_dev（ES8389，I2S slave / P4 出 MCLK）→ PA → 喇叭
//
// 为什么是实时合成而不是采样回放：51 个键各存一份钢琴采样要几 MB flash，本工程
// factory 分区只有 3M 且已用掉 850K。三阶加法合成（基频 + 2/3 次谐波，各自独立
// 指数衰减）在钢琴这种"打击式起音 + 长衰减"音色上足够像，代价只有几 KB 代码。
//
// 音色参数：
//   - 起音 3ms 线性斜坡，避免相位跳变的"咔哒"声；
//   - 基频衰减时间随音高变化（低音 3.2s → 高音 0.9s），复刻真实钢琴低音更长的特点；
//   - 高次谐波衰减更快（真实弦振动的高频损耗），所以起音明亮、尾音变暗；
//   - 抬手时切换到 90ms 快速释放，模拟制音器落下。
//
// 线程模型：LVGL 任务只往队列里丢音符事件，合成任务每帧开头排空队列，
// 音色状态完全私有于合成任务，不需要锁。

#include "piano_audio.h"

#include <math.h>
#include <string.h>

#include "driver/i2c.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"

static const char *TAG = "piano_audio";

// ==========================================================================
// 🔌 板级引脚：取自本仓库 xiaozhi-p4c5 分支 main/boards/sila-p4c5/config.h
//    （同一块板：LCD_RST=26 / BL=30 对得上），已在该分支实测出声。
// ==========================================================================
#define AUDIO_I2S_PORT        I2S_NUM_0
// ⚠️ 本板 MCLK 没有连线，ES8389 从 BCLK/LRCK 派生内部时钟，
//    所以 I2S 不能输出 MCLK，codec 也必须 use_mclk=false。
#define AUDIO_I2S_GPIO_BCLK   GPIO_NUM_12   // I2S_BCK
#define AUDIO_I2S_GPIO_WS     GPIO_NUM_10   // I2S_WS
#define AUDIO_I2S_GPIO_DOUT   GPIO_NUM_9    // I2S_DO：P4 → 功放

// ES8389 控制口挂在 GPIO7/8。触摸已经用 legacy i2c 驱动占了 I2C_NUM_0，
// 这里改用 I2C_NUM_1（P4 的 I2C 引脚可任意映射，端口号换了不影响硬件），
// 且 sdkconfig 要开 CODEC_I2C_BACKWARD_COMPATIBLE，
// 否则 esp_codec_dev 会拉起新版 i2c_master 驱动与触摸的 legacy 驱动冲突。
#define AUDIO_CODEC_I2C_PORT  I2C_NUM_1
#define AUDIO_CODEC_I2C_SDA   GPIO_NUM_7    // I2C_SDA0
#define AUDIO_CODEC_I2C_SCL   GPIO_NUM_8    // I2C_SCL0
#define AUDIO_CODEC_I2C_FREQ  400000
// PA_CTRL 高有效。与 xiaozhi 分支一致：由本文件自己控制，不交给 codec 驱动，
// 这样可以在 codec 真正 open 成功之后再开功放，避免上电"砰"的一声。
#define AUDIO_CODEC_PA_PIN    GPIO_NUM_31

// ==========================================================================
// 合成器参数
// ==========================================================================
// 16 kHz：与 xiaozhi 分支在本板实测通过的速率一致（无 MCLK 时 codec 分频最稳）。
// 本合成器最高只产生 D6(1174Hz) 的三次谐波 ≈ 3.5kHz，远低于 8kHz 奈奎斯特，
// 提高采样率对音色没有任何增益。
#define SYNTH_SAMPLE_RATE   16000
#define SYNTH_FRAMES        80      // 每次写 5ms，音符延迟上限也就是 5ms
// 触摸协议最多同帧 10 指，复音要 10 个按住音 + 刮奏/松手后的衰减尾音余量。
// 每 voice 3 谐波,16 复音在 16kHz 下 <5% 单核,放心开。
#define SYNTH_VOICES        16
#define SYNTH_PARTIALS      3
#define SINE_TABLE_BITS     10
#define SINE_TABLE_SIZE     (1 << SINE_TABLE_BITS)

#define SYNTH_TASK_STACK    4096
#define SYNTH_TASK_PRIO     6

typedef struct {
    int16_t note;       // MIDI 音号，-1 表示空闲
    bool on;
} note_msg_t;

typedef struct {
    bool active;
    bool released;
    int note;
    uint32_t phase[SYNTH_PARTIALS];
    uint32_t inc[SYNTH_PARTIALS];
    float amp[SYNTH_PARTIALS];      // 当前幅度
    float decay[SYNTH_PARTIALS];    // 每采样衰减系数
    float gate;                     // 起音斜坡 0→1
    float gate_step;
    uint32_t age;                   // 用于voice 抢占：最老的先让位
} voice_t;

static float s_sine[SINE_TABLE_SIZE];
static voice_t s_voices[SYNTH_VOICES];
static int16_t s_pcm[SYNTH_FRAMES * 2];      // 立体声交织
static QueueHandle_t s_note_queue;
static esp_codec_dev_handle_t s_codec;
static i2s_chan_handle_t s_tx_chan;
static uint32_t s_age_counter;

// 主增益压到 0.6：单音峰值 ≈0.55（响度够，codec 侧还有 70% 硬件音量），
// 10 指齐按的求和峰值交给渲染环节的三次软限幅平滑压缩，不会硬削顶。
#define SYNTH_MASTER_GAIN   0.60f
static float s_user_volume = 1.0f;

// 各次谐波的相对强度：起音明亮、尾音变暗
static const float k_partial_gain[SYNTH_PARTIALS] = {0.55f, 0.26f, 0.11f};
// 高次谐波衰减得更快（倍数越大衰减越快）
static const float k_partial_decay_scale[SYNTH_PARTIALS] = {1.0f, 2.1f, 3.4f};

static void synth_build_tables(void)
{
    for (int i = 0; i < SINE_TABLE_SIZE; ++i) {
        s_sine[i] = sinf(2.0f * (float)M_PI * (float)i / (float)SINE_TABLE_SIZE);
    }
}

// 每采样衰减系数：经过 seconds 秒衰减到 1/e
static inline float decay_factor(float seconds)
{
    return expf(-1.0f / (seconds * (float)SYNTH_SAMPLE_RATE));
}

static void voice_start(voice_t *v, int note)
{
    const float freq = 440.0f * powf(2.0f, ((float)note - 69.0f) / 12.0f);
    // 低音衰减长、高音衰减短：C2(36) 约 3.2s，D6(86) 约 0.9s
    const float base_decay = 3.2f - 2.3f * ((float)(note - 36) / 50.0f);
    const float decay_sec = base_decay < 0.7f ? 0.7f : base_decay;

    v->active = true;
    v->released = false;
    v->note = note;
    v->gate = 0.0f;
    v->gate_step = 1.0f / (0.003f * (float)SYNTH_SAMPLE_RATE);   // 3ms 起音
    v->age = ++s_age_counter;

    for (int p = 0; p < SYNTH_PARTIALS; ++p) {
        const float pf = freq * (float)(p + 1);
        // 超过奈奎斯特的谐波直接静音，避免混叠成刺耳的低频
        const bool audible = pf < (float)SYNTH_SAMPLE_RATE * 0.45f;
        v->phase[p] = 0;
        v->inc[p] = (uint32_t)((pf / (float)SYNTH_SAMPLE_RATE) * 4294967296.0f);
        v->amp[p] = audible ? k_partial_gain[p] : 0.0f;
        v->decay[p] = decay_factor(decay_sec / k_partial_decay_scale[p]);
    }
}

static void voice_release(voice_t *v)
{
    if (!v->active || v->released) {
        return;
    }
    v->released = true;
    // 制音器落下：90ms 内收干净
    const float rel = decay_factor(0.09f);
    for (int p = 0; p < SYNTH_PARTIALS; ++p) {
        v->decay[p] = rel;
    }
}

static void synth_handle_note(int note, bool on)
{
    if (on) {
        // 同音重按：直接复用该 voice 重新触发
        for (int i = 0; i < SYNTH_VOICES; ++i) {
            if (s_voices[i].active && s_voices[i].note == note && !s_voices[i].released) {
                voice_start(&s_voices[i], note);
                return;
            }
        }
        int slot = -1;
        for (int i = 0; i < SYNTH_VOICES; ++i) {
            if (!s_voices[i].active) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            // 全忙时的抢占顺序：先抢已松手的尾音（听感损失最小），
            // 都是按住音才抢最老的——10 指齐按时不会把正在按的音顶掉。
            uint32_t oldest = UINT32_MAX;
            for (int i = 0; i < SYNTH_VOICES; ++i) {
                if (s_voices[i].released && s_voices[i].age < oldest) {
                    oldest = s_voices[i].age;
                    slot = i;
                }
            }
            if (slot < 0) {
                oldest = UINT32_MAX;
                slot = 0;
                for (int i = 0; i < SYNTH_VOICES; ++i) {
                    if (s_voices[i].age < oldest) {
                        oldest = s_voices[i].age;
                        slot = i;
                    }
                }
            }
        }
        voice_start(&s_voices[slot], note);
    } else {
        for (int i = 0; i < SYNTH_VOICES; ++i) {
            if (s_voices[i].active && s_voices[i].note == note) {
                voice_release(&s_voices[i]);
            }
        }
    }
}

static void synth_render(int16_t *out, int frames)
{
    for (int n = 0; n < frames; ++n) {
        float acc = 0.0f;

        for (int i = 0; i < SYNTH_VOICES; ++i) {
            voice_t *v = &s_voices[i];
            if (!v->active) {
                continue;
            }

            if (v->gate < 1.0f) {
                v->gate += v->gate_step;
                if (v->gate > 1.0f) {
                    v->gate = 1.0f;
                }
            }

            float sum = 0.0f;
            for (int p = 0; p < SYNTH_PARTIALS; ++p) {
                v->phase[p] += v->inc[p];
                sum += s_sine[v->phase[p] >> (32 - SINE_TABLE_BITS)] * v->amp[p];
                v->amp[p] *= v->decay[p];
            }
            acc += sum * v->gate;

            // 幅度低到听不见就回收 voice，省 CPU 也腾出复音位
            if (v->amp[0] < 0.0008f && v->amp[1] < 0.0008f && v->amp[2] < 0.0008f) {
                v->active = false;
            }
        }

        // 三次软限幅：±1.5 区间平滑压到 ±1.0（边界处斜率为 0）。
        // 10 指齐按求和峰值可到 ~5.5，硬削顶是刺耳的方波毛刺，
        // 软限幅则表现为音量压缩，和弦仍然干净。
        float x = acc * SYNTH_MASTER_GAIN * s_user_volume;
        if (x > 1.5f) {
            x = 1.5f;
        } else if (x < -1.5f) {
            x = -1.5f;
        }
        x -= x * x * x * (4.0f / 27.0f);

        int32_t s = (int32_t)(x * 32767.0f);
        if (s > 32767) {
            s = 32767;
        } else if (s < -32768) {
            s = -32768;
        }
        out[n * 2] = (int16_t)s;
        out[n * 2 + 1] = (int16_t)s;
    }
}

static void synth_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "🎹 合成任务启动（%d Hz，%d 复音，每帧 %d 采样）",
             SYNTH_SAMPLE_RATE, SYNTH_VOICES, SYNTH_FRAMES);

    for (;;) {
        note_msg_t msg;
        while (xQueueReceive(s_note_queue, &msg, 0) == pdTRUE) {
            synth_handle_note(msg.note, msg.on);
        }

        synth_render(s_pcm, SYNTH_FRAMES);
        // I2S DMA 提供节拍，这里是阻塞写，不需要额外延时
        const int ret = esp_codec_dev_write(s_codec, s_pcm, sizeof(s_pcm));
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "⚠️ codec 写入失败：%d", ret);
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

static esp_err_t piano_audio_i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = SYNTH_FRAMES;
    chan_cfg.auto_clear = true;     // 欠载时补零，不要重复播放上一帧造成蜂鸣
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx_chan, NULL), TAG,
                        "❌ 创建 I2S TX 通道失败");

    const i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = SYNTH_SAMPLE_RATE,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,        // 本板 MCLK 未连线
            .bclk = AUDIO_I2S_GPIO_BCLK,
            .ws   = AUDIO_I2S_GPIO_WS,
            .dout = AUDIO_I2S_GPIO_DOUT,
            .din  = I2S_GPIO_UNUSED,        // 只放音，不占用录音脚
            .invert_flags = { false, false, false },
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx_chan, &std_cfg), TAG,
                        "❌ 配置 I2S 标准模式失败");
    // 通道的 enable 由 esp_codec_dev 数据层在 open 时负责，这里不要提前 enable
    return ESP_OK;
}

// PA_CTRL 高有效。上电先拉低，等 codec open 成功后再开，避免初始化噪声被放大成"砰"。
static esp_err_t piano_audio_pa_init(void)
{
    if (AUDIO_CODEC_PA_PIN == GPIO_NUM_NC) {
        return ESP_OK;
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << AUDIO_CODEC_PA_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "❌ 配置 PA_CTRL 失败");
    return gpio_set_level(AUDIO_CODEC_PA_PIN, 0);
}

static void piano_audio_pa_enable(bool on)
{
    if (AUDIO_CODEC_PA_PIN != GPIO_NUM_NC) {
        gpio_set_level(AUDIO_CODEC_PA_PIN, on ? 1 : 0);
    }
}

static esp_err_t piano_audio_i2c_init(void)
{
    const i2c_config_t cfg = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = AUDIO_CODEC_I2C_SDA,
        .scl_io_num = AUDIO_CODEC_I2C_SCL,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = AUDIO_CODEC_I2C_FREQ,
    };
    ESP_RETURN_ON_ERROR(i2c_param_config(AUDIO_CODEC_I2C_PORT, &cfg), TAG,
                        "❌ 配置 codec I2C 失败");
    const esp_err_t ret = i2c_driver_install(AUDIO_CODEC_I2C_PORT, I2C_MODE_MASTER, 0, 0, 0);
    if (ret == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "⚠️ codec I2C 端口 %d 已被安装，复用现有驱动", AUDIO_CODEC_I2C_PORT);
        return ESP_OK;
    }
    return ret;
}

esp_err_t piano_audio_init(void)
{
    if (s_codec) {
        return ESP_OK;
    }

    synth_build_tables();
    memset(s_voices, 0, sizeof(s_voices));

    s_note_queue = xQueueCreate(32, sizeof(note_msg_t));
    ESP_RETURN_ON_FALSE(s_note_queue, ESP_ERR_NO_MEM, TAG, "❌ 创建音符队列失败");

    ESP_RETURN_ON_ERROR(piano_audio_pa_init(), TAG, "❌ PA_CTRL 初始化失败");
    ESP_RETURN_ON_ERROR(piano_audio_i2c_init(), TAG, "❌ codec I2C 初始化失败");
    ESP_RETURN_ON_ERROR(piano_audio_i2s_init(), TAG, "❌ I2S 初始化失败");

    // 这三个 cfg 不能加 const：esp_codec_dev 的接口收的是非 const 指针
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = AUDIO_I2S_PORT,
        .tx_handle = s_tx_chan,
        .rx_handle = NULL,
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    ESP_RETURN_ON_FALSE(data_if, ESP_FAIL, TAG, "❌ 创建 I2S 数据接口失败");

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = AUDIO_CODEC_I2C_PORT,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    ESP_RETURN_ON_FALSE(ctrl_if, ESP_FAIL, TAG,
                        "❌ 创建 ES8389 控制接口失败（I2C%d 地址 0x%02X 无应答？）",
                        AUDIO_CODEC_I2C_PORT, ES8389_CODEC_DEFAULT_ADDR);

    es8389_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,   // 只放音，不占用录音通道
        .pa_pin = GPIO_NUM_NC,                       // PA 由本文件在 open 成功后自己拉高
        .master_mode = false,                        // P4 出 BCLK/LRCK，codec 作从机
        .use_mclk = false,                           // 本板 MCLK 未连线
        .no_dac_ref = true,                          // 不做 AEC 回采
        .hw_gain = { .pa_voltage = 5.0f, .codec_dac_voltage = 3.3f },
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec_if, ESP_FAIL, TAG, "❌ 创建 ES8389 codec 失败");

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    ESP_RETURN_ON_FALSE(s_codec, ESP_FAIL, TAG, "❌ 创建 codec 设备失败");

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .sample_rate = SYNTH_SAMPLE_RATE,
    };
    const int open_ret = esp_codec_dev_open(s_codec, &fs);
    ESP_RETURN_ON_FALSE(open_ret == ESP_CODEC_DEV_OK, ESP_FAIL, TAG,
                        "❌ 打开 codec 失败：%d", open_ret);
    esp_codec_dev_set_out_vol(s_codec, 70);

    const BaseType_t ok = xTaskCreate(synth_task, "piano_synth", SYNTH_TASK_STACK,
                                      NULL, SYNTH_TASK_PRIO, NULL);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "❌ 创建合成任务失败");

    piano_audio_pa_enable(true);
    ESP_LOGI(TAG, "✅ ES8389 钢琴发声就绪（%d Hz，I2S%d BCLK=%d WS=%d DOUT=%d 无MCLK，I2C%d 0x%02X，PA=GPIO%d）",
             SYNTH_SAMPLE_RATE, AUDIO_I2S_PORT, AUDIO_I2S_GPIO_BCLK,
             AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT,
             AUDIO_CODEC_I2C_PORT, ES8389_CODEC_DEFAULT_ADDR, AUDIO_CODEC_PA_PIN);
    return ESP_OK;
}

void piano_audio_note_on(int midi_note)
{
    if (!s_note_queue) {
        return;
    }
    const note_msg_t msg = { .note = (int16_t)midi_note, .on = true };
    xQueueSend(s_note_queue, &msg, 0);
}

void piano_audio_note_off(int midi_note)
{
    if (!s_note_queue) {
        return;
    }
    const note_msg_t msg = { .note = (int16_t)midi_note, .on = false };
    xQueueSend(s_note_queue, &msg, 0);
}

void piano_audio_set_volume(int percent)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    s_user_volume = (float)percent / 100.0f;
}
