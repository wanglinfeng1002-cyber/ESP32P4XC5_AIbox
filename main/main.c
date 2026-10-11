// -*- coding: utf-8 -*-
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_hosted.h"
#include "esp_wifi_remote.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "c5_sdio_flasher.h"
#include "pmu_axp2101.h"
#include "sc7a20.h"
#include "sd_scanner.h"

#include "axs15260_lcd.h"
#include "panel_select.h"
#include "es8389_sound.h"
#include "usb_screen/usb_screen.h"


static const char *TAG = "P4_HOST_WIFI";

static int compare_ap_by_rssi(const void *lhs, const void *rhs)
{
    const wifi_ap_record_t *a = (const wifi_ap_record_t *)lhs;
    const wifi_ap_record_t *b = (const wifi_ap_record_t *)rhs;

    return b->rssi - a->rssi;
}

static bool same_ssid(const wifi_ap_record_t *a, const wifi_ap_record_t *b)
{
    return strncmp((const char *)a->ssid, (const char *)b->ssid, sizeof(a->ssid)) == 0;
}

static bool ssid_already_seen(const wifi_ap_record_t *records, size_t count, const wifi_ap_record_t *candidate)
{
    for (size_t i = 0; i < count; i++) {
        if (same_ssid(&records[i], candidate)) {
            return true;
        }
    }

    return false;
}

static const char *auth_mode_name(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:
        return "OPEN";
    case WIFI_AUTH_WEP:
        return "WEP";
    case WIFI_AUTH_WPA_PSK:
        return "WPA";
    case WIFI_AUTH_WPA2_PSK:
        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE:
        return "WPA2-ENT";
    case WIFI_AUTH_WPA3_PSK:
        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "WPA2/WPA3";
    case WIFI_AUTH_WAPI_PSK:
        return "WAPI";
    case WIFI_AUTH_OWE:
        return "OWE";
    default:
        return "UNKNOWN";
    }
}

static void print_scan_results(void)
{
    uint16_t ap_count = 0;
    esp_err_t err = esp_wifi_remote_scan_get_ap_num(&ap_count);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "获取扫描到的 AP 数量失败：%s", esp_err_to_name(err));
        return;
    }

    if (ap_count == 0) {
        ESP_LOGW(TAG, "本次扫描没有发现 WiFi 热点");
        return;
    }

    uint16_t max_records = ap_count;
    if (max_records > CONFIG_P4_HOSTED_WIFI_SCAN_MAX_APS) {
        max_records = CONFIG_P4_HOSTED_WIFI_SCAN_MAX_APS;
    }

    wifi_ap_record_t *records = calloc(max_records, sizeof(wifi_ap_record_t));
    if (records == NULL) {
        ESP_LOGE(TAG, "申请 AP 结果缓冲失败：数量=%u", max_records);
        return;
    }

    uint16_t fetched = max_records;
    err = esp_wifi_remote_scan_get_ap_records(&fetched, records);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取 AP 扫描结果失败：%s", esp_err_to_name(err));
        free(records);
        return;
    }

    qsort(records, fetched, sizeof(wifi_ap_record_t), compare_ap_by_rssi);

    ESP_LOGI(TAG, "扫描完成：共发现 %u 个热点，最多显示 %u 个，按 RSSI 从强到弱排序", ap_count, fetched);
    ESP_LOGI(TAG, "%-32s  %5s  %4s  %-9s  %s", "SSID", "RSSI", "CH", "AUTH", "BSSID");

    size_t printed = 0;
    for (uint16_t i = 0; i < fetched; i++) {
        if (records[i].ssid[0] == '\0') {
            continue;
        }
        if (ssid_already_seen(records, i, &records[i])) {
            continue;
        }

        ESP_LOGI(TAG, "%-32s  %5d  %4u  %-9s  %02X:%02X:%02X:%02X:%02X:%02X",
                 (const char *)records[i].ssid,
                 records[i].rssi,
                 records[i].primary,
                 auth_mode_name(records[i].authmode),
                 records[i].bssid[0],
                 records[i].bssid[1],
                 records[i].bssid[2],
                 records[i].bssid[3],
                 records[i].bssid[4],
                 records[i].bssid[5]);
        printed++;
    }

    ESP_LOGI(TAG, "去重后显示 %u 个 SSID", (unsigned int)printed);
    free(records);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE) {
        ESP_LOGI(TAG, "收到 WiFi 扫描完成事件");
        print_scan_results();
        return;
    }

    ESP_LOGI(TAG, "收到 WiFi 事件：base=%s id=%ld", event_base, event_id);
}

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 需要擦除后重新初始化：%s", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "擦除 NVS 失败");
        err = nvs_flash_init();
    }

    return err;
}

// 单次尝试：失败就打印日志并返回错误，不再无限复位重连（交由 app_main 停下）。
static esp_err_t init_wifi_remote_once(const wifi_init_config_t *cfg)
{
    esp_err_t err = esp_wifi_remote_init(cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ESP-Hosted SDIO 链路初始化失败：%s", esp_err_to_name(err));
        ESP_LOGE(TAG, "已停止，不再复位重试。若是 io_reset/0x108(CRC) 类错误，重点查 CMD(IO19)/CLK(IO18)/公共地；");
        ESP_LOGE(TAG, "若是 send_op_cond/0x107(超时)，确认 C5 已作为 SDIO Slave 正常启动、BOOT/GPIO28 不为低。");
        return err;
    }
    ESP_LOGI(TAG, "ESP-Hosted SDIO 链路初始化完成");
    return ESP_OK;
}

static esp_err_t start_wifi_remote_once(void)
{
    esp_err_t err = esp_wifi_remote_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动 Hosted WiFi 失败：%s，已停止（不重试）", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart");
    return ESP_OK;
}

static void wifi_scan_task(void *arg)
{
    (void)arg;

    while (true) {
        wifi_scan_config_t scan_config = {
            .ssid = NULL,
            .bssid = NULL,
            .channel = 0,
            .show_hidden = true,
            .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        };

        ESP_LOGI(TAG, "开始发起 WiFi 扫描");
        esp_err_t err = esp_wifi_remote_scan_start(&scan_config, false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "发起 WiFi 扫描失败：%s", esp_err_to_name(err));
        }

        vTaskDelay(pdMS_TO_TICKS(CONFIG_P4_HOSTED_WIFI_SCAN_INTERVAL_MS));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "P4 Hosted WiFi 扫描 Host 启动，匹配 C5 ESP-Hosted 2.12.9");
    ESP_LOGI(TAG, "SDIO Host 引脚：D0=14 D1=15 D2=16 D3=17 CLK=18 CMD=19，C5 复位脚=54，C5 BOOT 释放脚=%d",
             CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO);

    ESP_ERROR_CHECK(init_nvs());

#if CONFIG_P4_SC7A20_TEST_ENABLE
    // SC7A20 加速度计挂在 I2C0（IO7/IO8），与 SDIO/SD 卡无引脚冲突；失败只报错不阻塞启动
    sc7a20_test_start((gpio_num_t)CONFIG_P4_SC7A20_I2C_SDA_GPIO,
                      (gpio_num_t)CONFIG_P4_SC7A20_I2C_SCL_GPIO);
#endif

#if CONFIG_P4_AXP2101_IRQ_TEST_ENABLE
    // AXP2101 在 I2C1（IO28/29），只读状态 + 中断测试，不改任何电源轨；失败不阻塞启动
    axp2101_irq_test_start((gpio_num_t)CONFIG_P4_AXP2101_I2C_SDA_GPIO,
                           (gpio_num_t)CONFIG_P4_AXP2101_I2C_SCL_GPIO,
                           (gpio_num_t)CONFIG_P4_AXP2101_IRQ_GPIO);
#endif

#if CONFIG_P4_ES8389_ENABLE
    // ES8389 挂在 I2C0（IO7/IO8），I2S 输出到板载功放（PA=IO31）
    i2c_master_bus_handle_t i2c0_bus = sc7a20_get_i2c_bus();
    if (i2c0_bus == NULL) {
        const i2c_master_bus_config_t i2c0_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = (gpio_num_t)CONFIG_P4_SC7A20_I2C_SDA_GPIO,
            .scl_io_num = (gpio_num_t)CONFIG_P4_SC7A20_I2C_SCL_GPIO,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        i2c_new_master_bus(&i2c0_cfg, &i2c0_bus);
    }
    if (i2c0_bus != NULL && es8389_sound_init(i2c0_bus) == ESP_OK) {
        es8389_sound_play_boot_sound();
    }
#endif

    // 按工程配置初始化面板。
    esp_lcd_panel_handle_t lcd_panel = NULL;
    esp_lcd_panel_io_handle_t lcd_io = NULL;
    if (panel_lcd_init(&lcd_panel, &lcd_io) != ESP_OK) {
        ESP_LOGE(TAG, "❌ " PANEL_NAME "屏幕初始化失败");
    } else {
        panel_lcd_set_backlight(true);
        ESP_LOGI(TAG, "🖥️ " PANEL_NAME "屏幕初始化成功并开启背光");
    }

#if CONFIG_APP_USB_SCREEN_MODE
    if (lcd_panel != NULL) {
        i2c_master_bus_handle_t touch_i2c = pmu_axp2101_get_i2c_bus();
        esp_err_t usb_ret = usb_screen_start(lcd_panel, touch_i2c);
        if (usb_ret != ESP_OK) {
            ESP_LOGE(TAG, "❌ USB 副屏启动失败：%s", esp_err_to_name(usb_ret));
        } else {
            ESP_LOGI(TAG, "🔌 USB 副屏服务已就绪（PC 识别扩展屏/HID触摸/MSC U盘）");
        }
    }
#endif


    // P4X 板上 C5 ROM SDIO 下载模式可用（旧 v1.x 板因 C5 GPIO25/MTDI strap 悬空不通），
    // 默认开启首刷：NVS 指纹缺失或不匹配时以 1-bit / 10 MHz 烧入内嵌 C5 镜像，
    // 随后把 C5 BOOT/GPIO28 释放为高。U14 排针 UART 烧录保留为备用手段。
    // 首刷失败只警告并继续：C5 里可能已有可用固件。
    bool c5_was_flashed = false;
    esp_err_t err = c5_sdio_flash_if_needed(&c5_was_flashed);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "C5 SDIO 首刷未完成：%s；继续尝试连接 C5 上已有的固件"
                      "（空片请通过 U14 排针用 UART 烧录）", esp_err_to_name(err));
    }
    if (c5_was_flashed) {
        ESP_LOGI(TAG, "C5 首次固件烧录成功，开始切换到 ESP-Hosted SDIO Host");
    }

    // esp_hosted 的自动构造入口已在根 CMakeLists 中移除，避免它抢先占用 SDMMC Host。
    // esp_hosted_init() 返回成功时已同步创建 SDMMC Host 控制器并添加 Slot 1，
    // SD 卡挂载依赖这个控制器（见 sd_scanner.c 的官方示例 workaround），因此这里失败只能停止。
    err = esp_hosted_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "显式初始化 ESP-Hosted 传输层失败：%s；SDMMC Host 未创建，WiFi 与 SD卡均跳过",
                 esp_err_to_name(err));
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    // 参照官方示例 host_sdcard_with_hosted 的顺序：Hosted/WiFi 在前，SD 卡在后。
    // WiFi 失败时控制器仍由 Hosted 持有，SD 卡照常挂载，便于板级验收分别定位。
    bool wifi_ready = false;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (init_wifi_remote_once(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "SDIO 通讯未建立，WiFi 停止（不复位、不重连），继续挂载 SD卡。修好硬件后重新上电即可。");
    } else {
        ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                            WIFI_EVENT_SCAN_DONE,
                                                            wifi_event_handler,
                                                            NULL,
                                                            NULL));
        ESP_ERROR_CHECK(esp_wifi_remote_set_mode(WIFI_MODE_STA));

        if (start_wifi_remote_once() != ESP_OK) {
            ESP_LOGW(TAG, "Hosted WiFi 启动失败，WiFi 停止，继续挂载 SD卡。");
        } else {
            wifi_ready = true;
        }
    }

    // ESP32-P4 的 SDMMC Host 由两个硬件 Slot 共享：
    // Slot 1 连接 C5 Hosted SDIO，Slot 0 连接 SD 卡。卸载时靠 DEINIT_ARG 只释放 Slot 0。
    // 挂载后不能再调用 esp_hosted_deinit()：其内部全局 sdmmc_host_deinit() 会连 Slot 0 一起移除。
    err = sd_scanner_init_and_scan();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ SD卡 Slot 0 初始化或扫描失败：%s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "✅ SD卡 Slot 0 已挂载，正在与 Hosted Slot 1 共享 SDMMC Host");
    }

    if (!wifi_ready) {
        ESP_LOGW(TAG, "WiFi 未就绪，不启动周期扫描任务");
        return;
    }

    BaseType_t created = xTaskCreate(wifi_scan_task,
                                     "wifi_scan",
                                     8192,
                                     NULL,
                                     4,
                                     NULL);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "创建 WiFi 扫描任务失败");
        return;
    }

    ESP_LOGI(TAG, "WiFi 扫描任务已启动，扫描间隔 %d ms", CONFIG_P4_HOSTED_WIFI_SCAN_INTERVAL_MS);
}
