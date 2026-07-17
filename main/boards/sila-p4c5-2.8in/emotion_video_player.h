#ifndef _SILA_P4C5_2_8IN_EMOTION_VIDEO_PLAYER_H_
#define _SILA_P4C5_2_8IN_EMOTION_VIDEO_PLAYER_H_

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_video_codec_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct emotion_video_player_t *emotion_video_handle_t;

typedef struct {
    esp_video_codec_pixel_fmt_t output_format;
    uint32_t frame_rate;
    uint32_t canvas_width;
    uint32_t canvas_height;
} emotion_video_config_t;

typedef void (*emotion_video_frame_cb_t)(emotion_video_handle_t handle,
                                          uint8_t *frame_data,
                                          uint32_t frame_size,
                                          uint32_t width,
                                          uint32_t height,
                                          void *user_data);

esp_err_t emotion_video_player_init(const emotion_video_config_t *config,
                                    emotion_video_handle_t *handle);
esp_err_t emotion_video_player_deinit(emotion_video_handle_t handle);
esp_err_t emotion_video_player_play_emotion(emotion_video_handle_t handle,
                                            const char *emotion_name);
esp_err_t emotion_video_player_register_frame_callback(emotion_video_handle_t handle,
                                                       emotion_video_frame_cb_t frame_cb,
                                                       void *user_data);

#ifdef __cplusplus
}
#endif

#endif
