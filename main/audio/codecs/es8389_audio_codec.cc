#include "es8389_audio_codec.h"

#include <esp_log.h>
#include <inttypes.h>

static const char TAG[] = "Es8389AudioCodec";

Es8389AudioCodec::Es8389AudioCodec(void* i2c_master_handle, i2c_port_t i2c_port, int input_sample_rate, int output_sample_rate,
    gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
    gpio_num_t pa_pin, uint8_t es8389_addr, bool use_mclk, bool input_reference) {
    duplex_ = true; // 是否双工
    input_reference_ = input_reference; // 是否使用参考输入，实现回声消除
    input_channels_ = input_reference_ ? 2 : 1; // 输入通道数
    output_channels_ = 2; // ES8389 DAC 按左右声道输出，单声道 PCM 在 Write 中复制
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    input_gain_ = 40;
    pa_pin_ = pa_pin;
    ConfigurePowerAmp();
    CreateDuplexChannels(mclk, bclk, ws, dout, din);

    // Do initialize of related interface: data_if, ctrl_if and gpio_if
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    assert(data_if_ != NULL);

    // Output
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = i2c_port,
        .addr = es8389_addr,
        .bus_handle = i2c_master_handle,
    };
    ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(ctrl_if_ != NULL);

    gpio_if_ = audio_codec_new_gpio();
    assert(gpio_if_ != NULL);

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
    es8389_cfg.no_dac_ref = false; // 录双声道时右声道填入 DAC 回放参考，供 AEC 使用
    es8389_cfg.hw_gain.pa_voltage = 5.0;
    es8389_cfg.hw_gain.codec_dac_voltage = 3.3;
    codec_if_ = es8389_codec_new(&es8389_cfg);

    assert(codec_if_ != NULL);

    esp_codec_dev_cfg_t outdev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if_,
        .data_if = data_if_,
    };
    output_dev_ = esp_codec_dev_new(&outdev_cfg);
    assert(output_dev_ != NULL);

    esp_codec_dev_cfg_t indev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = codec_if_,
        .data_if = data_if_,
    };
    input_dev_ = esp_codec_dev_new(&indev_cfg);
    assert(input_dev_ != NULL);
    esp_codec_set_disable_when_closed(output_dev_, false);
    esp_codec_set_disable_when_closed(input_dev_, false);
    ESP_LOGI(TAG, "ES8389 codec 初始化完成：从模式，%s MCLK，输出=%d 声道，输入=%d 声道，AEC参考=%s",
             use_mclk ? "使用" : "不使用", output_channels_, input_channels_, input_reference_ ? "开启" : "关闭");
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

void Es8389AudioCodec::CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din) {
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
#ifdef   I2S_HW_VERSION_2    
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

void Es8389AudioCodec::SetOutputVolume(int volume) {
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
        if (input_reference_) {
            ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), input_gain_));
        } else {
            ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(input_dev_, input_gain_));
        }
        input_log_count_ = 0;
        ESP_LOGI(TAG, "ES8389 输入已打开：%d Hz，%d 声道，增益=%.1f，AEC参考=%s",
                 input_sample_rate_, input_channels_, input_gain_, input_reference_ ? "开启" : "关闭");
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
        ESP_LOGI(TAG, "ES8389 输入已关闭");
    }
    AudioCodec::EnableInput(enable);
}

void Es8389AudioCodec::EnableOutput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == output_enabled_) {
        return;
    }
    if (enable) {
        // Xiaozhi 解码输出为单声道，Write 中复制为 ES8389 DAC 使用的双声道数据。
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
        ESP_LOGI(TAG, "ES8389 输出已打开：%d Hz，%d 声道，PA_CTRL 已拉高", output_sample_rate_, output_channels_);
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
        if (pa_pin_ != GPIO_NUM_NC) {
            gpio_set_level(pa_pin_, 0);
        }
        ESP_LOGI(TAG, "ES8389 输出已关闭，PA_CTRL 已拉低");
    }
    AudioCodec::EnableOutput(enable);
}

int Es8389AudioCodec::Read(int16_t* dest, int samples) {
    if (input_enabled_) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_read(input_dev_, (void*)dest, samples * sizeof(int16_t)));
        if ((input_log_count_++ % 100) == 0 && dest != nullptr && samples > 0) {
            int32_t peak = 0;
            int32_t ref_peak = 0;
            int64_t sum = 0;
            int64_t ref_sum = 0;
            int mic_samples = 0;
            for (int i = 0; i < samples; i += input_channels_) {
                int32_t v = dest[i];
                int32_t abs_v = v >= 0 ? v : -v;
                if (abs_v > peak) {
                    peak = abs_v;
                }
                sum += v;
                if (input_reference_ && i + 1 < samples) {
                    int32_t ref = dest[i + 1];
                    int32_t abs_ref = ref >= 0 ? ref : -ref;
                    if (abs_ref > ref_peak) {
                        ref_peak = abs_ref;
                    }
                    ref_sum += ref;
                }
                mic_samples++;
            }
            if (input_reference_) {
                ESP_LOGI(TAG, "ES8389 麦克风输入：samples=%d channels=%d mic_peak=%" PRId32 " mic_dc=%" PRId32
                         " ref_peak=%" PRId32 " ref_dc=%" PRId32,
                         mic_samples, input_channels_, peak, static_cast<int32_t>(sum / mic_samples),
                         ref_peak, static_cast<int32_t>(ref_sum / mic_samples));
            } else {
                ESP_LOGI(TAG, "ES8389 麦克风输入：samples=%d channels=%d peak=%" PRId32 " dc=%" PRId32,
                         mic_samples, input_channels_, peak, static_cast<int32_t>(sum / mic_samples));
            }
        }
    }
    return samples;
}

int Es8389AudioCodec::Write(const int16_t* data, int samples) {
    if (output_enabled_ && output_dev_ != nullptr && data != nullptr) {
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
    }
    return samples;
}
