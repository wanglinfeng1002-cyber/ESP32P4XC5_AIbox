#include "afe_audio_processor.h"
#include <esp_log.h>
#include <esp_timer.h>

#define PROCESSOR_RUNNING 0x01

#define TAG "AfeAudioProcessor"

namespace {

inline bool ProcessorDiagnosticsEnabled() {
    return esp_log_level_get(TAG) >= ESP_LOG_DEBUG;
}

// 轻量计时累加器：按窗口聚合打印 avg/max，用于逐步定位 AEC 管线瓶颈。
// 仅在 DEBUG 级别下被调用，生产路径零开销。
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
    void LogAndReset(const char* name, int64_t window, const char* extra_label, int extra) {
        if (count < window) {
            return;
        }
        // 注意：newlib nano 格式化不支持 %lld（64-bit），统一转成 long 用 %ld，避免 printf 崩溃。
        ESP_LOGD(TAG, "%s 耗时：avg=%ldus max=%ldus / %ld 次（%s=%d）",
                 name, (long)(total_us / count), (long)max_us, (long)count, extra_label, extra);
        count = 0;
        total_us = 0;
        max_us = 0;
    }
};

// Feed/fetch 大致每 10ms 一次，200 次约 2 秒打印一行。
constexpr int64_t kProcessorTimingWindow = 200;

}  // namespace

AfeAudioProcessor::AfeAudioProcessor()
    : afe_data_(nullptr) {
    event_group_ = xEventGroupCreate();
}

void AfeAudioProcessor::Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) {
    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;

    // Pre-allocate output buffer capacity
    output_buffer_.reserve(frame_samples_);

    int ref_num = codec_->input_reference() ? 1 : 0;

    std::string input_format;
    for (int i = 0; i < codec_->input_channels() - ref_num; i++) {
        input_format.push_back('M');
    }
    for (int i = 0; i < ref_num; i++) {
        input_format.push_back('R');
    }

    srmodel_list_t *models;
    if (models_list == nullptr) {
        models = esp_srmodel_init("model");
    } else {
        models = models_list;
    }

    char* ns_model_name = esp_srmodel_filter(models, ESP_NSNET_PREFIX, NULL);
    char* vad_model_name = esp_srmodel_filter(models, ESP_VADN_PREFIX, NULL);
    
    afe_config_t* afe_config = afe_config_init(input_format.c_str(), NULL, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
    afe_config->aec_mode = AEC_MODE_VOIP_HIGH_PERF;
    afe_config->vad_mode = VAD_MODE_0;
    afe_config->vad_min_noise_ms = 100;
    if (vad_model_name != nullptr) {
        afe_config->vad_model_name = vad_model_name;
    }

    if (ns_model_name != nullptr) {
        afe_config->ns_init = true;
        afe_config->ns_model_name = ns_model_name;
        afe_config->afe_ns_mode = AFE_NS_MODE_NET;
    } else {
        afe_config->ns_init = false;
    }

    afe_config->agc_init = false;
    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

#ifdef CONFIG_USE_DEVICE_AEC
    afe_config->aec_init = true;
    afe_config->vad_init = false;
#else
    afe_config->aec_init = false;
    afe_config->vad_init = true;
#endif

    afe_iface_ = esp_afe_handle_from_config(afe_config);
    afe_data_ = afe_iface_->create_from_config(afe_config);
    ESP_LOGI(TAG, "AFE 初始化完成：输入格式=%s，设备端AEC=%s，VAD=%s",
             input_format.c_str(), afe_config->aec_init ? "开启" : "关闭",
             afe_config->vad_init ? "开启" : "关闭");
    
    xTaskCreate([](void* arg) {
        auto this_ = (AfeAudioProcessor*)arg;
        this_->AudioProcessorTask();
        vTaskDelete(NULL);
    }, "audio_communication", 4096, this, 3, NULL);
}

AfeAudioProcessor::~AfeAudioProcessor() {
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
    }
    vEventGroupDelete(event_group_);
}

size_t AfeAudioProcessor::GetFeedSize() {
    if (afe_data_ == nullptr) {
        return 0;
    }
    return afe_iface_->get_feed_chunksize(afe_data_);
}

void AfeAudioProcessor::Feed(std::vector<int16_t>&& data) {
    if (afe_data_ == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    // Check running state inside lock to avoid TOCTOU race with Stop()
    if (!IsRunning()) {
        return;
    }
    const bool diag = ProcessorDiagnosticsEnabled();
    const int64_t t0 = diag ? esp_timer_get_time() : 0;

    input_buffer_.insert(input_buffer_.end(), data.begin(), data.end());
    size_t chunk_size = afe_iface_->get_feed_chunksize(afe_data_) * codec_->input_channels();
    // 用偏移量推进消费，最后一次性 erase，避免每个 chunk 都从 vector 头部做 O(n) 搬移。
    size_t consumed = 0;
    while (input_buffer_.size() - consumed >= chunk_size) {
        afe_iface_->feed(afe_data_, input_buffer_.data() + consumed);
        consumed += chunk_size;
    }
    if (consumed > 0) {
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + consumed);
    }

    if (diag) {
        // 积压（input_buffer_ 残留样本）持续增长说明 AFE 消费跟不上采集，是实时性瓶颈信号。
        static TimingStat s_feed_stat;
        s_feed_stat.Add(esp_timer_get_time() - t0);
        s_feed_stat.LogAndReset("AFE feed", kProcessorTimingWindow, "积压样本", (int)input_buffer_.size());
    }
}

void AfeAudioProcessor::Start() {
    xEventGroupSetBits(event_group_, PROCESSOR_RUNNING);
}

void AfeAudioProcessor::Stop() {
    xEventGroupClearBits(event_group_, PROCESSOR_RUNNING);

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    if (afe_data_ != nullptr) {
        afe_iface_->reset_buffer(afe_data_);
    }
    is_speaking_ = false;
    input_buffer_.clear();
}

bool AfeAudioProcessor::IsRunning() {
    return xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING;
}

void AfeAudioProcessor::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = callback;
}

void AfeAudioProcessor::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = callback;
}

void AfeAudioProcessor::AudioProcessorTask() {
    auto fetch_size = afe_iface_->get_fetch_chunksize(afe_data_);
    auto feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    ESP_LOGI(TAG, "Audio communication task started, feed size: %d fetch size: %d",
        feed_size, fetch_size);

    while (true) {
        xEventGroupWaitBits(event_group_, PROCESSOR_RUNNING, pdFALSE, pdTRUE, portMAX_DELAY);

        const bool diag = ProcessorDiagnosticsEnabled();
        const int64_t t_fetch0 = diag ? esp_timer_get_time() : 0;
        auto res = afe_iface_->fetch_with_delay(afe_data_, portMAX_DELAY);
        const int64_t t_fetch1 = diag ? esp_timer_get_time() : 0;
        if ((xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING) == 0) {
            continue;
        }
        if (res == nullptr || res->ret_value == ESP_FAIL) {
            if (res != nullptr) {
                ESP_LOGI(TAG, "Error code: %d", res->ret_value);
            }
            continue;
        }

        // fetch(含等待) 反映 AEC+NS 吞吐：若 feed 充足则 ≈ 算法计算耗时；
        // post-fetch 是 VAD 回调 + 输出缓冲整理的纯 CPU 耗时。
        if (diag) {
            static TimingStat s_fetch_stat;
            s_fetch_stat.Add(t_fetch1 - t_fetch0);
            s_fetch_stat.LogAndReset("AFE fetch(含等待)", kProcessorTimingWindow, "输出样本", (int)(res->data_size / sizeof(int16_t)));
        }
        const int64_t t_proc0 = diag ? esp_timer_get_time() : 0;

        // VAD state change
        if (vad_state_change_callback_) {
            if (res->vad_state == VAD_SPEECH && !is_speaking_) {
                is_speaking_ = true;
                vad_state_change_callback_(true);
            } else if (res->vad_state == VAD_SILENCE && is_speaking_) {
                is_speaking_ = false;
                vad_state_change_callback_(false);
            }
        }

        if (output_callback_) {
            size_t samples = res->data_size / sizeof(int16_t);
            
            // Add data to buffer
            output_buffer_.insert(output_buffer_.end(), res->data, res->data + samples);
            
            // Output complete frames when buffer has enough data
            while (output_buffer_.size() >= frame_samples_) {
                if (output_buffer_.size() == frame_samples_) {
                    // If buffer size equals frame size, move the entire buffer
                    output_callback_(std::move(output_buffer_));
                    output_buffer_.clear();
                    output_buffer_.reserve(frame_samples_);
                } else {
                    // If buffer size exceeds frame size, copy one frame and remove it
                    output_callback_(std::vector<int16_t>(output_buffer_.begin(), output_buffer_.begin() + frame_samples_));
                    output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
                }
            }
        }

        if (diag) {
            static TimingStat s_proc_stat;
            s_proc_stat.Add(esp_timer_get_time() - t_proc0);
            s_proc_stat.LogAndReset("AFE post-fetch", kProcessorTimingWindow, "输出积压", (int)output_buffer_.size());
        }
    }
}

void AfeAudioProcessor::EnableDeviceAec(bool enable) {
    if (enable) {
#if CONFIG_USE_DEVICE_AEC
        afe_iface_->disable_vad(afe_data_);
        afe_iface_->enable_aec(afe_data_);
#else
        ESP_LOGE(TAG, "Device AEC is not supported");
#endif
    } else {
        afe_iface_->disable_aec(afe_data_);
        afe_iface_->enable_vad(afe_data_);
    }
}
