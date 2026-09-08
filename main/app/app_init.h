#ifndef APP_INIT_H
#define APP_INIT_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t app_nvs_init(void);

/**
 * @brief 启动 ESP-Hosted：释放 C5 下载 Strap 后显式初始化 SDIO 传输层。
 *
 * 本板 C5 的 BOOT/GPIO28 由 P4 IO53 控制，必须先拉高再让 hosted 复位从片，
 * 否则 C5 会进下载模式而不是正常启动。失败不致命，只是没有 Wi-Fi。
 */
esp_err_t app_hosted_wifi_init(void);

#ifdef __cplusplus
}
#endif

#endif
