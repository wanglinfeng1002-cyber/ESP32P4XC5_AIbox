// -*- coding: utf-8 -*-
#include "slia_audio_es8389/es8389_audio_codec.h"

#include <cassert>
#include <cstring>
#include <inttypes.h>

#include <esp_log.h>
#include <esp_timer.h>

static const char TAG[] = "Es8389AudioCodec";

// 实时音频诊断（峰值统计等）只在日志级别达到 DEBUG 时才计算，
// 避免在播放热路径上为永远不会打印的日志做全缓冲扫描。
static inline bool DiagnosticsEnabled() {
    return esp_log_level_get(TAG) >= ESP_LOG_DEBUG;
}

// 轻量计时累加器：聚合若干次调用的耗时，按窗口周期性打印 avg/max，
// 用于逐步定位音频热路径瓶颈。仅在 DEBUG 级别下被调用，生产路径零开销。
struct TimingStat {
    int64_t count = 0;
    int64_t total_us = 0;
    int64_t max_us = 0;
    void Add(int64_t us) {
        count++;
        total_us += us;
        if (us > max_us) {
            max_us = us;
        }
    }
    void LogAndReset(const char* tag, const char* name, int64_t window, int samples, int channels) {
        if (count < window) {
            return;
        }
        // 注意：newlib nano 格式化不支持 %lld（64-bit），统一转成 long 用 %ld，避免 printf 崩溃。
        ESP_LOGD(tag, "%s 耗时：avg=%ldus max=%ldus / %ld 次（每次 %d 样本 %d 声道）",
                 name, (long)(total_us / count), (long)max_us, (long)count, samples, channels);
        count = 0;
        total_us = 0;
        max_us = 0;
    }
};

// 计时窗口：Read/Write 每 10ms 帧调用一次，500 次约 5 秒打印一行。
static constexpr int64_t kTimingWindow = 500;

static constexpr bool kEnableSoftwareAecReference = false;
static constexpr int kSoftwareAecReferenceDelayMs = 120;
static constexpr int kSoftwareAecReferenceBufferMs = 1000;
static constexpr int kSoftwareAecReferenceIdleMs = 500;
static constexpr int kEs8389AdcResetReg = 0x31;
static constexpr int kEs8389Dac2Adc2MixOn = 1 << 6;
static constexpr int64_t kAecReferenceWarningIntervalUs = 10 * 1000 * 1000;
// "最近一帧输出"的有效期：50ms（约几帧）。超过则认为此刻并未播放，参考为零属正常。
static constexpr int64_t kAecRecentOutputUs = 50 * 1000;

Es8389AudioCodec::Es8389AudioCodec(void* i2c_master_handle, i2c_port_t i2c_port,
    int input_sample_rate, int output_sample_rate,
    gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
    gpio_num_t pa_pin, uint8_t es8389_addr, bool use_mclk, bool input_reference) {
    duplex_ = true;
    input_reference_ = input_reference;
    input_channels_ = input_reference_ ? 2 : 1;
    output_channels_ = 2;
    software_aec_reference_enabled_ = input_reference_ && kEnableSoftwareAecReference;
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    // 开启设备端 AEC 时降低模拟麦克风 PGA 增益（40 -> 18，即 36.5dB -> 18.5dB），
    // 防止扬声器播放期间麦克风 ADC 饱和削顶（实测 21.5dB 在响亮音节仍偶发触顶 32767，
    // 降至 18.5dB 可留出充足线性余量，保证线性 AEC 与双讲检测不被方波失真破坏）。
    // 近端人声由 AFE 输出后的 afe_linear_gain 在线性 AEC 之后补足增益。
    input_gain_ = input_reference_ ? 18.0f : 40.0f;
    pa_pin_ = pa_pin;
    if (software_aec_reference_enabled_) {
        aec_reference_delay_samples_ = input_sample_rate_ * kSoftwareAecReferenceDelayMs / 1000;
        aec_reference_buffer_.assign(input_sample_rate_ * kSoftwareAecReferenceBufferMs / 1000, 0);
    }
    ConfigurePowerAmp();
    CreateDuplexChannels(mclk, bclk, ws, dout, din);

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    assert(data_if_ != nullptr);

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = i2c_port,
        .addr = es8389_addr,
        .bus_handle = i2c_master_handle,
    };
    ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(ctrl_if_ != nullptr);

    gpio_if_ = audio_codec_new_gpio();
    assert(gpio_if_ != nullptr);

    es8389_codec_cfg_t es8389_cfg = {};
    es8389_cfg.ctrl_if = ctrl_if_;
    es8389_cfg.gpio_if = gpio_if_;
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    es8389_cfg.pa_pin = GPIO_NUM_NC;
    es8389_cfg.pa_reverted = false;
    es8389_cfg.master_mode = false;
    es8389_cfg.use_mclk = use_mclk;
    es8389_cfg.digital_mic = false;
    es8389_cfg.invert_mclk = false;
    es8389_cfg.invert_sclk = false;
    es8389_cfg.no_dac_ref = false;
    es8389_cfg.hw_gain.pa_voltage = 5.0;
    es8389_cfg.hw_gain.codec_dac_voltage = 3.3;
    codec_if_ = es8389_codec_new(&es8389_cfg);
    assert(codec_if_ != nullptr);

    esp_codec_dev_cfg_t outdev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if_,
        .data_if = data_if_,
    };
    output_dev_ = esp_codec_dev_new(&outdev_cfg);
    assert(output_dev_ != nullptr);

    esp_codec_dev_cfg_t indev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = codec_if_,
        .data_if = data_if_,
    };
    input_dev_ = esp_codec_dev_new(&indev_cfg);
    assert(input_dev_ != nullptr);
    esp_codec_set_disable_when_closed(output_dev_, false);
    esp_codec_set_disable_when_closed(input_dev_, false);
    PatchHardwareAecReference("初始化");
    ESP_LOGI(TAG, "ES8389 codec 初始化完成：从模式，%s MCLK，输出=%d 声道，输入=%d 声道，AEC参考=%s",
             use_mclk ? "使用" : "不使用", output_channels_, input_channels_, input_reference_ ? "开启" : "关闭");
    if (input_reference_) {
        ESP_LOGI(TAG, "ES8389 AEC参考模式：优先使用硬件DAC2到ADC2回采，软件参考覆盖=%s",
                 software_aec_reference_enabled_ ? "开启" : "关闭");
        if (software_aec_reference_enabled_) {
            ESP_LOGI(TAG, "ES8389 软件AEC参考已准备：延迟=%d ms，缓冲=%d ms",
                     kSoftwareAecReferenceDelayMs, kSoftwareAecReferenceBufferMs);
        }
    }
}

Es8389AudioCodec::~Es8389AudioCodec() {
    ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
    esp_codec_dev_delete(output_dev_);
    ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    esp_codec_dev_delete(input_dev_);

    audio_codec_delete_codec_if(codec_if_);
    audio_codec_delete_ctrl_if(ctrl_if_);
    audio_codec_delete_gpio_if(gpio_if_);
    audio_codec_delete_data_if(data_if_);
}

void Es8389AudioCodec::ConfigurePowerAmp() {
    if (pa_pin_ == GPIO_NUM_NC) {
        return;
    }
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << pa_pin_,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    ESP_ERROR_CHECK(gpio_set_level(pa_pin_, 0));
    ESP_LOGI(TAG, "PA_CTRL GPIO%d 已配置为输出并默认拉低", pa_pin_);
}

void Es8389AudioCodec::CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws,
                                            gpio_num_t dout, gpio_num_t din) {
    assert(input_sample_rate_ == output_sample_rate_);

    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_));

    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = (uint32_t)output_sample_rate_,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
#ifdef I2S_HW_VERSION_2
            .ext_clk_freq_hz = 0,
#endif
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false
        },
        .gpio_cfg = {
            .mclk = mclk,
            .bclk = bclk,
            .ws = ws,
            .dout = dout,
            .din = din,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle_));
    ESP_ERROR_CHECK(i2s_channel_enable(rx_handle_));
    ESP_LOGI(TAG, "ES8389 双工 I2S 通道已创建：MCLK=%d BCLK=%d WS=%d DOUT=%d DIN=%d，采样率=%d",
             mclk, bclk, ws, dout, din, output_sample_rate_);
}

void Es8389AudioCodec::PatchHardwareAecReference(const char* stage) {
    if (!input_reference_ || input_dev_ == nullptr) {
        return;
    }

    int reg31 = 0;
    int ret = esp_codec_dev_read_reg(input_dev_, kEs8389AdcResetReg, &reg31);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "ES8389 AEC硬件参考%s：读取寄存器0x31失败，错误码=%d",
                 stage != nullptr ? stage : "修正", ret);
        return;
    }

    const int patched = reg31 | kEs8389Dac2Adc2MixOn;
    if (patched != reg31) {
        ret = esp_codec_dev_write_reg(input_dev_, kEs8389AdcResetReg, patched);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "ES8389 AEC硬件参考%s：写入寄存器0x31失败，0x%02X->0x%02X，错误码=%d",
                     stage != nullptr ? stage : "修正", reg31 & 0xFF, patched & 0xFF, ret);
            return;
        }
    }

    int verify = 0, reg23 = 0, regf0 = 0, reg72 = 0, reg73 = 0;
    ret = esp_codec_dev_read_reg(input_dev_, kEs8389AdcResetReg, &verify);
    esp_codec_dev_read_reg(input_dev_, 0x23, &reg23);
    esp_codec_dev_read_reg(input_dev_, 0xF0, &regf0);
    esp_codec_dev_read_reg(input_dev_, 0x72, &reg72);
    esp_codec_dev_read_reg(input_dev_, 0x73, &reg73);
    if (ret == ESP_CODEC_DEV_OK) {
        ESP_LOGD(TAG, "ES8389 AEC参考寄存器(%s)：0x31=0x%02X(原0x%02X) 0x23=0x%02X 0xF0=0x%02X 0x72=0x%02X 0x73=0x%02X",
                 stage != nullptr ? stage : "修正", verify & 0xFF, reg31 & 0xFF,
                 reg23 & 0xFF, regf0 & 0xFF, reg72 & 0xFF, reg73 & 0xFF);
    } else {
        ESP_LOGW(TAG, "ES8389 AEC硬件参考%s：回读寄存器0x31失败，错误码=%d",
                 stage != nullptr ? stage : "修正", ret);
    }
}

void Es8389AudioCodec::SetOutputVolume(int volume) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, volume));
    AudioCodec::SetOutputVolume(volume);
}

void Es8389AudioCodec::EnableInput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == input_enabled_) {
        return;
    }
    if (enable) {
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = (uint8_t)input_channels_,
            .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
            .sample_rate = (uint32_t)input_sample_rate_,
            .mclk_multiple = 0,
        };
        if (input_reference_) {
            fs.channel_mask |= ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
        }
        ESP_ERROR_CHECK(esp_codec_dev_open(input_dev_, &fs));
        PatchHardwareAecReference("输入打开后");
        if (input_reference_) {
            // 麦克风通道用麦克风增益；参考通道（DAC2->ADC2 回采）断开模拟输入多路选择器（REG0x73=0x00）：
            // esp_codec_dev 默认把 ADCR 接到 ES8389_ADC_INSEL_R_DIFF_MIC2N2P（含 MIC1P），
            // 实测会导致 8~10% 的近端人声直接串入 AEC 参考通道，双讲时被 AEC 误当作回声抵消。
            // 写 0x73=0x00 断开模拟麦串扰，保留 0x31=0x40 数字/内部 DAC2->ADC2 回采，
            // 并给 ADCR 数字音量 0x28 衰减 5dB（191->181）彻底防止参考通道触顶 32767。
            ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), input_gain_));
            ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1), reference_gain_));
            esp_codec_dev_write_reg(input_dev_, 0x73, 0x00);
            esp_codec_dev_write_reg(input_dev_, 0x28, 181);
        } else {
            ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(input_dev_, input_gain_));
        }
        input_log_count_ = 0;
        last_aec_warning_us_ = 0;
        ESP_LOGD(TAG, "ES8389 输入已打开：%d Hz，%d 声道，麦克风增益=%.1f，参考增益=%.1f，AEC参考=%s",
                 input_sample_rate_, input_channels_, input_gain_, reference_gain_, input_reference_ ? "开启" : "关闭");
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
        ESP_LOGD(TAG, "ES8389 输入已关闭");
    }
    AudioCodec::EnableInput(enable);
}

void Es8389AudioCodec::EnableOutput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == output_enabled_) {
        return;
    }
    if (enable) {
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = (uint8_t)output_channels_,
            .channel_mask = 0,
            .sample_rate = (uint32_t)output_sample_rate_,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(output_dev_, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, output_volume_));
        if (pa_pin_ != GPIO_NUM_NC) {
            gpio_set_level(pa_pin_, 1);
        }
        ESP_LOGD(TAG, "ES8389 输出已打开：%d Hz，%d 声道，PA_CTRL 已拉高", output_sample_rate_, output_channels_);
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
        if (pa_pin_ != GPIO_NUM_NC) {
            gpio_set_level(pa_pin_, 0);
        }
        ESP_LOGD(TAG, "ES8389 输出已关闭，PA_CTRL 已拉低");
    }
    AudioCodec::EnableOutput(enable);
}

void Es8389AudioCodec::UpdateOutputPeak(int32_t peak) {
    int32_t previous = output_peak_window_.load(std::memory_order_relaxed);
    while (peak > previous &&
           !output_peak_window_.compare_exchange_weak(previous, peak, std::memory_order_relaxed)) {
    }
    output_write_window_.fetch_add(1, std::memory_order_relaxed);
}

void Es8389AudioCodec::PushSoftwareAecReference(const int16_t* data, int samples) {
    if (!input_reference_ || !software_aec_reference_enabled_ || data == nullptr || samples <= 0 ||
        aec_reference_buffer_.empty()) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(aec_reference_mutex_);
        for (int i = 0; i < samples; i++) {
            aec_reference_buffer_[aec_reference_write_pos_] = data[i];
            aec_reference_write_pos_++;
            if (aec_reference_write_pos_ >= aec_reference_buffer_.size()) {
                aec_reference_write_pos_ = 0;
            }
            aec_reference_total_written_++;
        }
    }
    aec_reference_last_write_us_.store(esp_timer_get_time(), std::memory_order_relaxed);
}

void Es8389AudioCodec::FillSoftwareAecReference(int16_t* dest, int samples) {
    if (!input_reference_ || !software_aec_reference_enabled_ || dest == nullptr || samples <= 0 ||
        input_channels_ < 2 || aec_reference_buffer_.empty()) {
        return;
    }

    const int frames = samples / input_channels_;
    if (frames <= 0) {
        return;
    }

    const int64_t last_write_us = aec_reference_last_write_us_.load(std::memory_order_relaxed);
    const int64_t now_us = esp_timer_get_time();
    const bool output_recent = last_write_us > 0 &&
        (now_us - last_write_us) <= (kSoftwareAecReferenceDelayMs + kSoftwareAecReferenceIdleMs) * 1000;

    std::lock_guard<std::mutex> lock(aec_reference_mutex_);
    if (!output_recent || aec_reference_total_written_ <= aec_reference_delay_samples_ + (uint32_t)frames) {
        for (int i = 0; i < frames; i++) {
            dest[i * input_channels_ + 1] = 0;
        }
        return;
    }

    uint64_t start = aec_reference_total_written_ - aec_reference_delay_samples_ - frames;
    const uint64_t oldest_available = aec_reference_total_written_ > aec_reference_buffer_.size()
        ? aec_reference_total_written_ - aec_reference_buffer_.size()
        : 0;
    if (start < oldest_available) {
        start = oldest_available;
    }

    for (int i = 0; i < frames; i++) {
        const uint32_t index = (uint32_t)((start + i) % aec_reference_buffer_.size());
        dest[i * input_channels_ + 1] = aec_reference_buffer_[index];
    }
}

int Es8389AudioCodec::Read(int16_t* dest, int samples) {
    if (input_enabled_) {
        const bool diag = DiagnosticsEnabled();
        const int64_t t0 = diag ? esp_timer_get_time() : 0;
        int ret = esp_codec_dev_read(input_dev_, (void*)dest, samples * sizeof(int16_t));
        if (ret != ESP_CODEC_DEV_OK) {
            // 读失败时清零并返回 0，让上层把这帧当作"无数据"丢弃，
            // 避免把陈旧/脏数据当成正常帧喂进 AEC 扰动回声估计。
            if (dest != nullptr && samples > 0) {
                memset(dest, 0, samples * sizeof(int16_t));
            }
            ESP_LOGD(TAG, "ES8389 读取失败，丢弃当前帧：错误码=%d", ret);
            return 0;
        }
        if (diag) {
            static TimingStat s_read_stat;
            s_read_stat.Add(esp_timer_get_time() - t0);
            s_read_stat.LogAndReset(TAG, "ES8389 codec_read", kTimingWindow, samples, input_channels_);
        }
        FillSoftwareAecReference(dest, samples);
        if (diag && (input_log_count_++ % 100) == 0 && dest != nullptr && samples > 0) {
            int32_t peak = 0;
            int32_t ref_peak = 0;
            int32_t out_peak = output_peak_window_.exchange(0, std::memory_order_relaxed);
            uint32_t out_writes = output_write_window_.exchange(0, std::memory_order_relaxed);
            int mic_samples = 0;
            for (int i = 0; i < samples; i += input_channels_) {
                int32_t v = dest[i];
                int32_t abs_v = v >= 0 ? v : -v;
                if (abs_v > peak) {
                    peak = abs_v;
                }
                if (input_reference_ && i + 1 < samples) {
                    int32_t ref = dest[i + 1];
                    int32_t abs_ref = ref >= 0 ? ref : -ref;
                    if (abs_ref > ref_peak) {
                        ref_peak = abs_ref;
                    }
                }
                mic_samples++;
            }
            if (input_reference_) {
                // out_peak/out_writes 是整窗口(~1s)统计，仅作输出活跃度参考；
                // 真正判断参考是否失效要用"同时刻"对齐：最近一帧的瞬时输出峰值 recent_out。
                const int64_t now_us = esp_timer_get_time();
                const int32_t recent_out = last_output_peak_.load(std::memory_order_relaxed);
                const int64_t recent_out_us = last_output_write_us_.load(std::memory_order_relaxed);
                const bool output_active_now = recent_out_us != 0 &&
                    (now_us - recent_out_us) < kAecRecentOutputUs;
                ESP_LOGD(TAG, "ES8389 AEC诊断：samples=%d channels=%d mic_peak=%" PRId32
                         " ref_peak=%" PRId32 " recent_out=%" PRId32 " win_out_peak=%" PRId32 " out_writes=%" PRIu32,
                         mic_samples, input_channels_, peak, ref_peak, recent_out, out_peak, out_writes);
                // 仅当"此刻正在播放且输出够大"但参考却近乎为零，才是真正的回采失效。
                // 老逻辑用窗口最大 out_peak 比瞬时 ref_peak，播放刚结束/空闲时必然误报。
                if (output_active_now && recent_out > 1000 && ref_peak < 100) {
                    if (last_aec_warning_us_ == 0 || now_us - last_aec_warning_us_ >= kAecReferenceWarningIntervalUs) {
                        last_aec_warning_us_ = now_us;
                        ESP_LOGD(TAG, "ES8389 AEC参考异常：recent_out=%" PRId32 " ref_peak=%" PRId32
                                 "，请检查0x31硬件回采和声道配置",
                                 recent_out, ref_peak);
                    }
                }
            } else {
                ESP_LOGD(TAG, "ES8389 麦克风输入：samples=%d channels=%d peak=%" PRId32
                         " out_peak=%" PRId32 " out_writes=%" PRIu32,
                         mic_samples, input_channels_, peak, out_peak, out_writes);
            }
        }
    }
    return samples;
}

int Es8389AudioCodec::Write(const int16_t* data, int samples) {
    if (output_enabled_ && output_dev_ != nullptr && data != nullptr) {
        const bool diag = DiagnosticsEnabled();
        const int64_t t0 = diag ? esp_timer_get_time() : 0;
        // 输出峰值仅供 DEBUG 诊断使用：非 DEBUG 级别下跳过整帧扫描，省掉播放热路径开销。
        if (diag) {
            int32_t peak = 0;
            for (int i = 0; i < samples; i++) {
                int32_t v = data[i];
                int32_t abs_v = v >= 0 ? v : -v;
                if (abs_v > peak) {
                    peak = abs_v;
                }
            }
            UpdateOutputPeak(peak);
            // 记录"本帧"瞬时输出峰值与时间戳，供 Read() 做同时刻参考对齐判断。
            last_output_peak_.store(peak, std::memory_order_relaxed);
            last_output_write_us_.store(t0, std::memory_order_relaxed);
        }
        PushSoftwareAecReference(data, samples);
        if (output_channels_ == 2) {
            output_stereo_buffer_.resize(samples * 2);
            for (int i = 0; i < samples; i++) {
                output_stereo_buffer_[i * 2] = data[i];
                output_stereo_buffer_[i * 2 + 1] = data[i];
            }
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(output_dev_, output_stereo_buffer_.data(),
                                                              output_stereo_buffer_.size() * sizeof(int16_t)));
        } else {
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(output_dev_, (void*)data, samples * sizeof(int16_t)));
        }
        if (diag) {
            static TimingStat s_write_stat;
            s_write_stat.Add(esp_timer_get_time() - t0);
            s_write_stat.LogAndReset(TAG, "ES8389 output_write", kTimingWindow, samples, output_channels_);
        }
    }
    return samples;
}
