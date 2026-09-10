// -*- coding: utf-8 -*-
#pragma once

#include "audio_codec.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include <driver/gpio.h>
#include <driver/i2c.h>
#include <esp_codec_dev.h>
#include <esp_codec_dev_defaults.h>

class Es8389AudioCodec : public AudioCodec {
private:
    const audio_codec_data_if_t* data_if_ = nullptr;
    const audio_codec_ctrl_if_t* ctrl_if_ = nullptr;
    const audio_codec_if_t* codec_if_ = nullptr;
    const audio_codec_gpio_if_t* gpio_if_ = nullptr;

    esp_codec_dev_handle_t output_dev_ = nullptr;
    esp_codec_dev_handle_t input_dev_ = nullptr;
    gpio_num_t pa_pin_ = GPIO_NUM_NC;
    std::mutex data_if_mutex_;
    std::mutex aec_reference_mutex_;
    std::vector<int16_t> output_stereo_buffer_;
    std::vector<int16_t> aec_reference_buffer_;
    uint32_t aec_reference_write_pos_ = 0;
    uint32_t aec_reference_delay_samples_ = 0;
    uint64_t aec_reference_total_written_ = 0;
    uint32_t input_log_count_ = 0;
    int64_t last_aec_warning_us_ = 0;
    // 参考通道（DAC2->ADC2 硬件回采）的独立增益，单位 dB。
    // 回采是电气环路而非声学拾音，默认 0dB 避免参考信号过大削顶。
    // 如实测 ref_peak 长期偏低、AEC 欠收敛，可上调此值。
    float reference_gain_ = 0.0f;
    bool software_aec_reference_enabled_ = false;
    std::atomic<int32_t> output_peak_window_{0};
    std::atomic<uint32_t> output_write_window_{0};
    std::atomic<int64_t> aec_reference_last_write_us_{0};
    // 最近一帧输出的峰值与时间戳，用于和 ref_peak 做"同时刻"对齐比较。
    // 注意：output_peak_window_ 是整窗口(~1s)最大值，不能直接和瞬时 ref_peak 比，否则误报。
    std::atomic<int32_t> last_output_peak_{0};
    std::atomic<int64_t> last_output_write_us_{0};

    void CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din);
    void ConfigurePowerAmp();
    void PatchHardwareAecReference(const char* stage);
    void UpdateOutputPeak(int32_t peak);
    void PushSoftwareAecReference(const int16_t* data, int samples);
    void FillSoftwareAecReference(int16_t* dest, int samples);

    virtual int Read(int16_t* dest, int samples) override;
    virtual int Write(const int16_t* data, int samples) override;

public:
    Es8389AudioCodec(void* i2c_master_handle, i2c_port_t i2c_port, int input_sample_rate, int output_sample_rate,
        gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
        gpio_num_t pa_pin, uint8_t es8389_addr, bool use_mclk = true, bool input_reference = false);
    virtual ~Es8389AudioCodec();

    virtual void SetOutputVolume(int volume) override;
    virtual void EnableInput(bool enable) override;
    virtual void EnableOutput(bool enable) override;
};
