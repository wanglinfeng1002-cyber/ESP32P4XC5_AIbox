#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLOUD_OTA_RESULT_NO_UPDATE = 0,
    CLOUD_OTA_RESULT_UPDATED,
    CLOUD_OTA_RESULT_FAILED,
} cloud_ota_result_t;

// 🚀 OTA 生命周期事件（用于驱动 UI 进度显示）
typedef enum {
    // ── 固件 OTA 事件 ──
    CLOUD_OTA_EVENT_UPDATE_FOUND = 0,   // 🎯 已确认要升级：from/to 字段可用
    CLOUD_OTA_EVENT_DOWNLOAD_PROGRESS,  // 📊 下载进度：percent 字段 0..100
    CLOUD_OTA_EVENT_VERIFY_START,       // 🔒 下载完成，开始 SHA-256 校验
    CLOUD_OTA_EVENT_VERIFY_OK,          // ✅ SHA-256 校验通过
    CLOUD_OTA_EVENT_VERIFY_FAIL,        // ❌ SHA-256 校验失败
    CLOUD_OTA_EVENT_DOWNLOAD_FAIL,      // 💥 下载 / 写入 Flash 失败
    CLOUD_OTA_EVENT_COUNTDOWN,          // ⏳ 重启倒计时：seconds 字段（5..1）

    // ── 素材 OTA 事件（SD 卡差分同步） ──
    CLOUD_OTA_EVENT_ASSETS_FOUND,           // 🗂️ 发现素材更新：from/to 可用
    CLOUD_OTA_EVENT_ASSETS_MANIFEST_OK,     // 📋 manifest 拉取完成
    CLOUD_OTA_EVENT_ASSETS_PLAN,            // 📐 差分计划完成：percent=需下载文件数，seconds=总字节/1024
    CLOUD_OTA_EVENT_ASSETS_FILE_START,      // 📥 开始下载单个文件：from=相对路径，percent=当前序号
    CLOUD_OTA_EVENT_ASSETS_TOTAL_PROGRESS,  // 📊 整体进度：percent=已下载字节百分比
    CLOUD_OTA_EVENT_ASSETS_DONE,            // ✅ 素材 OTA 全部完成
    CLOUD_OTA_EVENT_ASSETS_FAIL,            // ❌ 素材 OTA 失败（下载/校验/写盘）

    // ── Flash 素材 OTA 事件（SPIFFS assets 整包刷写：字体/UI 资源/嵌入音频） ──
    CLOUD_OTA_EVENT_FLASH_ASSETS_FOUND,     // 💾 发现 flash 素材更新：from/to 可用
    CLOUD_OTA_EVENT_FLASH_ASSETS_PROGRESS,  // 📊 写入进度：percent ∈ [0,100]
    CLOUD_OTA_EVENT_FLASH_ASSETS_DONE,      // ✅ flash 素材 OTA 完成
    CLOUD_OTA_EVENT_FLASH_ASSETS_FAIL,      // ❌ flash 素材 OTA 失败
} cloud_ota_event_t;

typedef struct {
    cloud_ota_event_t event;
    const char *from_version;  // 🏷️ 当前运行版本（或素材事件时：当前文件相对路径）
    const char *to_version;    // 🎯 目标新版本
    uint8_t percent;           // 📊 进度 / 序号
    int seconds;               // ⏳ 倒计时秒数 / 文件数
} cloud_ota_event_data_t;

typedef void (*cloud_ota_event_cb_t)(const cloud_ota_event_data_t *data);

// 💾 Flash 素材 apply 回调（同步阻塞）：宿主在此把 url 指向的整包数据写入 assets 分区
//   - version: 服务端给的目标版本字符串
//   - url: HTTP(S) 完整 URL，宿主自行下载
//   - sha256: 64 位 hex（可能为空字符串）；宿主负责校验
//   - 返回 true 表示写入并校验成功，false 表示失败（OTA 不会重启，会派发 FAIL 事件）
typedef bool (*cloud_ota_flash_assets_apply_cb_t)(const char *version,
                                                  const char *url,
                                                  const char *sha256);

typedef struct {
    const char *server_base_url;
    const char *board_type;
    const char *board_name;
    cloud_ota_event_cb_t event_cb;  // 🎨 可选：UI 事件回调；NULL 表示不上报
    // 💾 可选：Flash 素材 OTA 处理回调；NULL 表示不处理 flash 素材
    cloud_ota_flash_assets_apply_cb_t flash_assets_apply_cb;
} cloud_ota_config_t;

// 🛑/✅ 素材 OTA quiesce 钩子：宿主在此停/恢复业务（音频/BLE/传感器/非关键 LVGL 页）
typedef void (*cloud_ota_assets_enter_cb_t)(void);
typedef void (*cloud_ota_assets_exit_cb_t)(bool success);

typedef struct {
    const char *sdcard_root;        // 🗂️ SD 卡挂载点，默认 "/sdcard"
    const char *manifest_path;      // 📋 本地清单路径，默认 "/sdcard/.ota_manifest.json"
    const char *staging_dir;        // 📦 下载暂存目录，默认 "/sdcard/.ota_staging"
    cloud_ota_assets_enter_cb_t on_enter;
    cloud_ota_assets_exit_cb_t on_exit;
} cloud_ota_assets_config_t;

esp_err_t cloud_ota_init(const cloud_ota_config_t *config);

// 🗂️ 素材 OTA 初始化（独立于固件 OTA，可选）
esp_err_t cloud_ota_assets_init(const cloud_ota_assets_config_t *config);

// 📥 固件 + 素材联合检查（同一次 /api/v1/ota/ 请求中同时处理）
// 注：若 cloud_ota_assets_init 未调用，则仅执行固件检查与升级
cloud_ota_result_t cloud_ota_check_and_update(const uint8_t device_mac[6]);

// 🔍 仅探测：发一次 /api/v1/ota/ 请求，问"是否有 SD 素材更新待应用"——
//   不下载、不写盘、不 esp_restart。宿主据此决定是否设置 OTA-only 启动标志后重启。
//   若 to_version_out 非 NULL，命中时写入目标版本字符串（最多 31 字节）。
//   返回 true 当且仅当：assets_init 已就绪、服务端下发 assets 节、版本比当前已装新（或 force=1）。
bool cloud_ota_peek_sd_assets_update(const uint8_t device_mac[6],
                                     char *to_version_out,
                                     size_t to_version_len);

// 🔢 获取当前已安装素材版本（供外部显示）；out 至少 32 字节
void cloud_ota_assets_get_version(char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
