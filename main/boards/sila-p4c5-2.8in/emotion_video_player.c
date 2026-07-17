// -*- coding: utf-8 -*-
// 2.8 寸圆屏表情播放器：从 SD 卡读取 AVI-MJPG，使用 ESP32-P4 硬件解码为 RGB565。

#include "emotion_video_player.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "decoder/esp_video_dec.h"
#include "decoder/impl/esp_video_dec_mjpeg.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_codec_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sd_scanner.h"

#define TAG "圆屏表情播放器"
#define EMOTION_COUNT 5
#define MJPEG_PATH_MAX 96
#define MAX_JPEG_FRAME_SIZE (1024 * 1024)

typedef struct {
    const char *name;
    const char *file_name;
} emotion_definition_t;

typedef struct {
    const char *alias;
    const char *target;
} emotion_alias_t;

typedef struct {
    uint8_t *data;
    size_t size;
    size_t position;
    bool ready;
} emotion_cache_t;

static const emotion_definition_t s_emotions[EMOTION_COUNT] = {
    {"standby", "standby.mjpeg"},
    {"dialogue", "dialogue.mjpeg"},
    {"happy", "happy.mjpeg"},
    {"angry", "angry.mjpeg"},
    {"surprised", "surprised.mjpeg"},
};

static const emotion_alias_t s_aliases[] = {
    {"idle", "standby"}, {"waiting", "standby"}, {"ready", "standby"},
    {"alert", "standby"}, {"wake_up", "standby"},
    {"neutral", "dialogue"}, {"listening", "dialogue"},
    {"thinking", "dialogue"}, {"confused", "dialogue"},
    {"gear", "dialogue"}, {"config", "dialogue"}, {"settings", "dialogue"},
    {"silly", "dialogue"}, {"sleepy", "dialogue"},
    {"laughing", "happy"}, {"funny", "happy"}, {"excited", "happy"},
    {"confident", "happy"}, {"delicious", "happy"}, {"dancing", "happy"},
    {"playing_music", "happy"}, {"loving", "happy"}, {"winking", "happy"},
    {"cool", "happy"}, {"relaxed", "happy"}, {"kissy", "happy"},
    {"music", "happy"},
    {"sad", "angry"}, {"crying", "angry"}, {"embarrassed", "angry"},
    {"shocked", "surprised"}, {"alarm", "surprised"},
};

struct emotion_video_player_t {
    emotion_video_config_t config;
    emotion_cache_t caches[EMOTION_COUNT];
    int current_index;
    char current_name[16];

    esp_video_dec_handle_t decoder;
    esp_video_dec_caps_t decoder_caps;
    esp_video_codec_frame_info_t frame_info;
    uint8_t *input_buffer;
    uint32_t input_buffer_size;
    uint8_t *output_buffer;
    uint32_t output_buffer_size;

    SemaphoreHandle_t mutex;
    TaskHandle_t task;
    volatile bool running;
    uint32_t frame_number;
    uint32_t consecutive_errors;

    emotion_video_frame_cb_t frame_cb;
    void *frame_user_data;
};

static const char *resolve_emotion_name(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return "dialogue";
    }

    for (size_t i = 0; i < EMOTION_COUNT; ++i) {
        if (strcmp(name, s_emotions[i].name) == 0) {
            return s_emotions[i].name;
        }
    }

    for (size_t i = 0; i < sizeof(s_aliases) / sizeof(s_aliases[0]); ++i) {
        if (strcmp(name, s_aliases[i].alias) == 0) {
            return s_aliases[i].target;
        }
    }

    return "dialogue";
}

static int find_emotion_index(const char *name)
{
    for (int i = 0; i < EMOTION_COUNT; ++i) {
        if (strcmp(name, s_emotions[i].name) == 0) {
            return i;
        }
    }
    return 1;
}

static void free_caches(emotion_video_handle_t player)
{
    for (int i = 0; i < EMOTION_COUNT; ++i) {
        if (player->caches[i].data != NULL) {
            heap_caps_free(player->caches[i].data);
            player->caches[i].data = NULL;
        }
        player->caches[i].size = 0;
        player->caches[i].position = 0;
        player->caches[i].ready = false;
    }
}

static esp_err_t load_emotion_file(emotion_video_handle_t player, int index)
{
    char path[MJPEG_PATH_MAX];
    snprintf(path, sizeof(path), "%s/mjpeg/%s", MOUNT_POINT, s_emotions[index].file_name);

    struct stat file_info;
    if (stat(path, &file_info) != 0 || file_info.st_size <= 0) {
        ESP_LOGE(TAG, "❌ 表情文件不存在：%s", path);
        return ESP_ERR_NOT_FOUND;
    }

    size_t file_size = (size_t)file_info.st_size;
    uint8_t *buffer = heap_caps_aligned_alloc(64, file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "❌ 分配表情缓存失败：文件=%s 大小=%u", path, (unsigned)file_size);
        return ESP_ERR_NO_MEM;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        ESP_LOGE(TAG, "❌ 打开表情文件失败：文件=%s errno=%d", path, errno);
        heap_caps_free(buffer);
        return ESP_FAIL;
    }

    size_t total = 0;
    while (total < file_size) {
        ssize_t read_size = read(fd, buffer + total, file_size - total);
        if (read_size <= 0) {
            break;
        }
        total += (size_t)read_size;
    }
    close(fd);

    if (total != file_size) {
        ESP_LOGE(TAG, "❌ 表情文件读取不完整：文件=%s 已读=%u 总计=%u",
                 path, (unsigned)total, (unsigned)file_size);
        heap_caps_free(buffer);
        return ESP_FAIL;
    }

    player->caches[index].data = buffer;
    player->caches[index].size = total;
    player->caches[index].position = 0;
    player->caches[index].ready = true;
    ESP_LOGI(TAG, "✅ 表情缓存完成：%s -> %s，大小=%u KB",
             s_emotions[index].name, path, (unsigned)(total / 1024));
    return ESP_OK;
}

static esp_err_t load_all_emotions(emotion_video_handle_t player)
{
    if (!sd_scanner_is_mounted()) {
        ESP_LOGE(TAG, "❌ SD 卡未挂载，无法加载表情视频");
        return ESP_ERR_INVALID_STATE;
    }

    int loaded = 0;
    for (int i = 0; i < EMOTION_COUNT; ++i) {
        if (load_emotion_file(player, i) == ESP_OK) {
            ++loaded;
        }
    }

    if (loaded != EMOTION_COUNT) {
        ESP_LOGE(TAG, "❌ 表情文件加载不完整：成功=%d 总数=%d", loaded, EMOTION_COUNT);
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

static esp_err_t find_next_jpeg(emotion_cache_t *cache, size_t *start, size_t *length)
{
    if (cache == NULL || !cache->ready || cache->data == NULL || start == NULL || length == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t begin = cache->position;
    while (begin + 1 < cache->size &&
           !(cache->data[begin] == 0xFF && cache->data[begin + 1] == 0xD8)) {
        ++begin;
    }
    if (begin + 1 >= cache->size) {
        return ESP_ERR_NOT_FOUND;
    }

    size_t end = begin + 2;
    while (end + 1 < cache->size &&
           !(cache->data[end] == 0xFF && cache->data[end + 1] == 0xD9)) {
        ++end;
    }
    if (end + 1 >= cache->size) {
        return ESP_ERR_NOT_FOUND;
    }
    end += 2;

    *start = begin;
    *length = end - begin;
    if (*length <= 4 || *length > MAX_JPEG_FRAME_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static esp_err_t ensure_input_buffer(emotion_video_handle_t player, size_t required)
{
    if (required <= player->input_buffer_size) {
        return ESP_OK;
    }

    if (player->input_buffer != NULL) {
        heap_caps_free(player->input_buffer);
        player->input_buffer = NULL;
        player->input_buffer_size = 0;
    }

    uint32_t alignment = player->decoder_caps.in_frame_align;
    if (alignment == 0) {
        alignment = 16;
    }
    player->input_buffer = heap_caps_aligned_alloc(alignment, required,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (player->input_buffer == NULL) {
        ESP_LOGE(TAG, "❌ 分配 JPEG 输入缓冲区失败：大小=%u", (unsigned)required);
        return ESP_ERR_NO_MEM;
    }
    player->input_buffer_size = (uint32_t)required;
    return ESP_OK;
}

static esp_err_t allocate_output_buffer(emotion_video_handle_t player, uint32_t required)
{
    if (player->output_buffer != NULL) {
        esp_video_codec_free(player->output_buffer);
        player->output_buffer = NULL;
        player->output_buffer_size = 0;
    }

    uint32_t actual_size = 0;
    uint32_t alignment = player->decoder_caps.out_frame_align;
    if (alignment == 0) {
        alignment = 16;
    }
    player->output_buffer = esp_video_codec_align_alloc(alignment, required, &actual_size);
    if (player->output_buffer == NULL) {
        ESP_LOGE(TAG, "❌ 分配 RGB565 输出缓冲区失败：大小=%u", (unsigned)required);
        return ESP_ERR_NO_MEM;
    }
    player->output_buffer_size = actual_size;
    return ESP_OK;
}

static esp_err_t decode_one_frame(emotion_video_handle_t player)
{
    size_t frame_start = 0;
    size_t frame_size = 0;

    if (xSemaphoreTake(player->mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    emotion_cache_t *cache = &player->caches[player->current_index];
    esp_err_t ret = find_next_jpeg(cache, &frame_start, &frame_size);
    if (ret == ESP_ERR_NOT_FOUND) {
        cache->position = 0;
        ret = find_next_jpeg(cache, &frame_start, &frame_size);
        player->frame_number = 0;
    }
    if (ret != ESP_OK) {
        xSemaphoreGive(player->mutex);
        return ret;
    }

    ret = ensure_input_buffer(player, frame_size);
    if (ret == ESP_OK) {
        memcpy(player->input_buffer, cache->data + frame_start, frame_size);
        cache->position = frame_start + frame_size;
    }
    xSemaphoreGive(player->mutex);
    if (ret != ESP_OK) {
        return ret;
    }

    esp_video_dec_in_frame_t input = {
        .pts = player->frame_number * (1000 / player->config.frame_rate),
        .dts = player->frame_number * (1000 / player->config.frame_rate),
        .data = player->input_buffer,
        .size = (uint32_t)frame_size,
        .consumed = 0,
    };
    esp_video_dec_out_frame_t output = {
        .data = player->output_buffer,
        .size = player->output_buffer_size,
        .decoded_size = 0,
    };

    esp_vc_err_t decode_ret = esp_video_dec_process(player->decoder, &input, &output);
    if (decode_ret == ESP_VC_ERR_BUF_NOT_ENOUGH) {
        if (esp_video_dec_get_frame_info(player->decoder, &player->frame_info) != ESP_VC_ERR_OK) {
            return ESP_FAIL;
        }
        uint32_t needed = esp_video_codec_get_image_size(player->config.output_format,
                                                         &player->frame_info.res);
        ESP_RETURN_ON_ERROR(allocate_output_buffer(player, needed), TAG,
                            "❌ 调整输出缓冲区失败");
        output.data = player->output_buffer;
        output.size = player->output_buffer_size;
        output.decoded_size = 0;
        decode_ret = esp_video_dec_process(player->decoder, &input, &output);
    }
    if (decode_ret != ESP_VC_ERR_OK) {
        return ESP_FAIL;
    }

    if (player->frame_info.res.width == 0 || player->frame_info.res.height == 0) {
        if (esp_video_dec_get_frame_info(player->decoder, &player->frame_info) != ESP_VC_ERR_OK) {
            return ESP_FAIL;
        }
    }

    ++player->frame_number;
    if (output.decoded_size > 0 && player->frame_cb != NULL) {
        player->frame_cb(player, output.data, output.decoded_size,
                         player->frame_info.res.width, player->frame_info.res.height,
                         player->frame_user_data);
    }
    return ESP_OK;
}

static void decode_task(void *argument)
{
    emotion_video_handle_t player = (emotion_video_handle_t)argument;
    const int64_t frame_interval_us = 1000000LL / player->config.frame_rate;

    while (player->running) {
        int64_t frame_start_us = esp_timer_get_time();
        esp_err_t ret = decode_one_frame(player);
        if (ret == ESP_OK) {
            player->consecutive_errors = 0;
        } else {
            ++player->consecutive_errors;
            if (player->consecutive_errors == 1 || player->consecutive_errors % 24 == 0) {
                ESP_LOGW(TAG, "⚠️ 视频帧解码失败：原因=%s 连续次数=%u",
                         esp_err_to_name(ret), (unsigned)player->consecutive_errors);
            }
        }

        int64_t elapsed_us = esp_timer_get_time() - frame_start_us;
        if (elapsed_us < frame_interval_us) {
            int64_t remain_ms = (frame_interval_us - elapsed_us) / 1000;
            if (remain_ms > 0) {
                vTaskDelay(pdMS_TO_TICKS(remain_ms));
            } else {
                taskYIELD();
            }
        } else {
            taskYIELD();
        }
    }

    player->task = NULL;
    vTaskDelete(NULL);
}

static esp_err_t init_decoder(emotion_video_handle_t player)
{
    esp_vc_err_t ret = esp_video_dec_register_mjpeg();
    if (ret != ESP_VC_ERR_OK) {
        ESP_LOGE(TAG, "❌ 注册硬件 MJPEG 解码器失败：错误=%d", ret);
        return ESP_FAIL;
    }

    esp_video_codec_query_t query = {
        .codec_type = ESP_VIDEO_CODEC_TYPE_MJPEG,
        .codec_cc = ESP_VIDEO_DEC_HW_MJPEG_TAG,
    };
    ret = esp_video_dec_query_caps(&query, &player->decoder_caps);
    if (ret != ESP_VC_ERR_OK) {
        ESP_LOGE(TAG, "❌ 查询硬件 MJPEG 解码器失败：错误=%d", ret);
        esp_video_dec_unregister_mjpeg();
        return ESP_FAIL;
    }

    esp_video_dec_cfg_t decoder_config = {
        .codec_type = ESP_VIDEO_CODEC_TYPE_MJPEG,
        .codec_cc = ESP_VIDEO_DEC_HW_MJPEG_TAG,
        .out_fmt = player->config.output_format,
        .codec_spec_info = NULL,
        .codec_spec_info_size = 0,
    };
    ret = esp_video_dec_open(&decoder_config, &player->decoder);
    if (ret != ESP_VC_ERR_OK) {
        ESP_LOGE(TAG, "❌ 打开硬件 MJPEG 解码器失败：错误=%d", ret);
        esp_video_dec_unregister_mjpeg();
        return ESP_FAIL;
    }

    uint32_t initial_size = player->config.canvas_width * player->config.canvas_height * 2;
    return allocate_output_buffer(player, initial_size);
}

esp_err_t emotion_video_player_init(const emotion_video_config_t *config,
                                    emotion_video_handle_t *handle)
{
    if (config == NULL || handle == NULL || config->frame_rate == 0 ||
        config->canvas_width == 0 || config->canvas_height == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    emotion_video_handle_t player = calloc(1, sizeof(struct emotion_video_player_t));
    if (player == NULL) {
        return ESP_ERR_NO_MEM;
    }
    player->config = *config;
    player->current_index = 0;
    strcpy(player->current_name, "standby");

    player->mutex = xSemaphoreCreateMutex();
    if (player->mutex == NULL) {
        free(player);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = load_all_emotions(player);
    if (ret != ESP_OK) {
        free_caches(player);
        vSemaphoreDelete(player->mutex);
        free(player);
        return ret;
    }

    ret = init_decoder(player);
    if (ret != ESP_OK) {
        free_caches(player);
        vSemaphoreDelete(player->mutex);
        free(player);
        return ret;
    }

    player->running = true;
    BaseType_t task_ret = xTaskCreateWithCaps(decode_task, "emotion_mjpeg", 4096, player, 5,
                                              &player->task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "❌ 创建表情解码任务失败");
        player->running = false;
        esp_video_dec_close(player->decoder);
        esp_video_dec_unregister_mjpeg();
        if (player->output_buffer != NULL) {
            esp_video_codec_free(player->output_buffer);
        }
        free_caches(player);
        vSemaphoreDelete(player->mutex);
        free(player);
        return ESP_ERR_NO_MEM;
    }

    *handle = player;
    ESP_LOGI(TAG, "✅ 表情播放器启动：480x480，24fps，默认播放 standby");
    return ESP_OK;
}

esp_err_t emotion_video_player_deinit(emotion_video_handle_t player)
{
    if (player == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    player->running = false;
    for (int i = 0; i < 100 && player->task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (player->task != NULL) {
        vTaskDelete(player->task);
        player->task = NULL;
    }

    if (player->decoder != NULL) {
        esp_video_dec_close(player->decoder);
    }
    esp_video_dec_unregister_mjpeg();
    if (player->input_buffer != NULL) {
        heap_caps_free(player->input_buffer);
    }
    if (player->output_buffer != NULL) {
        esp_video_codec_free(player->output_buffer);
    }
    free_caches(player);
    vSemaphoreDelete(player->mutex);
    free(player);
    return ESP_OK;
}

esp_err_t emotion_video_player_play_emotion(emotion_video_handle_t player,
                                            const char *emotion_name)
{
    if (player == NULL || emotion_name == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *resolved = resolve_emotion_name(emotion_name);
    int index = find_emotion_index(resolved);
    if (!player->caches[index].ready) {
        return ESP_ERR_NOT_FOUND;
    }

    if (xSemaphoreTake(player->mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    bool changed = player->current_index != index;
    if (changed) {
        player->current_index = index;
        player->caches[index].position = 0;
        player->frame_number = 0;
        strncpy(player->current_name, resolved, sizeof(player->current_name) - 1);
        player->current_name[sizeof(player->current_name) - 1] = '\0';
    }
    xSemaphoreGive(player->mutex);

    if (changed || strcmp(emotion_name, resolved) != 0) {
        ESP_LOGI(TAG, "🖼️ 表情映射：%s -> %s.mjpeg", emotion_name, resolved);
    }
    return ESP_OK;
}

esp_err_t emotion_video_player_register_frame_callback(emotion_video_handle_t player,
                                                       emotion_video_frame_cb_t frame_cb,
                                                       void *user_data)
{
    if (player == NULL || frame_cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    player->frame_cb = frame_cb;
    player->frame_user_data = user_data;
    return ESP_OK;
}
