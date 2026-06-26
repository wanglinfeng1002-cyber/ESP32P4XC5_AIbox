// -*- coding: utf-8 -*-
#include "app_video.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_init.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static const char *TAG = "AppVideo";

#define APP_VIDEO_MAX_BUFFER_COUNT 3
#define APP_VIDEO_MIN_BUFFER_COUNT 2
#define APP_VIDEO_TASK_STACK_SIZE  (6 * 1024)
#define APP_VIDEO_TASK_PRIORITY    5
typedef struct {
    uint8_t *camera_buffer[APP_VIDEO_MAX_BUFFER_COUNT];
    size_t camera_buf_size;
    uint8_t camera_buf_count;
    uint32_t camera_width;
    uint32_t camera_height;
    uint32_t camera_bytes_per_line;
    uint32_t camera_bytes_per_pixel;
    uint32_t camera_size_image;
    uint32_t camera_pixformat;
    uint8_t camera_mem_mode;
    app_video_frame_operation_cb_t frame_cb;
    TaskHandle_t video_stream_task_handle;
    uint8_t video_task_core_id;
    int video_fd;
    bool video_task_delete;
    void *video_task_user_data;
} app_video_t;

static app_video_t s_video;

static uint32_t get_bytes_per_pixel(uint32_t pixelformat)
{
    switch (pixelformat) {
    case V4L2_PIX_FMT_RGB565:
        return 2;
    case V4L2_PIX_FMT_RGB24:
        return 3;
    case V4L2_PIX_FMT_YUV422P:
        return 2;
    default:
        return 0;
    }
}

esp_err_t app_video_main(i2c_master_bus_handle_t i2c_bus_handle)
{
#if CONFIG_EXAMPLE_ENABLE_MIPI_CSI_CAM_SENSOR
    esp_video_init_csi_config_t csi_config[] = {
        {
            .sccb_config = {
                .init_sccb = true,
                .i2c_config = {
                    .port = CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_PORT,
                    .scl_pin = CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_SCL_PIN,
                    .sda_pin = CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_SDA_PIN,
                },
                .freq = CONFIG_EXAMPLE_MIPI_CSI_SCCB_I2C_FREQ,
            },
            .reset_pin = CONFIG_EXAMPLE_MIPI_CSI_CAM_SENSOR_RESET_PIN,
            .pwdn_pin = CONFIG_EXAMPLE_MIPI_CSI_CAM_SENSOR_PWDN_PIN,
        },
    };

    if (i2c_bus_handle != NULL) {
        csi_config[0].sccb_config.init_sccb = false;
        csi_config[0].sccb_config.i2c_handle = i2c_bus_handle;
    }
#endif

    esp_video_init_config_t cam_config = {
#if CONFIG_EXAMPLE_ENABLE_MIPI_CSI_CAM_SENSOR
        .csi = csi_config,
#endif
    };

    esp_err_t ret = esp_video_init(&cam_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "摄像头初始化失败：动作=esp_video_init，原因=%s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "摄像头初始化完成：设备=%s", APP_VIDEO_CAM_DEV_PATH);
    return ESP_OK;
}

int app_video_open(const char *dev, video_fmt_t init_fmt)
{
    struct v4l2_format format = {0};
    struct v4l2_capability capability = {0};
    const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

#if CONFIG_EXAMPLE_ENABLE_CAM_SENSOR_PIC_VFLIP || CONFIG_EXAMPLE_ENABLE_CAM_SENSOR_PIC_HFLIP
    struct v4l2_ext_controls controls = {0};
    struct v4l2_ext_control control[1] = {0};
#endif

    int fd = open(dev, O_RDONLY);
    if (fd < 0) {
        ESP_LOGE(TAG, "摄像头设备打开失败：设备=%s errno=%d", dev, errno);
        return -1;
    }

    if (ioctl(fd, VIDIOC_QUERYCAP, &capability) != 0) {
        ESP_LOGE(TAG, "摄像头能力查询失败：errno=%d", errno);
        goto fail;
    }

    ESP_LOGI(TAG, "摄像头驱动：driver=%s card=%s bus=%s version=%d.%d.%d",
             capability.driver, capability.card, capability.bus_info,
             (uint16_t)(capability.version >> 16),
             (uint8_t)(capability.version >> 8),
             (uint8_t)capability.version);

    format.type = type;
    if (ioctl(fd, VIDIOC_G_FMT, &format) != 0) {
        ESP_LOGW(TAG, "摄像头格式读取失败，尝试设置默认格式：fmt=0x%08" PRIx32, (uint32_t)init_fmt);
        format.type = type;
        format.fmt.pix.pixelformat = init_fmt;
        if (ioctl(fd, VIDIOC_S_FMT, &format) != 0) {
            ESP_LOGE(TAG, "摄像头格式设置失败：fmt=0x%08" PRIx32 " errno=%d", (uint32_t)init_fmt, errno);
            goto fail;
        }
        memset(&format, 0, sizeof(format));
        format.type = type;
        if (ioctl(fd, VIDIOC_G_FMT, &format) != 0) {
            ESP_LOGE(TAG, "摄像头格式二次读取失败：errno=%d", errno);
            goto fail;
        }
    }

    if (format.fmt.pix.pixelformat != init_fmt) {
        format.fmt.pix.pixelformat = init_fmt;
        if (ioctl(fd, VIDIOC_S_FMT, &format) != 0) {
            ESP_LOGE(TAG, "摄像头 RGB565 输出设置失败：errno=%d", errno);
            goto fail;
        }
        memset(&format, 0, sizeof(format));
        format.type = type;
        if (ioctl(fd, VIDIOC_G_FMT, &format) != 0) {
            ESP_LOGE(TAG, "摄像头 RGB565 格式确认失败：errno=%d", errno);
            goto fail;
        }
    }

    s_video.camera_width = format.fmt.pix.width;
    s_video.camera_height = format.fmt.pix.height;
    s_video.camera_pixformat = format.fmt.pix.pixelformat;
    s_video.camera_bytes_per_line = format.fmt.pix.bytesperline;
    s_video.camera_size_image = format.fmt.pix.sizeimage;
    s_video.camera_bytes_per_pixel = get_bytes_per_pixel(s_video.camera_pixformat);

    if (s_video.camera_bytes_per_line == 0 && s_video.camera_bytes_per_pixel) {
        s_video.camera_bytes_per_line = s_video.camera_width * s_video.camera_bytes_per_pixel;
    }
    if (s_video.camera_size_image == 0 && s_video.camera_bytes_per_line && s_video.camera_height) {
        s_video.camera_size_image = s_video.camera_bytes_per_line * s_video.camera_height;
    }

    ESP_LOGI(TAG, "摄像头格式：%lux%lu fmt=0x%08lx stride=%lu size=%lu",
             (unsigned long)s_video.camera_width,
             (unsigned long)s_video.camera_height,
             (unsigned long)s_video.camera_pixformat,
             (unsigned long)s_video.camera_bytes_per_line,
             (unsigned long)s_video.camera_size_image);

#if CONFIG_EXAMPLE_ENABLE_CAM_SENSOR_PIC_VFLIP
    controls.ctrl_class = V4L2_CTRL_CLASS_USER;
    controls.count = 1;
    controls.controls = control;
    control[0].id = V4L2_CID_VFLIP;
    control[0].value = 1;
    if (ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls) != 0) {
        ESP_LOGW(TAG, "摄像头垂直翻转设置失败：errno=%d", errno);
    }
#endif

#if CONFIG_EXAMPLE_ENABLE_CAM_SENSOR_PIC_HFLIP
    controls.ctrl_class = V4L2_CTRL_CLASS_USER;
    controls.count = 1;
    controls.controls = control;
    control[0].id = V4L2_CID_HFLIP;
    control[0].value = 1;
    if (ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls) != 0) {
        ESP_LOGW(TAG, "摄像头水平翻转设置失败：errno=%d", errno);
    }
#endif

    return fd;

fail:
    close(fd);
    return -1;
}

esp_err_t app_video_set_bufs(int video_fd, uint32_t fb_num, const void **fb)
{
    if (fb_num > APP_VIDEO_MAX_BUFFER_COUNT || fb_num < APP_VIDEO_MIN_BUFFER_COUNT) {
        ESP_LOGE(TAG, "摄像头缓冲数量非法：count=%lu", (unsigned long)fb_num);
        return ESP_FAIL;
    }

    struct v4l2_requestbuffers req = {0};
    req.count = fb_num;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = fb ? V4L2_MEMORY_USERPTR : V4L2_MEMORY_MMAP;
    s_video.camera_buf_count = fb_num;
    s_video.camera_mem_mode = req.memory;

    if (ioctl(video_fd, VIDIOC_REQBUFS, &req) != 0) {
        ESP_LOGE(TAG, "摄像头缓冲申请失败：errno=%d", errno);
        return ESP_FAIL;
    }

    for (uint32_t i = 0; i < fb_num; i++) {
        struct v4l2_buffer buf = {0};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = req.memory;
        buf.index = i;

        if (ioctl(video_fd, VIDIOC_QUERYBUF, &buf) != 0) {
            ESP_LOGE(TAG, "摄像头缓冲查询失败：index=%lu errno=%d", (unsigned long)i, errno);
            return ESP_FAIL;
        }

        if (req.memory == V4L2_MEMORY_MMAP) {
            s_video.camera_buffer[i] = mmap(NULL, buf.length, PROT_READ | PROT_WRITE,
                                            MAP_SHARED, video_fd, buf.m.offset);
            if (s_video.camera_buffer[i] == MAP_FAILED || s_video.camera_buffer[i] == NULL) {
                ESP_LOGE(TAG, "摄像头缓冲映射失败：index=%lu errno=%d", (unsigned long)i, errno);
                s_video.camera_buffer[i] = NULL;
                return ESP_FAIL;
            }
        } else {
            if (!fb[i]) {
                ESP_LOGE(TAG, "摄像头用户缓冲为空：index=%lu", (unsigned long)i);
                return ESP_FAIL;
            }
            buf.m.userptr = (unsigned long)fb[i];
            buf.length = s_video.camera_size_image ? s_video.camera_size_image : buf.length;
            s_video.camera_buffer[i] = (uint8_t *)fb[i];
        }

        s_video.camera_buf_size = s_video.camera_size_image ? s_video.camera_size_image : buf.length;

        if (ioctl(video_fd, VIDIOC_QBUF, &buf) != 0) {
            ESP_LOGE(TAG, "摄像头缓冲入队失败：index=%lu errno=%d", (unsigned long)i, errno);
            return ESP_FAIL;
        }
    }

    ESP_LOGI(TAG, "摄像头缓冲就绪：count=%lu size=%lu memory=%u",
             (unsigned long)fb_num, (unsigned long)s_video.camera_buf_size, s_video.camera_mem_mode);
    return ESP_OK;
}

esp_err_t app_video_get_bufs(int fb_num, void **fb)
{
    if (fb_num > APP_VIDEO_MAX_BUFFER_COUNT || fb_num < APP_VIDEO_MIN_BUFFER_COUNT || fb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < fb_num; i++) {
        if (s_video.camera_buffer[i] == NULL) {
            return ESP_FAIL;
        }
        fb[i] = s_video.camera_buffer[i];
    }
    return ESP_OK;
}

uint32_t app_video_get_buf_size(void)
{
    if (s_video.camera_size_image) {
        return s_video.camera_size_image;
    }
    uint32_t bpp = s_video.camera_bytes_per_pixel ? s_video.camera_bytes_per_pixel :
                   (APP_VIDEO_FMT == APP_VIDEO_FMT_RGB565 ? 2 : 3);
    return s_video.camera_width * s_video.camera_height * bpp;
}

uint32_t app_video_get_bytes_per_line(void)
{
    if (s_video.camera_bytes_per_line) {
        return s_video.camera_bytes_per_line;
    }
    uint32_t bpp = s_video.camera_bytes_per_pixel ? s_video.camera_bytes_per_pixel :
                   (APP_VIDEO_FMT == APP_VIDEO_FMT_RGB565 ? 2 : 3);
    return s_video.camera_width * bpp;
}

static esp_err_t video_stream_start(int video_fd)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(video_fd, VIDIOC_STREAMON, &type) != 0) {
        ESP_LOGE(TAG, "摄像头视频流启动失败：errno=%d", errno);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "摄像头视频流已启动");
    return ESP_OK;
}

static esp_err_t video_stream_stop(int video_fd)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(video_fd, VIDIOC_STREAMOFF, &type) != 0) {
        ESP_LOGE(TAG, "摄像头视频流停止失败：errno=%d", errno);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "摄像头视频流已停止");
    return ESP_OK;
}

static void video_stream_task(void *arg)
{
    int video_fd = *((int *)arg);
    int64_t fps_start_us = esp_timer_get_time();
    uint32_t frame_count = 0;

    while (true) {
        struct v4l2_buffer buf = {0};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = s_video.camera_mem_mode;

        if (ioctl(video_fd, VIDIOC_DQBUF, &buf) != 0) {
            ESP_LOGE(TAG, "摄像头取帧失败：errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        // 仅处理完成且无错误的帧（对齐乐鑫官方示例对 V4L2_BUF_FLAG_DONE/ERROR 的判断），
        // 避免坏帧/残帧被送去显示。
        const uint8_t index = buf.index;
        const bool frame_ok = (buf.flags & V4L2_BUF_FLAG_DONE) &&
                              !(buf.flags & V4L2_BUF_FLAG_ERROR) &&
                              index < s_video.camera_buf_count;

        if (frame_ok && s_video.frame_cb) {
            // frame_cb 内部用 PPA 把整帧硬件缩放拷贝到独立输出缓冲，返回后相机缓冲即可
            // 立即归还，无需再持有上一帧（不存在 DMA 覆写正在显示缓冲的竞态）。
            s_video.frame_cb(s_video.camera_buffer[index], index,
                             s_video.camera_width, s_video.camera_height,
                             s_video.camera_buf_size, s_video.video_task_user_data);

            frame_count++;
#if CONFIG_EXAMPLE_ENABLE_PRINT_FPS_RATE_VALUE
            int64_t now_us = esp_timer_get_time();
            if (now_us - fps_start_us >= 2000000) {
                float fps = frame_count * 1000000.0f / (float)(now_us - fps_start_us);
                ESP_LOGI(TAG, "摄像头预览帧率：%.1f fps", fps);
                frame_count = 0;
                fps_start_us = now_us;
            }
#endif
        }

        if (ioctl(video_fd, VIDIOC_QBUF, &buf) != 0) {
            ESP_LOGE(TAG, "摄像头归还缓冲失败：errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        if (s_video.video_task_delete) {
            s_video.video_task_delete = false;
            video_stream_stop(video_fd);
            s_video.video_stream_task_handle = NULL;
            vTaskDelete(NULL);
        }
    }
}

esp_err_t app_video_stream_task_start(int video_fd, int core_id, void *user_data)
{
    if (s_video.video_stream_task_handle != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(video_stream_start(video_fd), TAG, "摄像头视频流启动失败");

    s_video.video_fd = video_fd;
    s_video.video_task_core_id = core_id;
    s_video.video_task_user_data = user_data;

    BaseType_t ok = xTaskCreatePinnedToCore(video_stream_task, "ov2710_stream",
                                            APP_VIDEO_TASK_STACK_SIZE,
                                            &s_video.video_fd,
                                            APP_VIDEO_TASK_PRIORITY,
                                            &s_video.video_stream_task_handle,
                                            core_id);
    if (ok != pdPASS) {
        s_video.video_stream_task_handle = NULL;
        video_stream_stop(video_fd);
        ESP_LOGE(TAG, "摄像头视频任务创建失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t app_video_stream_task_stop(int video_fd)
{
    (void)video_fd;
    if (s_video.video_stream_task_handle == NULL) {
        return ESP_OK;
    }
    s_video.video_task_delete = true;
    return ESP_OK;
}

esp_err_t app_video_register_frame_operation_cb(app_video_frame_operation_cb_t operation_cb)
{
    s_video.frame_cb = operation_cb;
    return ESP_OK;
}
