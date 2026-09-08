/**
 * @file usb_device_app.c
 * @brief 基于乐鑫 USB 扩展屏示例的 TinyUSB vendor 设备端
 */

#include "usb_device_app.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include "app_page_runtime.h"
#include "device/usbd.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_private/usb_phy.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"
#include "usb_descriptors.h"
#include "usb_display.h"
#include "usb_frame.h"

static const char *TAG = "usb_device";
static frame_t *s_current_frame = NULL;
static bool s_device_started = false;
static bool s_vendor_started = false;
static bool s_frame_pool_ready = false;
static bool s_logged_first_frame = false;
static uint32_t s_skip_full_count = 0;
static uint32_t s_oversize_frame_count = 0;
static TaskHandle_t s_tusb_task = NULL;
static TaskHandle_t s_transfer_task = NULL;
static volatile bool s_transfer_running = false;

#define USB_VENDOR_RX_BUFSIZE VENDOR_BUF_SIZE

#define UDISP_TYPE_RGB565 0
#define UDISP_TYPE_RGB888 1
#define UDISP_TYPE_YUV420 2
#define UDISP_TYPE_JPG 3
#define UDISP_TYPE_END 0xff

typedef struct {
    uint16_t crc16;
    uint8_t type;
    uint8_t cmd;
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    uint32_t frame_id: 10;
    uint32_t payload_total: 22;
} __attribute__((packed)) udisp_frame_header_t;

static void usb_phy_init(void)
{
    usb_phy_handle_t phy_hdl = NULL;
    usb_phy_config_t phy_conf = {
        .controller = USB_PHY_CTRL_OTG,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .target = USB_PHY_TARGET_INT,
    };
    ESP_ERROR_CHECK(usb_new_phy(&phy_conf, &phy_hdl));
}

static void tusb_device_task(void *arg)
{
    (void)arg;
    while (1) {
        tud_task();
        // 🧵 TinyUSB 轮询后主动让出 CPU，避免副屏任务空转抢占 LVGL 刷新
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static void transfer_task(void *arg)
{
    (void)arg;

    ESP_LOGI(TAG, "🧵 USB 副屏帧转发任务启动");
    while (s_transfer_running) {
        frame_t *frame = frame_get_latest_filled_timeout(50);
        if (frame) {
            usb_display_draw_frame(frame->info.type, frame->data, frame->info.total,
                                   frame->info.width, frame->info.height);
            frame_return_empty(frame);
        }
    }
    ESP_LOGI(TAG, "🧹 USB 副屏帧转发任务已退出");
    s_transfer_task = NULL;
    app_page_runtime_untrack_current_task();
    vTaskDelete(NULL);
}

static bool buffer_skip(frame_info_t *frame_info, uint32_t len)
{
    if (frame_info->received + len >= frame_info->total) {
        return true;
    }
    frame_info->received += len;
    return false;
}

static bool buffer_fill(frame_t *frame, uint8_t *buf, uint32_t len)
{
    if (!frame || len == 0) {
        return false;
    }

    if (frame_add_data(frame, buf, len) != ESP_OK) {
        return false;
    }

    frame->info.received += len;
    if (frame->info.received >= frame->info.total) {
        frame_send_filled(frame);
        return true;
    }
    return false;
}

static void start_skip_frame(frame_info_t *frame_info, bool *skip_frame,
                             uint32_t total, uint32_t already_read)
{
    memset(frame_info, 0, sizeof(*frame_info));
    frame_info->total = total;
    *skip_frame = !buffer_skip(frame_info, already_read);
}

void tud_vendor_rx_cb(uint8_t itf, uint8_t const *buffer, uint16_t bufsize)
{
    (void)buffer;
    (void)bufsize;

    static uint8_t rx_buf[USB_VENDOR_RX_BUFSIZE];
    static bool skip_frame = false;
    static frame_info_t skip_frame_info = {0};

    if (!s_vendor_started || !s_frame_pool_ready) {
        while (tud_vendor_n_available(itf)) {
            (void)tud_vendor_n_read(itf, rx_buf, USB_VENDOR_RX_BUFSIZE);
        }
        return;
    }

    while (tud_vendor_n_available(itf)) {
        int read_res = tud_vendor_n_read(itf, rx_buf, USB_VENDOR_RX_BUFSIZE);
        if (read_res <= 0) {
            continue;
        }

        if (!s_current_frame && !skip_frame) {
            if ((uint32_t)read_res < sizeof(udisp_frame_header_t)) {
                ESP_LOGW(TAG, "⚠️ USB 包头长度不足: %d", read_res);
                continue;
            }

            udisp_frame_header_t *header = (udisp_frame_header_t *)rx_buf;
            if (header->type == UDISP_TYPE_END) {
                continue;
            }

            if ((header->type != UDISP_TYPE_JPG &&
                 header->type != UDISP_TYPE_RGB565 &&
                 header->type != UDISP_TYPE_RGB888) ||
                header->x != 0 || header->y != 0 ||
                header->width == 0 || header->height == 0 ||
                header->payload_total == 0 ||
                (uint32_t)header->width * header->height >
                (uint32_t)USB_DISPLAY_LOGICAL_W * USB_DISPLAY_LOGICAL_H) {
                ESP_LOGW(TAG, "⚠️ 丢弃不支持帧: type=%u %ux%u total=%" PRIu32,
                         header->type, header->width, header->height, header->payload_total);
                start_skip_frame(&skip_frame_info, &skip_frame,
                                 header->payload_total,
                                 read_res - sizeof(udisp_frame_header_t));
                continue;
            }

            if (header->payload_total > CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B) {
                s_oversize_frame_count++;
                if ((s_oversize_frame_count % 30) == 1) {
                    ESP_LOGW(TAG,
                             "⚠️ Windows 推送帧超过输入缓冲，跳过: type=%u %ux%u total=%" PRIu32
                             " limit=%u count=%" PRIu32,
                             header->type, header->width, header->height,
                             header->payload_total,
                             (unsigned)CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B,
                             s_oversize_frame_count);
                    usb_display_show_status("Windows 推送帧过大，已跳过");
                }
                start_skip_frame(&skip_frame_info, &skip_frame,
                                 header->payload_total,
                                 read_res - sizeof(udisp_frame_header_t));
                continue;
            }

            static int fps_count = 0;
            static int64_t start_time = 0;
            fps_count++;
            if (fps_count == 50) {
                int64_t now = esp_timer_get_time();
                if (start_time != 0) {
                    ESP_LOGI(TAG, "📊 USB 输入帧率: %.2f FPS",
                             1000000.0f / ((now - start_time) / 50.0f));
                }
                start_time = now;
                fps_count = 0;
            }

            s_current_frame = frame_get_empty();
            if (s_current_frame) {
                if (!s_logged_first_frame) {
                    ESP_LOGI(TAG, "📊 收到首个 USB 画面帧: type=%u %ux%u total=%" PRIu32,
                             header->type, header->width, header->height, header->payload_total);
                    usb_display_show_status("已收到 Windows 画面帧，正在显示...");
                    s_logged_first_frame = true;
                }
                s_current_frame->info.type = header->type;
                s_current_frame->info.width = header->width;
                s_current_frame->info.height = header->height;
                s_current_frame->info.total = header->payload_total;
                s_current_frame->info.received = 0;

                uint32_t payload_len = read_res - sizeof(udisp_frame_header_t);
                if (buffer_fill(s_current_frame, &rx_buf[sizeof(udisp_frame_header_t)], payload_len)) {
                    s_current_frame = NULL;
                }
            } else {
                start_skip_frame(&skip_frame_info, &skip_frame,
                                 header->payload_total,
                                 read_res - sizeof(udisp_frame_header_t));
                s_skip_full_count++;
                if ((s_skip_full_count % 100) == 1) {
                    ESP_LOGW(TAG, "⚠️ 空帧耗尽，已累计跳过 %" PRIu32 " 帧", s_skip_full_count);
                }
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        } else if (skip_frame) {
            if (buffer_skip(&skip_frame_info, read_res)) {
                s_current_frame = NULL;
                skip_frame = false;
            }
        } else {
            if (buffer_fill(s_current_frame, rx_buf, read_res)) {
                s_current_frame = NULL;
            }
        }
    }
}

esp_err_t usb_vendor_app_init(void)
{
    if (s_vendor_started && s_transfer_task) {
        return ESP_OK;
    }
    if (!s_frame_pool_ready) {
        // 💾 保留 2 帧，允许软件解码期间继续接收下一帧，降低空帧耗尽概率
        ESP_RETURN_ON_ERROR(frame_allocate(2, CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B),
                            TAG, "❌ USB 副屏输入帧池创建失败");
        s_frame_pool_ready = true;
    }
    if (s_current_frame) {
        frame_return_empty(s_current_frame);
        s_current_frame = NULL;
    }
    s_transfer_running = true;
    BaseType_t ret = xTaskCreatePinnedToCore(transfer_task, "usb_transfer",
                                             4096, NULL,
                                             CONFIG_VENDOR_TASK_PRIORITY,
                                             &s_transfer_task, 1);
    if (ret != pdPASS) {
        s_transfer_running = false;
        s_transfer_task = NULL;
        ESP_LOGE(TAG, "❌ USB 帧转发任务创建失败");
        return ESP_ERR_NO_MEM;
    }
    s_vendor_started = true;
    app_page_runtime_track_task(APP_PAGE_SECONDARY_DISPLAY, "usb_transfer",
                                s_transfer_task);
    return ESP_OK;
}

esp_err_t usb_device_app_init(void)
{
    if (s_device_started) {
        return usb_vendor_app_init();
    }
    ESP_LOGI(TAG, "🔌 初始化 TinyUSB vendor 副屏设备");

    usb_phy_init();
    ESP_RETURN_ON_FALSE(tusb_init(), ESP_FAIL, TAG, "❌ TinyUSB 初始化失败");
    ESP_RETURN_ON_ERROR(usb_vendor_app_init(), TAG, "❌ USB vendor 副屏接口初始化失败");

    BaseType_t ret = xTaskCreate(tusb_device_task, "tusb_device", 4096, NULL,
                                 CONFIG_USB_TASK_PRIORITY, &s_tusb_task);
    ESP_RETURN_ON_FALSE(ret == pdPASS, ESP_ERR_NO_MEM, TAG, "❌ TinyUSB 任务创建失败");

    s_device_started = true;
    ESP_LOGI(TAG, "✅ TinyUSB vendor 副屏设备已枚举准备");
    return ESP_OK;
}

void usb_device_app_stop_page(void)
{
    if (!s_vendor_started && !s_transfer_task) {
        return;
    }

    ESP_LOGI(TAG, "🧹 停止 USB 副屏页面帧转发");
    s_vendor_started = false;
    s_transfer_running = false;

    int waited_ms = 0;
    while (s_transfer_task && waited_ms < 800) {
        vTaskDelay(pdMS_TO_TICKS(20));
        waited_ms += 20;
    }

    if (s_transfer_task) {
        ESP_LOGW(TAG, "⚠️ USB 副屏帧转发任务退出等待超时");
    } else {
        ESP_LOGI(TAG, "✅ USB 副屏页面帧转发已停止 waited=%dms", waited_ms);
    }
}

void tud_mount_cb(void)
{
    ESP_LOGI(TAG, "🔌 USB 已挂载");
    usb_display_show_status("USB 已连接，等待 Windows 驱动推送画面...");
}

void tud_umount_cb(void)
{
    ESP_LOGI(TAG, "🔌 USB 已断开");
    usb_display_show_status("USB 已断开，请检查连接或重新插拔");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    ESP_LOGI(TAG, "⏳ USB 总线挂起");
    usb_display_show_status("USB 总线挂起，等待 Windows 恢复");
}

void tud_resume_cb(void)
{
    ESP_LOGI(TAG, "✅ USB 总线恢复");
    usb_display_show_status("USB 已恢复，等待 Windows 驱动推送画面...");
}
