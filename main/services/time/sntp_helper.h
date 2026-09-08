#ifndef SNTP_HELPER_H
#define SNTP_HELPER_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// 启动 SNTP 客户端 (Wi-Fi 已连后调用), 时区固定 Asia/Shanghai
// 多次调用安全, 第二次直接返回 ESP_OK
esp_err_t sntp_helper_init(void);

// 注册时间同步完成回调。可以在 sntp_helper_init 前调用。
void sntp_helper_set_sync_cb(void (*cb)(void *user_ctx), void *user_ctx);

// 时间是否已成功同步 (粗判断: localtime 年份 >= 2025)
bool sntp_helper_is_synced(void);

#ifdef __cplusplus
}
#endif

#endif
