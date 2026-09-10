// -*- coding: utf-8 -*-
#include "slia_audio_es8389.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <esp_check.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

static const char* TAG = "SliaAudioES8389";
static constexpr int kEs8389AdcResetReg = 0x31;
static constexpr int kEs8389Dac2Adc2MixOn = 1 << 6;

SliaAudioEs8389::~SliaAudioEs8389()
{
    if (output_dev_ != nullptr) {
        esp_codec_dev_close(output_dev_);
        esp_codec_dev_delete(output_dev_);
        output_dev_ = nullptr;
    }
    if (input_dev_ != nullptr) {
        esp_codec_dev_close(input_dev_);
        esp_codec_dev_delete(input_dev_);
        input_dev_ = nullptr;
    }
    if (codec_if_ != nullptr) {
        audio_codec_delete_codec_if(codec_if_);
        codec_if_ = nullptr;
    }
    if (ctrl_if_ != nullptr) {
        audio_codec_delete_ctrl_if(ctrl_if_);
        ctrl_if_ = nullptr;
    }
    if (gpio_if_ != nullptr) {
        audio_codec_delete_gpio_if(gpio_if_);
        gpio_if_ = nullptr;
    }
    if (data_if_ != nullptr) {
        audio_codec_delete_data_if(data_if_);
        data_if_ = nullptr;
    }
    if (i2s_tx_ != nullptr) {
        i2s_channel_disable(i2s_tx_);
        i2s_del_channel(i2s_tx_);
        i2s_tx_ = nullptr;
    }
    if (i2s_rx_ != nullptr) {
        i2s_channel_disable(i2s_rx_);
        i2s_del_channel(i2s_rx_);
        i2s_rx_ = nullptr;
    }
    if (i2c_bus_ != nullptr) {
        i2c_del_master_bus(i2c_bus_);
        i2c_bus_ = nullptr;
    }
}

esp_err_t SliaAudioEs8389::Init(const SliaAudioEs8389Config& config)
{
    if (initialized_) {
        ESP_LOGW(TAG, "ES8389 音频组件已经初始化，跳过重复初始化");
        return ESP_OK;
    }
    if (!config.enable_input && !config.enable_output) {
        ESP_LOGE(TAG, "ES8389 输入和输出都未启用，初始化无意义");
        return ESP_ERR_INVALID_ARG;
    }
    if (config.enable_aec_reference && (!config.enable_input || config.input_channels < 2)) {
        ESP_LOGE(TAG, "ES8389 AEC 参考需要开启输入并使用至少 2 个输入通道");
        return ESP_ERR_INVALID_ARG;
    }
    if (config.enable_input && config.enable_output &&
        config.input_sample_rate_hz != config.output_sample_rate_hz) {
        ESP_LOGE(TAG, "ES8389 输入输出共用一组 I2S 时钟，采样率必须一致");
        return ESP_ERR_INVALID_ARG;
    }

    config_ = config;
    ESP_RETURN_ON_ERROR(ConfigurePaPin(), TAG, "配置 PA_CTRL 失败");
    ESP_RETURN_ON_ERROR(CreateCodecI2cBus(), TAG, "创建 ES8389 I2C 总线失败");
    if (config_.scan_i2c) {
        ESP_RETURN_ON_ERROR(ScanCodecI2cBus(), TAG, "扫描 ES8389 I2C 总线失败");
    }
    ESP_RETURN_ON_ERROR(CreateI2sChannels(), TAG, "创建 I2S 通道失败");
    ESP_RETURN_ON_ERROR(CreateEs8389Codec(), TAG, "创建 ES8389 codec 失败");
    if (config_.enable_output) {
        ESP_RETURN_ON_ERROR(OpenOutput(), TAG, "打开 ES8389 输出失败");
    }
    if (config_.enable_input) {
        ESP_RETURN_ON_ERROR(OpenInput(), TAG, "打开 ES8389 输入失败");
    }

    if (config_.dump_registers) {
        DumpEs8389KeyRegs();
    }
    vTaskDelay(pdMS_TO_TICKS(200));
    initialized_ = true;
    ESP_LOGI(TAG, "ES8389 音频组件初始化完成：输入=%s 输出=%s AEC参考=%s 输入采样率=%lu Hz 输出采样率=%lu Hz",
             config_.enable_input ? "开启" : "关闭",
             config_.enable_output ? "开启" : "关闭",
             config_.enable_aec_reference ? "开启" : "关闭",
             static_cast<unsigned long>(config_.input_sample_rate_hz),
             static_cast<unsigned long>(config_.output_sample_rate_hz));
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::SetPowerAmp(bool enable)
{
    if (config_.pa_ctrl == GPIO_NUM_NC) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(gpio_set_level(config_.pa_ctrl, enable ? 1 : 0), TAG, "设置 PA_CTRL 电平失败");
    ESP_LOGI(TAG, "PA_CTRL GPIO%d 已%s", config_.pa_ctrl, enable ? "拉高" : "拉低");
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::Write(const void* data, size_t bytes)
{
    if (output_dev_ == nullptr) {
        ESP_LOGE(TAG, "ES8389 输出设备尚未初始化，无法写入 PCM");
        return ESP_ERR_INVALID_STATE;
    }
    int ret = esp_codec_dev_write(output_dev_, const_cast<void*>(data), bytes);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "ES8389 写入 PCM 失败，错误码: %d", ret);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::Read(void* data, size_t bytes)
{
    if (input_dev_ == nullptr) {
        ESP_LOGE(TAG, "ES8389 输入设备尚未初始化，无法读取 PCM");
        return ESP_ERR_INVALID_STATE;
    }
    int ret = esp_codec_dev_read(input_dev_, data, bytes);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "ES8389 读取 PCM 失败，错误码: %d", ret);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::DrainInput(size_t frame_samples, int frames_to_drop)
{
    if (frame_samples == 0 || frames_to_drop <= 0) {
        return ESP_OK;
    }
    if (input_dev_ == nullptr) {
        ESP_LOGE(TAG, "ES8389 输入设备尚未初始化，无法清空输入缓存");
        return ESP_ERR_INVALID_STATE;
    }

    std::vector<int16_t> discard(frame_samples * static_cast<size_t>(std::max(config_.input_channels, 1)));
    for (int i = 0; i < frames_to_drop; i++) {
        ESP_RETURN_ON_ERROR(Read(discard.data(), discard.size() * sizeof(int16_t)), TAG, "清空麦克风旧数据失败");
    }
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::RecordMono(int16_t* buffer,
                                      size_t total_samples,
                                      size_t frame_samples,
                                      SliaAudioEs8389RecordProgressCallback progress_cb,
                                      void* user_ctx,
                                      int drain_frames)
{
    ESP_RETURN_ON_FALSE(buffer != nullptr, ESP_ERR_INVALID_ARG, TAG, "录音缓冲为空");
    ESP_RETURN_ON_FALSE(total_samples > 0, ESP_ERR_INVALID_ARG, TAG, "录音样本数为 0");
    ESP_RETURN_ON_FALSE(frame_samples > 0, ESP_ERR_INVALID_ARG, TAG, "录音帧样本数为 0");
    ESP_RETURN_ON_FALSE(config_.input_channels == 1, ESP_ERR_INVALID_STATE, TAG, "RecordMono 需要单声道输入配置");

    ESP_RETURN_ON_ERROR(SetPowerAmp(false), TAG, "录音前关闭 PA_CTRL 失败");
    ESP_RETURN_ON_ERROR(DrainInput(frame_samples, drain_frames), TAG, "录音前清空输入缓存失败");

    ESP_LOGI(TAG, "开始 ES8389 单声道录音：samples=%u frame=%u",
             static_cast<unsigned>(total_samples),
             static_cast<unsigned>(frame_samples));
    for (size_t offset = 0; offset < total_samples; offset += frame_samples) {
        const size_t samples = std::min(frame_samples, total_samples - offset);
        ESP_RETURN_ON_ERROR(Read(buffer + offset, samples * sizeof(int16_t)), TAG, "读取录音 PCM 失败");

        if (progress_cb != nullptr) {
            const SliaAudioEs8389PcmStats stats = CalculateStats(buffer + offset, samples);
            progress_cb(offset + samples, total_samples, stats, user_ctx);
        }
    }
    ESP_LOGI(TAG, "ES8389 单声道录音完成");
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::PlayMonoAsStereo(const int16_t* buffer,
                                            size_t total_samples,
                                            size_t frame_samples,
                                            SliaAudioEs8389PlaybackProgressCallback progress_cb,
                                            void* user_ctx,
                                            bool auto_power_amp)
{
    ESP_RETURN_ON_FALSE(buffer != nullptr, ESP_ERR_INVALID_ARG, TAG, "播放缓冲为空");
    ESP_RETURN_ON_FALSE(total_samples > 0, ESP_ERR_INVALID_ARG, TAG, "播放样本数为 0");
    ESP_RETURN_ON_FALSE(frame_samples > 0, ESP_ERR_INVALID_ARG, TAG, "播放帧样本数为 0");
    ESP_RETURN_ON_FALSE(output_dev_ != nullptr, ESP_ERR_INVALID_STATE, TAG, "ES8389 输出设备尚未初始化");

    const size_t output_channels = static_cast<size_t>(std::max(config_.output_channels, 1));
    std::vector<int16_t> interleaved(frame_samples * output_channels);

    if (auto_power_amp) {
        ESP_RETURN_ON_ERROR(SetPowerAmp(true), TAG, "播放前打开 PA_CTRL 失败");
        vTaskDelay(pdMS_TO_TICKS(80));
    }

    ESP_LOGI(TAG, "开始 ES8389 单声道转 %u 声道播放：samples=%u frame=%u",
             static_cast<unsigned>(output_channels),
             static_cast<unsigned>(total_samples),
             static_cast<unsigned>(frame_samples));
    for (size_t offset = 0; offset < total_samples; offset += frame_samples) {
        const size_t samples = std::min(frame_samples, total_samples - offset);
        if (output_channels == 1) {
            ESP_RETURN_ON_ERROR(Write(buffer + offset, samples * sizeof(int16_t)), TAG, "写入单声道 PCM 失败");
        } else {
            for (size_t i = 0; i < samples; i++) {
                const int16_t sample = buffer[offset + i];
                for (size_t channel = 0; channel < output_channels; channel++) {
                    interleaved[i * output_channels + channel] = sample;
                }
            }
            ESP_RETURN_ON_ERROR(Write(interleaved.data(), samples * output_channels * sizeof(int16_t)), TAG, "写入多声道 PCM 失败");
        }

        if (progress_cb != nullptr) {
            progress_cb(offset + samples, total_samples, user_ctx);
        }
    }

    if (auto_power_amp) {
        vTaskDelay(pdMS_TO_TICKS(120));
        ESP_RETURN_ON_ERROR(SetPowerAmp(false), TAG, "播放后关闭 PA_CTRL 失败");
    }

    ESP_LOGI(TAG, "ES8389 单声道回放完成");
    return ESP_OK;
}

SliaAudioEs8389PcmStats SliaAudioEs8389::CalculateStats(const int16_t* pcm, size_t sample_count)
{
    SliaAudioEs8389PcmStats stats = {};
    if (pcm == nullptr || sample_count == 0) {
        return stats;
    }

    int64_t sum = 0;
    uint64_t sum_square = 0;
    for (size_t i = 0; i < sample_count; i++) {
        const int32_t value = pcm[i];
        const int32_t abs_value = std::abs(value);
        stats.peak = std::max(stats.peak, abs_value);
        sum += value;
        sum_square += static_cast<uint64_t>(value * value);
    }

    stats.dc = static_cast<float>(static_cast<double>(sum) / sample_count);
    stats.rms = static_cast<float>(std::sqrt(static_cast<double>(sum_square) / sample_count));
    return stats;
}

int16_t* SliaAudioEs8389::AllocatePcmBuffer(size_t total_samples, bool prefer_psram)
{
    if (total_samples == 0) {
        return nullptr;
    }

    const size_t bytes = total_samples * sizeof(int16_t);
    void* buffer = nullptr;
    if (prefer_psram) {
        buffer = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buffer == nullptr) {
            ESP_LOGW(TAG, "PSRAM 分配 PCM 缓冲失败，尝试普通 8bit heap");
        }
    }
    if (buffer == nullptr) {
        buffer = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    }
    if (buffer != nullptr) {
        std::memset(buffer, 0, bytes);
        ESP_LOGI(TAG, "PCM 缓冲已分配：samples=%u bytes=%u",
                 static_cast<unsigned>(total_samples),
                 static_cast<unsigned>(bytes));
    }
    return static_cast<int16_t*>(buffer);
}

void SliaAudioEs8389::FreePcmBuffer(int16_t* buffer)
{
    heap_caps_free(buffer);
}

esp_err_t SliaAudioEs8389::ConfigurePaPin()
{
    if (config_.pa_ctrl == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "未配置 PA_CTRL，跳过功放控制脚初始化");
        return ESP_OK;
    }

    gpio_config_t pa_cfg = {
        .pin_bit_mask = 1ULL << config_.pa_ctrl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&pa_cfg), TAG, "配置 PA_CTRL GPIO 失败");
    ESP_RETURN_ON_ERROR(gpio_set_level(config_.pa_ctrl, 0), TAG, "默认拉低 PA_CTRL 失败");
    ESP_LOGI(TAG, "PA_CTRL GPIO%d 已配置为输出，默认拉低", config_.pa_ctrl);
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::CreateCodecI2cBus()
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = config_.i2c_port,
        .sda_io_num = config_.i2c_sda,
        .scl_io_num = config_.i2c_scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &i2c_bus_), TAG, "创建 I2C master bus 失败");
    ESP_LOGI(TAG, "ES8389 I2C 总线已创建：SDA=%d SCL=%d", config_.i2c_sda, config_.i2c_scl);
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::ScanCodecI2cBus()
{
    const uint8_t expected_addr = config_.codec_addr >> 1;
    bool found_any = false;
    bool found_expected = false;

    ESP_LOGI(TAG, "扫描 ES8389 I2C 总线，期望 7-bit=0x%02X，8-bit写=0x%02X",
             expected_addr, config_.codec_addr);
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        esp_err_t ret = i2c_master_probe(i2c_bus_, addr, 50);
        if (ret == ESP_OK) {
            found_any = true;
            found_expected = found_expected || (addr == expected_addr);
            ESP_LOGI(TAG, "I2C 发现设备：7-bit=0x%02X，8-bit写=0x%02X", addr, addr << 1);
        }
    }

    if (found_expected) {
        ESP_LOGI(TAG, "ES8389 I2C 地址确认成功：7-bit=0x%02X", expected_addr);
    } else if (found_any) {
        ESP_LOGW(TAG, "I2C 有设备响应，但没有发现 ES8389 期望地址 0x%02X", expected_addr);
    } else {
        ESP_LOGE(TAG, "I2C 总线没有发现任何设备，请检查 ES8389 供电、SDA/SCL、上拉和焊接");
    }

    return ESP_OK;
}

esp_err_t SliaAudioEs8389::CreateI2sChannels()
{
    i2s_chan_config_t chan_cfg = {
        .id = config_.i2s_port,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };

    i2s_chan_handle_t* tx = config_.enable_output ? &i2s_tx_ : nullptr;
    i2s_chan_handle_t* rx = config_.enable_input ? &i2s_rx_ : nullptr;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, tx, rx), TAG, "创建 I2S channel 失败");

    const uint32_t sample_rate = config_.enable_input ? config_.input_sample_rate_hz : config_.output_sample_rate_hz;
    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = sample_rate,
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
            .bit_order_lsb = false,
        },
        .gpio_cfg = {
            .mclk = config_.i2s_mclk,
            .bclk = config_.i2s_bclk,
            .ws = config_.i2s_ws,
            .dout = config_.enable_output ? config_.i2s_dout : GPIO_NUM_NC,
            .din = config_.enable_input ? config_.i2s_din : GPIO_NUM_NC,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    if (i2s_tx_ != nullptr) {
        ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(i2s_tx_, &std_cfg), TAG, "初始化 I2S STD TX 失败");
        ESP_RETURN_ON_ERROR(i2s_channel_enable(i2s_tx_), TAG, "启用 I2S TX 失败");
    }
    if (i2s_rx_ != nullptr) {
        ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(i2s_rx_, &std_cfg), TAG, "初始化 I2S STD RX 失败");
        ESP_RETURN_ON_ERROR(i2s_channel_enable(i2s_rx_), TAG, "启用 I2S RX 失败");
    }

    ESP_LOGI(TAG, "I2S 已启动：MCLK=%d BCLK=%d WS=%d DOUT=%d DIN=%d，采样率=%lu",
             config_.i2s_mclk, config_.i2s_bclk, config_.i2s_ws,
             config_.enable_output ? config_.i2s_dout : GPIO_NUM_NC,
             config_.enable_input ? config_.i2s_din : GPIO_NUM_NC,
             static_cast<unsigned long>(sample_rate));
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::CreateEs8389Codec()
{
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = config_.i2c_port,
        .addr = config_.codec_addr,
        .bus_handle = i2c_bus_,
    };
    ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    ESP_RETURN_ON_FALSE(ctrl_if_ != nullptr, ESP_ERR_NO_MEM, TAG, "创建 ES8389 I2C 控制接口失败");

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = config_.i2s_port,
        .rx_handle = i2s_rx_,
        .tx_handle = i2s_tx_,
        .clk_src = 0,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    ESP_RETURN_ON_FALSE(data_if_ != nullptr, ESP_ERR_NO_MEM, TAG, "创建 ES8389 I2S 数据接口失败");

    gpio_if_ = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(gpio_if_ != nullptr, ESP_ERR_NO_MEM, TAG, "创建 ES8389 GPIO 接口失败");

    es8389_codec_cfg_t codec_cfg = {};
    codec_cfg.ctrl_if = ctrl_if_;
    codec_cfg.gpio_if = gpio_if_;
    if (config_.enable_input && config_.enable_output) {
        codec_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    } else if (config_.enable_input) {
        codec_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_ADC;
    } else {
        codec_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    }
    codec_cfg.pa_pin = GPIO_NUM_NC;
    codec_cfg.pa_reverted = false;
    codec_cfg.master_mode = false;
    codec_cfg.use_mclk = false;
    codec_cfg.digital_mic = false;
    codec_cfg.invert_mclk = false;
    codec_cfg.invert_sclk = false;
    codec_cfg.no_dac_ref = !config_.enable_aec_reference;
    codec_cfg.hw_gain.pa_voltage = 5.0f;
    codec_cfg.hw_gain.codec_dac_voltage = 3.3f;
    codec_if_ = es8389_codec_new(&codec_cfg);
    ESP_RETURN_ON_FALSE(codec_if_ != nullptr, ESP_ERR_NO_MEM, TAG, "创建 ES8389 codec 接口失败");

    if (config_.enable_output) {
        esp_codec_dev_cfg_t out_cfg = {
            .dev_type = ESP_CODEC_DEV_TYPE_OUT,
            .codec_if = codec_if_,
            .data_if = data_if_,
        };
        output_dev_ = esp_codec_dev_new(&out_cfg);
        ESP_RETURN_ON_FALSE(output_dev_ != nullptr, ESP_ERR_NO_MEM, TAG, "创建 ES8389 输出设备失败");
    }
    if (config_.enable_input) {
        esp_codec_dev_cfg_t in_cfg = {
            .dev_type = ESP_CODEC_DEV_TYPE_IN,
            .codec_if = codec_if_,
            .data_if = data_if_,
        };
        input_dev_ = esp_codec_dev_new(&in_cfg);
        ESP_RETURN_ON_FALSE(input_dev_ != nullptr, ESP_ERR_NO_MEM, TAG, "创建 ES8389 输入设备失败");
    }
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::OpenOutput()
{
    esp_codec_dev_sample_info_t sample_cfg = {
        .bits_per_sample = 16,
        .channel = static_cast<uint8_t>(config_.output_channels),
        .channel_mask = 0,
        .sample_rate = config_.output_sample_rate_hz,
        .mclk_multiple = 0,
    };
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(output_dev_, &sample_cfg), TAG, "打开 ES8389 输出设备失败");
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_vol(output_dev_, config_.output_volume), TAG, "设置 ES8389 输出音量失败");
    ESP_LOGI(TAG, "ES8389 DAC 已打开：从模式、无 MCLK、%d 声道输出", config_.output_channels);
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::OpenInput()
{
    esp_codec_dev_sample_info_t sample_cfg = {
        .bits_per_sample = 16,
        .channel = static_cast<uint8_t>(config_.input_channels),
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
        .sample_rate = config_.input_sample_rate_hz,
        .mclk_multiple = 0,
    };
    if (config_.enable_aec_reference) {
        sample_cfg.channel_mask |= ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
    }
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(input_dev_, &sample_cfg), TAG, "打开 ES8389 输入设备失败");
    if (config_.enable_aec_reference) {
        ESP_RETURN_ON_ERROR(PatchHardwareAecReference("输入打开后"), TAG, "修正 ES8389 AEC 硬件参考失败");
        ESP_RETURN_ON_ERROR(esp_codec_dev_set_in_channel_gain(input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), config_.input_gain),
                            TAG, "设置 ES8389 麦克风通道增益失败");
    } else {
        ESP_RETURN_ON_ERROR(esp_codec_dev_set_in_gain(input_dev_, config_.input_gain), TAG, "设置 ES8389 输入增益失败");
    }
    ESP_LOGI(TAG, "ES8389 ADC 已打开：从模式、无 MCLK、模拟麦克风、%d 声道输入、AEC参考=%s、增益=%.1f",
             config_.input_channels,
             config_.enable_aec_reference ? "开启" : "关闭",
             static_cast<double>(config_.input_gain));
    return ESP_OK;
}

esp_err_t SliaAudioEs8389::PatchHardwareAecReference(const char* stage)
{
    if (!config_.enable_aec_reference || input_dev_ == nullptr) {
        return ESP_OK;
    }

    int reg31 = 0;
    int ret = esp_codec_dev_read_reg(input_dev_, kEs8389AdcResetReg, &reg31);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "ES8389 AEC硬件参考%s：读取寄存器0x31失败，错误码=%d",
                 stage != nullptr ? stage : "修正", ret);
        return ESP_FAIL;
    }

    const int patched = reg31 | kEs8389Dac2Adc2MixOn;
    if (patched != reg31) {
        ret = esp_codec_dev_write_reg(input_dev_, kEs8389AdcResetReg, patched);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "ES8389 AEC硬件参考%s：写入寄存器0x31失败，0x%02X->0x%02X，错误码=%d",
                     stage != nullptr ? stage : "修正", reg31 & 0xFF, patched & 0xFF, ret);
            return ESP_FAIL;
        }
    }

    int verify = 0;
    ret = esp_codec_dev_read_reg(input_dev_, kEs8389AdcResetReg, &verify);
    if (ret == ESP_CODEC_DEV_OK) {
        ESP_LOGI(TAG, "ES8389 AEC硬件参考%s：0x31 0x%02X -> 0x%02X，已开启DAC2到ADC2回采",
                 stage != nullptr ? stage : "修正", reg31 & 0xFF, verify & 0xFF);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "ES8389 AEC硬件参考%s：回读寄存器0x31失败，错误码=%d",
             stage != nullptr ? stage : "修正", ret);
    return ESP_FAIL;
}

void SliaAudioEs8389::DumpEs8389KeyRegs()
{
    if (codec_if_ == nullptr || codec_if_->get_reg == nullptr) {
        ESP_LOGW(TAG, "ES8389 不支持寄存器读取，跳过关键寄存器打印");
        return;
    }

    static constexpr int kRegs[] = {
        0x00, 0x01, 0x02, 0x03,
        0x0B, 0x0C, 0x0D, 0x0F,
        0x20, 0x23, 0x31,
        0x40, 0x45, 0x46, 0x47, 0x48, 0x49,
        0x60, 0x61, 0x64,
        0xF0, 0xF1, 0xF2, 0xF3,
    };

    ESP_LOGI(TAG, "ES8389 关键寄存器快照开始");
    for (int reg : kRegs) {
        int value = 0;
        int ret = codec_if_->get_reg(codec_if_, reg, &value);
        if (ret == ESP_CODEC_DEV_OK) {
            ESP_LOGI(TAG, "ES8389 寄存器 0x%02X = 0x%02X", reg, value & 0xFF);
        } else {
            ESP_LOGW(TAG, "读取 ES8389 寄存器 0x%02X 失败，错误码: %d", reg, ret);
        }
    }
    ESP_LOGI(TAG, "ES8389 关键寄存器快照结束");
}
