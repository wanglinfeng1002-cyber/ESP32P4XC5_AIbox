#include "audio_codec.h"
#include "board.h"
#include "settings.h"

#include <esp_log.h>
#include <cstring>
#include <driver/i2s_common.h>

#define TAG "AudioCodec"

static constexpr int kDefaultOutputVolume = 70;

AudioCodec::AudioCodec() {
}

AudioCodec::~AudioCodec() {
}

void AudioCodec::OutputData(std::vector<int16_t>& data) {
    Write(data.data(), data.size());
}

bool AudioCodec::InputData(std::vector<int16_t>& data) {
    int samples = Read(data.data(), data.size());
    if (samples > 0) {
        return true;
    }
    return false;
}

void AudioCodec::Start() {
#if CONFIG_BOARD_TYPE_SILA_P4C5 || CONFIG_BOARD_TYPE_SILA_P4C5_2_8IN
    output_volume_ = kDefaultOutputVolume;
#else
    Settings settings("audio", false);
    output_volume_ = settings.GetInt("output_volume", kDefaultOutputVolume);
#endif
    if (output_volume_ <= 0) {
        ESP_LOGW(TAG, "输出音量值过小：%d，恢复为默认值 %d", output_volume_, kDefaultOutputVolume);
        output_volume_ = kDefaultOutputVolume;
    }

    ESP_LOGI(TAG, "音频 Codec 已启动，初始输出音量=%d%%", output_volume_);
}

void AudioCodec::SetOutputVolume(int volume) {
    output_volume_ = volume;
    ESP_LOGI(TAG, "Set output volume to %d", output_volume_);
    
    Settings settings("audio", true);
    settings.SetInt("output_volume", output_volume_);
}

void AudioCodec::SetInputGain(float gain) {
    input_gain_ = gain;
    ESP_LOGI(TAG, "Set input gain to %.1f", input_gain_);
}

void AudioCodec::EnableInput(bool enable) {
    if (enable == input_enabled_) {
        return;
    }
    input_enabled_ = enable;
    ESP_LOGI(TAG, "Set input enable to %s", enable ? "true" : "false");
}

void AudioCodec::EnableOutput(bool enable) {
    if (enable == output_enabled_) {
        return;
    }
    output_enabled_ = enable;
    ESP_LOGI(TAG, "Set output enable to %s", enable ? "true" : "false");
}
