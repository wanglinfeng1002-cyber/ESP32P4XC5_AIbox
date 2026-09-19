// -*- coding: utf-8 -*-
#include "c5_sdio_flasher.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp32_sdio_port.h"
#include "esp_check.h"
#include "esp_loader.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#define C5_FLASH_NAMESPACE "c5_flasher"
#define C5_FLASH_MARKER_KEY "fw_marker"
#define C5_FLASH_BLOCK_SIZE 1024U

#ifndef C5_FW_MARKER
#error "C5_FW_MARKER 必须由 main/CMakeLists.txt 根据内嵌固件生成"
#endif

#ifndef C5_FW_SHA256
#define C5_FW_SHA256 "unknown"
#endif

static const char *TAG = "C5_SDIO_FLASH";

#if CONFIG_P4_HOSTED_C5_FIRST_FLASH_ENABLE
extern const uint8_t c5_bootloader_start[] asm("_binary_bootloader_bin_start");
extern const uint8_t c5_bootloader_end[] asm("_binary_bootloader_bin_end");
extern const uint8_t c5_partition_table_start[] asm("_binary_partition_table_bin_start");
extern const uint8_t c5_partition_table_end[] asm("_binary_partition_table_bin_end");
extern const uint8_t c5_ota_data_start[] asm("_binary_ota_data_initial_bin_start");
extern const uint8_t c5_ota_data_end[] asm("_binary_ota_data_initial_bin_end");
extern const uint8_t c5_network_adapter_start[] asm("_binary_network_adapter_bin_start");
extern const uint8_t c5_network_adapter_end[] asm("_binary_network_adapter_bin_end");

typedef struct {
    const char *name;
    uint32_t offset;
    const uint8_t *start;
    const uint8_t *end;
} c5_flash_segment_t;

static const c5_flash_segment_t C5_FLASH_SEGMENTS[] = {
    {"bootloader", 0x2000, c5_bootloader_start, c5_bootloader_end},
    {"partition_table", 0xC000, c5_partition_table_start, c5_partition_table_end},
    {"ota_data_initial", 0x16000, c5_ota_data_start, c5_ota_data_end},
    {"network_adapter", 0x20000, c5_network_adapter_start, c5_network_adapter_end},
};

static uint8_t s_flash_payload[C5_FLASH_BLOCK_SIZE] __attribute__((aligned(4)));

static const char *loader_error_name(esp_loader_error_t error)
{
    switch (error) {
    case ESP_LOADER_SUCCESS:
        return "成功";
    case ESP_LOADER_ERROR_FAIL:
        return "通用失败";
    case ESP_LOADER_ERROR_TIMEOUT:
        return "超时";
    case ESP_LOADER_ERROR_IMAGE_SIZE:
        return "镜像越界";
    case ESP_LOADER_ERROR_INVALID_MD5:
        return "MD5 校验失败";
    case ESP_LOADER_ERROR_INVALID_PARAM:
        return "参数无效";
    case ESP_LOADER_ERROR_INVALID_TARGET:
        return "目标无效";
    case ESP_LOADER_ERROR_UNSUPPORTED_CHIP:
        return "芯片不受支持";
    case ESP_LOADER_ERROR_UNSUPPORTED_FUNC:
        return "功能不受支持";
    case ESP_LOADER_ERROR_INVALID_RESPONSE:
        return "响应无效";
    default:
        return "未知错误";
    }
}
#endif // CONFIG_P4_HOSTED_C5_FIRST_FLASH_ENABLE

static esp_err_t configure_output_level(gpio_num_t gpio, uint32_t level, const char *name)
{
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    esp_err_t err = gpio_config(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "配置 %s IO%d 失败：%s", name, gpio, esp_err_to_name(err));
        return err;
    }

    err = gpio_set_level(gpio, level);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "设置 %s IO%d 电平失败：%s", name, gpio, esp_err_to_name(err));
    }
    return err;
}

esp_err_t c5_release_normal_boot(void)
{
#if CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO >= 0
    gpio_num_t boot_gpio = (gpio_num_t)CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO;
    esp_err_t err = configure_output_level(boot_gpio, 1, "C5 BOOT/GPIO28");
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "已释放 C5 BOOT/GPIO28：P4 IO%d=1", boot_gpio);
    }
    return err;
#else
    ESP_LOGW(TAG, "未配置 C5 BOOT 控制脚，无法由 P4 控制 GPIO28 下载 Strap");
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if CONFIG_P4_HOSTED_C5_FIRST_FLASH_ENABLE
static esp_err_t reset_c5_into_normal_boot(void)
{
    esp_err_t err = c5_release_normal_boot();
    if (err != ESP_OK) {
        return err;
    }

    gpio_num_t reset_gpio = (gpio_num_t)CONFIG_P4_HOSTED_C5_RESET_GPIO;
    ESP_RETURN_ON_ERROR(configure_output_level(reset_gpio, 0, "C5 EN"), TAG,
                        "拉低 C5 EN 失败");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(gpio_set_level(reset_gpio, 1), TAG, "释放 C5 EN 失败");
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGI(TAG, "C5 已按正常启动模式复位，等待 ESP-Hosted 接管 SDIO");
    return ESP_OK;
}

static esp_loader_error_t flash_segment(esp_loader_t *loader, const c5_flash_segment_t *segment)
{
    size_t image_size = (size_t)(segment->end - segment->start);
    if (image_size == 0 || image_size > UINT32_MAX || (image_size & 0x3U) != 0) {
        ESP_LOGE(TAG, "固件段 %s 长度无效：%u", segment->name, (unsigned int)image_size);
        return ESP_LOADER_ERROR_IMAGE_SIZE;
    }

    esp_loader_flash_cfg_t flash_config = {
        .offset = segment->offset,
        .image_size = (uint32_t)image_size,
        .block_size = C5_FLASH_BLOCK_SIZE,
        .skip_verify = false,
    };

    ESP_LOGI(TAG, "开始烧录 %s：偏移=0x%06" PRIx32 " 长度=%u",
             segment->name, segment->offset, (unsigned int)image_size);

    esp_loader_error_t error = esp_loader_flash_start(loader, &flash_config);
    if (error != ESP_LOADER_SUCCESS) {
        ESP_LOGE(TAG, "擦除 %s 对应区域失败：%s(%d)",
                 segment->name, loader_error_name(error), error);
        return error;
    }

    const uint8_t *source = segment->start;
    size_t remaining = image_size;
    size_t written = 0;
    unsigned int next_progress = 10;

    while (remaining > 0) {
        size_t block_size = remaining < sizeof(s_flash_payload) ? remaining : sizeof(s_flash_payload);
        memcpy(s_flash_payload, source, block_size);

        error = esp_loader_flash_write(loader, &flash_config, s_flash_payload, (uint32_t)block_size);
        if (error != ESP_LOADER_SUCCESS) {
            ESP_LOGE(TAG, "写入 %s 失败：已写=%u/%u，错误=%s(%d)",
                     segment->name, (unsigned int)written, (unsigned int)image_size,
                     loader_error_name(error), error);
            return error;
        }

        source += block_size;
        remaining -= block_size;
        written += block_size;

        unsigned int progress = (unsigned int)((written * 100U) / image_size);
        if (progress >= next_progress || written == image_size) {
            ESP_LOGI(TAG, "%s 烧录进度：%u%%", segment->name, progress);
            while (next_progress <= progress) {
                next_progress += 10;
            }
        }
    }

    error = esp_loader_flash_finish(loader, &flash_config);
    if (error != ESP_LOADER_SUCCESS) {
        ESP_LOGE(TAG, "%s 写入结束或 MD5 校验失败：%s(%d)",
                 segment->name, loader_error_name(error), error);
        return error;
    }

    ESP_LOGI(TAG, "%s 烧录及 MD5 校验完成", segment->name);
    return ESP_LOADER_SUCCESS;
}

static esp_err_t read_flash_marker(nvs_handle_t *handle, uint32_t *marker)
{
    esp_err_t err = nvs_open(C5_FLASH_NAMESPACE, NVS_READWRITE, handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "打开首次烧录 NVS 命名空间失败：%s", esp_err_to_name(err));
        return err;
    }

    err = nvs_get_u32(*handle, C5_FLASH_MARKER_KEY, marker);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *marker = 0;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取 C5 固件标记失败：%s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t save_flash_marker(nvs_handle_t handle)
{
    esp_err_t err = nvs_set_u32(handle, C5_FLASH_MARKER_KEY, C5_FW_MARKER);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "保存 C5 固件烧录标记失败：%s", esp_err_to_name(err));
    }
    return err;
}
#endif // CONFIG_P4_HOSTED_C5_FIRST_FLASH_ENABLE

esp_err_t c5_sdio_flash_if_needed(bool *did_flash)
{
    if (did_flash != NULL) {
        *did_flash = false;
    }

#if !CONFIG_P4_HOSTED_C5_FIRST_FLASH_ENABLE
    ESP_LOGI(TAG, "P4 首次 SDIO 烧录功能已关闭，仅释放 C5 BOOT 脚");
    return c5_release_normal_boot();
#else
#if CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO < 0
    ESP_LOGE(TAG, "首次 SDIO 烧录已启用，但没有配置 C5 BOOT/GPIO28 控制脚");
    return ESP_ERR_INVALID_STATE;
#endif

    nvs_handle_t nvs_handle = 0;
    uint32_t stored_marker = 0;
    esp_err_t err = read_flash_marker(&nvs_handle, &stored_marker);
    if (err != ESP_OK) {
        if (nvs_handle != 0) {
            nvs_close(nvs_handle);
        }
        return err;
    }

#if CONFIG_P4_HOSTED_C5_FORCE_FLASH
    bool force_flash = true;
#else
    bool force_flash = false;
#endif
    if (!force_flash && stored_marker == C5_FW_MARKER) {
        ESP_LOGI(TAG, "C5 已烧录当前内嵌固件：标记=0x%08" PRIx32 "，跳过首次烧录", stored_marker);
        nvs_close(nvs_handle);
        return c5_release_normal_boot();
    }

    ESP_LOGI(TAG, "准备通过 SDIO 烧录 C5：D0=14 D1=15 D2=16 D3=17 CLK=18 CMD=19 EN=%d BOOT=%d",
             CONFIG_P4_HOSTED_C5_RESET_GPIO, CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO);
    ESP_LOGI(TAG, "固件=ESP-Hosted 2.12.9，SHA256=%s，标记=0x%08" PRIx32,
             C5_FW_SHA256, (uint32_t)C5_FW_MARKER);
    ESP_LOGI(TAG, "已按新硬件前提使用 C5 GPIO26/GPIO27 外部下拉；GPIO28 由 P4 IO%d 控制",
             CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO);
    ESP_LOGI(TAG, "首次烧录时钟=%d kHz，连接尝试=%d 次",
             CONFIG_P4_HOSTED_C5_FLASH_FREQ_KHZ, CONFIG_P4_HOSTED_C5_FLASH_CONNECT_TRIALS);

    esp32_sdio_port_t port = {
        .port.ops = &esp32_sdio_ops,
        .slot = SDMMC_HOST_SLOT_1,
        .max_freq_khz = CONFIG_P4_HOSTED_C5_FLASH_FREQ_KHZ,
        .reset_pin = (gpio_num_t)CONFIG_P4_HOSTED_C5_RESET_GPIO,
        .boot_pin = (gpio_num_t)CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO,
        // P4X 板实测：ROM 下载模式下 4-bit 读 CIS 时 D2/D3 位会被置 1（400kHz 与 10MHz 结果相同，
        // 与时钟无关），厂商/设备 ID 读成 0x00d2/0x101f 而报 INVALID_TARGET；1-bit 只走 D0 则完全正常。
        // 运行态 ESP-Hosted 同样只能 1-bit（见 sdkconfig.defaults）。
        .bus_width = SDIO_1BIT,
        .sdio_d0_pin = GPIO_NUM_14,
        .sdio_d1_pin = GPIO_NUM_15,
        .sdio_d2_pin = GPIO_NUM_16,
        .sdio_d3_pin = GPIO_NUM_17,
        .sdio_clk_pin = GPIO_NUM_18,
        .sdio_cmd_pin = GPIO_NUM_19,
    };
    esp_loader_t loader = {0};

    esp_loader_error_t loader_error = esp_loader_init_sdio(&loader, &port.port);
    if (loader_error != ESP_LOADER_SUCCESS) {
        ESP_LOGE(TAG, "初始化 P4 SDIO 下载端口失败：%s(%d)",
                 loader_error_name(loader_error), loader_error);
        nvs_close(nvs_handle);
        return ESP_FAIL;
    }

    esp_loader_connect_args_t connect_args = ESP_LOADER_CONNECT_DEFAULT();
    connect_args.sync_timeout = 200;
    connect_args.trials = CONFIG_P4_HOSTED_C5_FLASH_CONNECT_TRIALS;
    loader_error = esp_loader_connect(&loader, &connect_args);
    if (loader_error != ESP_LOADER_SUCCESS) {
        ESP_LOGE(TAG, "连接 C5 SDIO ROM 下载模式失败：%s(%d)",
                 loader_error_name(loader_error), loader_error);
        ESP_LOGE(TAG, "若仍出现 send_op_cond/0x107，请测量 C5 复位采样时 GPIO26/27/28 是否均为低，"
                      "并检查 3.3V、公共地、CMD/CLK/D0-D3 上拉和连线");
        esp_loader_deinit(&loader);
        nvs_close(nvs_handle);
        c5_release_normal_boot();
        return ESP_ERR_TIMEOUT;
    }

    target_chip_t target = esp_loader_get_target(&loader);
    if (target != ESP32C5_CHIP) {
        ESP_LOGE(TAG, "下载目标不是 ESP32-C5：target=%d", target);
        esp_loader_deinit(&loader);
        nvs_close(nvs_handle);
        c5_release_normal_boot();
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t flash_size = 0;
    loader_error = esp_loader_flash_detect_size(&loader, &flash_size);
    if (loader_error == ESP_LOADER_SUCCESS) {
        ESP_LOGI(TAG, "已连接 ESP32-C5，检测到 Flash 容量=%" PRIu32 " 字节", flash_size);
    } else {
        ESP_LOGW(TAG, "已连接 ESP32-C5，但读取 Flash 容量失败：%s(%d)，继续按镜像范围烧录",
                 loader_error_name(loader_error), loader_error);
    }

    for (size_t i = 0; i < sizeof(C5_FLASH_SEGMENTS) / sizeof(C5_FLASH_SEGMENTS[0]); ++i) {
        loader_error = flash_segment(&loader, &C5_FLASH_SEGMENTS[i]);
        if (loader_error != ESP_LOADER_SUCCESS) {
            ESP_LOGE(TAG, "C5 首次烧录在第 %u 段失败，未写入成功标记",
                     (unsigned int)(i + 1));
            esp_loader_deinit(&loader);
            nvs_close(nvs_handle);
            c5_release_normal_boot();
            return ESP_FAIL;
        }
    }

    esp_loader_deinit(&loader);

    err = save_flash_marker(nvs_handle);
    nvs_close(nvs_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "固件已验证成功，但 NVS 标记保存失败；下次启动会再次烧录");
    }

    ESP_LOGI(TAG, "C5 四段固件全部烧录并校验完成");
    ESP_RETURN_ON_ERROR(reset_c5_into_normal_boot(), TAG, "C5 切换到正常启动模式失败");

    if (did_flash != NULL) {
        *did_flash = true;
    }
    return ESP_OK;
#endif
}
