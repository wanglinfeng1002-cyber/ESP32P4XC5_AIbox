// -*- coding: utf-8 -*-
#ifndef APP_VIDEO_H
#define APP_VIDEO_H

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_video_device.h"
#include "linux/videodev2.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_VIDEO_FMT_RAW8 = V4L2_PIX_FMT_SBGGR8,
    APP_VIDEO_FMT_RAW10 = V4L2_PIX_FMT_SBGGR10,
    APP_VIDEO_FMT_GREY = V4L2_PIX_FMT_GREY,
    APP_VIDEO_FMT_RGB565 = V4L2_PIX_FMT_RGB565,
    APP_VIDEO_FMT_RGB888 = V4L2_PIX_FMT_RGB24,
    APP_VIDEO_FMT_YUV422 = V4L2_PIX_FMT_YUV422P,
    APP_VIDEO_FMT_YUV420 = V4L2_PIX_FMT_YUV420,
} video_fmt_t;

#define APP_VIDEO_CAM_DEV_PATH ESP_VIDEO_MIPI_CSI_DEVICE_NAME

#if CONFIG_LCD_PIXEL_FORMAT_RGB565
#define APP_VIDEO_FMT APP_VIDEO_FMT_RGB565
#elif CONFIG_LCD_PIXEL_FORMAT_RGB888
#define APP_VIDEO_FMT APP_VIDEO_FMT_RGB888
#else
#define APP_VIDEO_FMT APP_VIDEO_FMT_RGB565
#endif

typedef void (*app_video_frame_operation_cb_t)(uint8_t *camera_buf,
                                               uint8_t camera_buf_index,
                                               uint32_t camera_width,
                                               uint32_t camera_height,
                                               size_t camera_buf_len,
                                               void *user_data);

esp_err_t app_video_main(i2c_master_bus_handle_t i2c_bus_handle);
int app_video_open(const char *dev, video_fmt_t init_fmt);
esp_err_t app_video_set_bufs(int video_fd, uint32_t fb_num, const void **fb);
esp_err_t app_video_get_bufs(int fb_num, void **fb);
uint32_t app_video_get_buf_size(void);
uint32_t app_video_get_bytes_per_line(void);
esp_err_t app_video_stream_task_start(int video_fd, int core_id, void *user_data);
esp_err_t app_video_stream_task_stop(int video_fd);
esp_err_t app_video_register_frame_operation_cb(app_video_frame_operation_cb_t operation_cb);

#ifdef __cplusplus
}
#endif

#endif
