#pragma once

// 🔒 组件内部头：供 cloud_ota.c 调用 cloud_ota_assets.c 的私有接口
//    不对外暴露，不要在 include/ 下。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cloud_ota.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char version[32];
    char manifest_url[256];
    bool force;
    bool has_update;
} cloud_ota_assets_info_t;

// 📦 检查当前素材更新任务是否已初始化（cloud_ota_assets_init 是否被调用）
bool cloud_ota_assets_is_initialized(void);

// 🔢 读取 NVS 中已安装素材版本到 out（失败或缺省返回 "0.0.0"）
void cloud_ota_assets_read_installed_version(char *out, size_t out_len);

// 📋 解析服务器响应中的 assets 对象 —— 由 cloud_ota.c 在拿到版本检查 JSON 后调用
//    注意：info 的 manifest_url 允许服务端用 "manifest_url" 或 "url" 字段下发
esp_err_t cloud_ota_assets_parse_from_json(const char *json_text,
                                           cloud_ota_assets_info_t *info);

// 🚀 执行完整素材 OTA 流程（manifest 拉取 → 差分下载 → 应用 → 保存版本）
cloud_ota_result_t cloud_ota_assets_apply(const cloud_ota_assets_info_t *info,
                                          cloud_ota_event_cb_t event_cb);

// 📣 事件派发（供 cloud_ota.c 测试）；通常由 apply 内部使用
void cloud_ota_assets_emit(cloud_ota_event_cb_t event_cb,
                           cloud_ota_event_t event,
                           const char *from, const char *to,
                           uint8_t percent, int seconds);

#ifdef __cplusplus
}
#endif
