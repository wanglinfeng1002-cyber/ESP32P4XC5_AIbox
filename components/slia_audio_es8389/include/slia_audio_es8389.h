// -*- coding: utf-8 -*-
#pragma once

#include <cstddef>
#include <cstdint>

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/i2s_std.h>
#include <esp_codec_dev.h>
#include <esp_codec_dev_defaults.h>
#include <esp_err.h>

struct SliaAudioEs8389Config {
    i2c_port_t i2c_port = I2C_NUM_0;
    i2s_port_t i2s_port = I2S_NUM_0;
    gpio_num_t i2c_sda = GPIO_NUM_NC;
    gpio_num_t i2c_scl = GPIO_NUM_NC;
    gpio_num_t i2s_mclk = GPIO_NUM_NC;
    gpio_num_t i2s_bclk = GPIO_NUM_NC;
    gpio_num_t i2s_ws = GPIO_NUM_NC;
    gpio_num_t i2s_dout = GPIO_NUM_NC;
    gpio_num_t i2s_din = GPIO_NUM_NC;
    gpio_num_t pa_ctrl = GPIO_NUM_NC;
    uint32_t output_sample_rate_hz = 48000;
    uint32_t input_sample_rate_hz = 16000;
    int input_channels = 1;
    int output_channels = 2;
    int output_volume = 90;
    float input_gain = 40.0f;
    uint8_t codec_addr = ES8389_CODEC_DEFAULT_ADDR;
    bool enable_output = false;
    bool enable_input = true;
    bool enable_aec_reference = false;
    bool scan_i2c = true;
    bool dump_registers = true;
};

struct SliaAudioEs8389PcmStats {
    int32_t peak = 0;
    float rms = 0.0f;
    float dc = 0.0f;
};

using SliaAudioEs8389RecordProgressCallback = void (*)(size_t recorded_samples,
                                                       size_t total_samples,
                                                       const SliaAudioEs8389PcmStats& stats,
                                                       void* user_ctx);

using SliaAudioEs8389PlaybackProgressCallback = void (*)(size_t played_samples,
                                                         size_t total_samples,
                                                         void* user_ctx);

class SliaAudioEs8389 {
public:
    SliaAudioEs8389() = default;
    ~SliaAudioEs8389();

    esp_err_t Init(const SliaAudioEs8389Config& config);
    esp_err_t SetPowerAmp(bool enable);
    esp_err_t Write(const void* data, size_t bytes);
    esp_err_t Read(void* data, size_t bytes);
    esp_err_t DrainInput(size_t frame_samples, int frames_to_drop = 2);
    esp_err_t RecordMono(int16_t* buffer,
                         size_t total_samples,
                         size_t frame_samples,
                         SliaAudioEs8389RecordProgressCallback progress_cb = nullptr,
                         void* user_ctx = nullptr,
                         int drain_frames = 2);
    esp_err_t PlayMonoAsStereo(const int16_t* buffer,
                               size_t total_samples,
                               size_t frame_samples,
                               SliaAudioEs8389PlaybackProgressCallback progress_cb = nullptr,
                               void* user_ctx = nullptr,
                               bool auto_power_amp = true);

    static SliaAudioEs8389PcmStats CalculateStats(const int16_t* pcm, size_t sample_count);
    static int16_t* AllocatePcmBuffer(size_t total_samples, bool prefer_psram = true);
    static void FreePcmBuffer(int16_t* buffer);

    esp_codec_dev_handle_t output_device() const { return output_dev_; }
    esp_codec_dev_handle_t input_device() const { return input_dev_; }

private:
    esp_err_t ConfigurePaPin();
    esp_err_t CreateCodecI2cBus();
    esp_err_t ScanCodecI2cBus();
    esp_err_t CreateI2sChannels();
    esp_err_t CreateEs8389Codec();
    esp_err_t OpenOutput();
    esp_err_t OpenInput();
    esp_err_t PatchHardwareAecReference(const char* stage);
    void DumpEs8389KeyRegs();

    SliaAudioEs8389Config config_ = {};
    bool initialized_ = false;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2s_chan_handle_t i2s_tx_ = nullptr;
    i2s_chan_handle_t i2s_rx_ = nullptr;
    const audio_codec_ctrl_if_t* ctrl_if_ = nullptr;
    const audio_codec_data_if_t* data_if_ = nullptr;
    const audio_codec_gpio_if_t* gpio_if_ = nullptr;
    const audio_codec_if_t* codec_if_ = nullptr;
    esp_codec_dev_handle_t output_dev_ = nullptr;
    esp_codec_dev_handle_t input_dev_ = nullptr;
};
