# ☁️ cloud_ota 组件说明

设备端云 OTA：检查版本 → 下载 → SHA-256 校验 → 写入备用分区 → 切换启动分区 → 倒计时重启。
组件同时提供事件回调接口，`main` 层可把整个流程映射到 LVGL 进度页。

## 📂 目录结构

```
components/cloud_ota/
├── CMakeLists.txt                   # 🏗️ IDF 组件注册
├── include/cloud_ota.h              # 📣 对外 API + 事件枚举（固件 + 素材）
├── cloud_ota.c                      # 🚀 固件：检查 / 下载 / 校验 / 烧写 / 重启
├── cloud_ota_assets.c               # 🗂️ 素材：manifest 差分同步到 SD 卡
├── cloud_ota_assets_internal.h      # 🔒 组件内部头（cloud_ota.c ↔ assets 胶水）
├── upload_ota.py                    # 📤 PC 端：构建并上传固件
├── merge_firmware.py                # 🔥 PC 端：合并 build 产物为整机镜像
├── .ota_env.example                 # 🔑 凭据模板
└── .ota_env                         # 🚫 本地凭据（.gitignore）
```

工程根目录另有：

```
sdcard_assets/                       # 🗂️ 素材源目录（1:1 映射到 SD 卡根）
├── VERSION                          # 🔢 素材版本号（纯文本 x.y.z）
├── 神仙/ ...
├── 神仙旁白/ ...
└── 背景颜色/ ...
components/cloud_ota/upload_assets.py  # 📤 PC 端：打包 + 上传素材包（详见 UPLOAD_ASSETS.md）
components/cloud_ota/upload_ota.py     # 📤 PC 端：固件上传脚本（详见 UPLOAD_OTA.md）
components/cloud_ota/UPLOAD_ASSETS.md  # 📖 素材上传脚本使用手册
components/cloud_ota/UPLOAD_OTA.md     # 📖 固件上传脚本使用手册
```

> 📝 所有发布脚本统一放在 `components/cloud_ota/` 内，凭据共用 `.ota_env`。

## 🧩 设备端 API

头文件：`components/cloud_ota/include/cloud_ota.h`

### 1. 初始化

```c
#include "cloud_ota.h"

static const cloud_ota_config_t s_cloud_ota_config = {
    .server_base_url = "http://8.160.177.229",
    .board_type      = "PDTECH-Adio1-003",      // 🏷️ 和服务器产品 board_type 完全一致（即固件 main/CMakeLists.txt 中 BOARD_TYPE）
    .board_name      = "PDTECH-Adio1-003",
    .event_cb        = app_on_cloud_ota_event,  // 🎨 可选：NULL 表示不上报 UI
    .flash_assets_apply_cb = app_flash_assets_apply,  // 💾 可选：处理 SPIFFS 整包刷写
};

ESP_ERROR_CHECK(cloud_ota_init(&s_cloud_ota_config));
```

字段要求：`server_base_url` / `board_type` / `board_name` 都非空；`event_cb` / `flash_assets_apply_cb` 可为 `NULL`。

### 2. 联网后触发

```c
cloud_ota_result_t r = cloud_ota_check_and_update(device_mac);
// CLOUD_OTA_RESULT_NO_UPDATE / UPDATED / FAILED
```

- `device_mac[6]` 用设备 BLE MAC 或 Wi-Fi MAC；组件内部会格式化成 `XX:XX:XX:XX:XX:XX` 放到 `Device-Id` 头
- 函数**同步阻塞**，建议在独立任务里调用
- 成功时会**自动 `esp_restart()`**，函数只在"无更新"或失败路径才返回

### 3. 事件回调（驱动 UI）

```c
typedef enum {
    CLOUD_OTA_EVENT_UPDATE_FOUND,        // 🎯 from_version / to_version 可用
    CLOUD_OTA_EVENT_DOWNLOAD_PROGRESS,   // 📊 percent ∈ [0,100]
    CLOUD_OTA_EVENT_VERIFY_START,        // 🔒 开始 SHA-256
    CLOUD_OTA_EVENT_VERIFY_OK,           // ✅ 校验通过
    CLOUD_OTA_EVENT_VERIFY_FAIL,         // ❌ 校验失败（不切分区）
    CLOUD_OTA_EVENT_DOWNLOAD_FAIL,       // 💥 下载 / 写入 Flash 失败
    CLOUD_OTA_EVENT_COUNTDOWN,           // ⏳ seconds: 5 → 1
    // 💾 Flash 素材 OTA（assets SPIFFS 整包刷写）
    CLOUD_OTA_EVENT_FLASH_ASSETS_FOUND,
    CLOUD_OTA_EVENT_FLASH_ASSETS_PROGRESS,
    CLOUD_OTA_EVENT_FLASH_ASSETS_DONE,
    CLOUD_OTA_EVENT_FLASH_ASSETS_FAIL,
} cloud_ota_event_t;
```

- `DOWNLOAD_PROGRESS` 按"整数百分比变化"节流，不会每次 HTTP chunk 都回调
- 回调运行在 OTA 调用者的任务上下文，LVGL 操作必须加锁（`tx_ui_*` 系列已内部加锁，可直接用）
- 回调里**不要做耗时操作**，也不要再次触发 OTA

参考实现见 `main/app_main.c` 的 `app_on_cloud_ota_event`。

## 🌐 与服务器的 HTTP 协议

### 检查接口：`POST {server_base_url}/api/v1/ota/`

请求头：
```
Content-Type: application/json
Device-Id: AA:BB:CC:DD:EE:FF
User-Agent: <board_type>/<running_version>
```

请求体：
```json
{
  "chip_model_name": "esp32p4",
  "flash_size": 33554432,
  "board":       { "type": "PDTECH-Adio1-003", "name": "PDTECH-Adio1-003" },
  "application": { "version": "1.2.8", "idf_version": "v5.5.4" }
}
```

响应：
| 场景 | 响应 |
|------|------|
| 有更新 | `{"firmware": {"version":"1.2.9","url":"http://.../xxx.bin","sha256":"<hex>","force":0}}` |
| 无更新 | 响应不含 `firmware` 对象（或该对象缺失 `version`/`url`） |

> ⚠️ 服务器返回 `Transfer-Encoding: chunked` 时，必须用**手动 HTTP 模式**读取 body（`esp_http_client_perform()` 会在内部丢弃 body，导致 cJSON 解析空串）。`cloud_ota.c` 已这样实现。

### 固件下载

`firmware.url` 指向的 bin 直接流式下载，边收边写入 OTA 分区，同时增量更新 `mbedtls_sha256`。与 `firmware.sha256` 比对（大小写不敏感）失败则：
- 调 `esp_ota_abort`，**不切换启动分区**
- 派发 `VERIFY_FAIL` 事件

## 🔁 版本比较逻辑

`compare_versions("1.2.10", "1.2.9")` → `1`（按数字逐段比较，不是字符串比较）。规则：

- `firmware.force == 1` → 无视版本大小强制升级（允许降级/回滚）
- 否则 `server_version > current_version` 才升级
- 非数字字符串会被视作 `0`

## 📤 发布脚本：`upload_ota.py`

完整路径：`components/cloud_ota/upload_ota.py`

### 默认流程

1. 读 `CMakeLists.txt` 的 `set(PROJECT_VER "x.y.z")`
2. 补丁号 `+1` 写回（例 `1.2.8` → `1.2.9`）
3. `idf.py build`
4. 校验 `build/project_description.json` 的 `project_version` 与新版本一致
5. 登录 OTA 后台（`/api/v1/auth/login`）
6. 查询或创建产品（按 `--board-type` 匹配）
7. 上传 `build/aoa_broadcast.bin`
8. 默认把新固件设为**激活版本**

### 关键参数

| 参数 | 默认值 | 说明 |
|------|--------|------|
| `--server` | `http://8.160.177.229`（或 `OTA_SERVER`） | OTA 后台地址 |
| `--username` | `sila`（或 `OTA_USERNAME`） | 后台账号 |
| `--password` | —（或 `OTA_PASSWORD` / 交互输入） | 后台密码 |
| `--board-type` | `PDTECH-Adio1-003` | 🏷️ 必须和设备端 `cloud_ota_config_t.board_type` 一致 |
| `--board-name` | `PDTECH-Adio1-003` | 产品显示名（新建产品时用） |
| `--version` | —（自动递增） | 指定后跳过 CMakeLists 递增，沿用脚本构建出的 bin |
| `--release-notes` | `自动上传发布` | 发布说明 |
| `--skip-build` | `false` | 跳过 `idf.py build`，直接上传现有 bin |
| `--force-build` | `false` | 即便检测到构建产物也重新构建 + 递增 |
| `--no-activate` | `false` | 上传后不切成激活版本 |
| `--force-update` | `false` | 打 `force=1` 标记，允许设备降级安装 |
| `--file` | `build/aoa_broadcast.bin` | 待上传 bin 路径 |
| `--cmakelists` | `CMakeLists.txt` | `PROJECT_VER` 所在位置 |

### 凭据文件 `.ota_env`

在脚本同目录（`components/cloud_ota/.ota_env`）放：

```ini
# OTA_SERVER=http://8.160.177.229
# OTA_USERNAME=sila
OTA_PASSWORD=<你的密码>
```

- 已加入 `.gitignore`，不会被提交
- 已存在的系统环境变量优先级更高，CI 可通过 env 覆盖

### 常用命令

```powershell
# 🚀 自动递增 + 构建 + 上传 + 激活
python components\cloud_ota\upload_ota.py --release-notes "修复 OGG 采样率"

# 🎯 指定版本（不递增 CMakeLists）
python components\cloud_ota\upload_ota.py --version 1.3.0

# 📦 只上传现有 bin，不重新构建
python components\cloud_ota\upload_ota.py --skip-build

# 🧪 上传但不激活（灰度测试）
python components\cloud_ota\upload_ota.py --no-activate
```

## ⚙️ OTA 触发时机与频率

设备端**不接受服务器推送**，当前逻辑是：

- 联网（STA got IP）后由 app 层调用 `cloud_ota_check_and_update`
- 同一次运行周期内只检查一次（由 app 层 `s_ota_check_done` 标志位约束）
- 若服务器激活版本更新，自动下载并重启；否则继续正常启动流程
- 已在线设备要收到新版本，**必须重启一次**

## 🛡️ 安全与可靠性要点

| 项 | 做法 |
|----|------|
| 🔒 完整性校验 | 流式 `mbedtls_sha256`，与服务器 `firmware.sha256` 比对 |
| 🚫 失败回滚 | 校验/下载失败只 `esp_ota_abort`，**不切启动分区**，下次重启仍跑旧固件 |
| 🌐 分块传输 | 手动 HTTP 模式读取 body，规避 `esp_http_client_perform` 丢包 |
| 📊 UI 节流 | 按整数百分比变化才派发进度事件 |
| ⏳ 重启前倒计时 | 升级成功后固定 5 秒倒计时，便于用户看到"校验通过"再重启 |

## 🧱 依赖（已在 CMakeLists 声明）

`app_update` / `esp_http_client` / `freertos` / `json` (cJSON) / `mbedtls` / `spi_flash`

`main` 组件需要把 `cloud_ota` 加入其 `REQUIRES` / `PRIV_REQUIRES`。

## 💾 Flash 素材 OTA（SPIFFS assets 整包刷写）

字体 cbin / 嵌入音频 / UI 资源等放在 SPIFFS `assets` 分区。Flash 素材升级独立于固件 OTA，**不重启**。

### 📐 工作流

```
设备                              服务器
 │  POST /api/v1/ota/  (body 含 flash_assets_version)
 ├────────────────────────────────►│
 │                                 │ 版本检查
 │◄────────────────────────────────┤ {"flash_assets":{"version":"...","url":"...","sha256":"...","force":0}}
 │
 │  📥 调用 flash_assets_apply_cb(version, url, sha256)
 │     宿主下载 url 到 SPIFFS 分区 + 校验 + 重新 mmap
 │
 │  💾 cloud_ota 写 NVS：installed = version
```

### 🧩 设备端集成（xiaozhi 项目示例）

xiaozhi 已有 `Assets::Download(url, callback)`，胶水实现见 [main/cloud_ota_glue.cc](../../main/cloud_ota_glue.cc)：

```cpp
static bool flash_assets_apply(const char *version, const char *url, const char *sha256) {
    auto& assets = Assets::GetInstance();
    if (!assets.partition_valid()) return false;
    bool ok = assets.Download(url, [](int progress, size_t speed) {
        ESP_LOGI("FlashOTA", "📊 %d%%", progress);
    });
    if (ok) assets.Apply();   // 🔄 重新加载字体 / index.json / skin
    return ok;
}
```

### 🌐 服务端协议

请求 body 增加 `flash_assets_version` 字段（仅当 `flash_assets_apply_cb` 已注册时）：
```json
{
  "application": {...},
  "assets_version": "1.0.0",
  "flash_assets_version": "1.2.3"
}
```

响应增加 `flash_assets` 节：
```json
"flash_assets": {
  "version": "1.2.4",
  "url": "http://<server>/.../assets-1.2.4.bin",
  "sha256": "<hex-or-empty>",
  "force": 0
}
```

### 🔒 版本管理

cloud_ota 内部维护 NVS（`namespace=cloud_ota`，`key=flash_ver`）记录已安装版本：
- 启动期请求时把版本带给服务端
- apply_cb 返回 `true` 后，cloud_ota 自动写入新版本
- main 层无需关心版本号

### ⚠️ 当前限制

- `Assets::Download` 暂不做 sha256 校验（信任 HTTPS）；若需端到端校验，可在 apply_cb 内额外读分区计算 sha256
- 服务端发布脚本（类似 `upload_assets.py`）需要后续补充：把 `build/generated_assets.bin` 上传到 `flash_assets` 通道

## 🗂️ 素材 OTA（SD 卡差分同步）

素材（图片/音频/视频/字体等）不上 Flash 分区，**直接落在 SD 卡**，与固件 OTA 独立升级。
采用 **manifest + 逐文件下载** 方案：只有 sha256 变化的文件才会被重新下载。

### 📐 工作流

```
设备                              服务器
 │  POST /api/v1/ota/  (body 含 assets_version)
 ├────────────────────────────────►│
 │                                 │ 版本检查
 │◄────────────────────────────────┤ {"assets":{"version":"...","manifest_url":"..."}}
 │
 │  🛑 on_enter()  静音音频 / BLE / 非关键 LVGL 页
 │
 │  GET manifest_url
 ├────────────────────────────────►│
 │◄────────────────────────────────┤ manifest.json (files[]: path+size+sha256+url)
 │
 │  📊 与 /sdcard/.ota_manifest.json 差分
 │
 │  GET files/xxx (只下变化的文件)
 ├────────────────────────────────►│
 │◄────────────────────────────────┤ 流式下载 → staging → SHA256 校验
 │
 │  🔄 apply: unlink 目标 + rename staging→目标（FAT 同分区原子）
 │  🗑️ 删除旧 manifest 存在、新 manifest 缺失的文件
 │  💾 写新 .ota_manifest.json + NVS assets_ver
 │
 │  ✅ on_exit(true)
```

### 🧩 设备端 API

```c
#include "cloud_ota.h"

// 🛑 宿主在此停业务（音频/BLE/非关键任务）
static void app_on_ota_enter(void) { /* ... */ }
// ✅ OTA 完成或失败后恢复（或 reboot）
static void app_on_ota_exit(bool ok) { /* ... */ }

static const cloud_ota_assets_config_t s_assets_cfg = {
    .sdcard_root    = "/sdcard",                    // 🗂️ SD 挂载点
    .manifest_path  = "/sdcard/.ota_manifest.json", // 📋 本地清单（缺省就是这个）
    .staging_dir    = "/sdcard/.ota_staging",       // 📦 暂存目录
    .on_enter       = app_on_ota_enter,
    .on_exit        = app_on_ota_exit,
};

ESP_ERROR_CHECK(cloud_ota_init(&s_cloud_ota_config));       // 固件
ESP_ERROR_CHECK(cloud_ota_assets_init(&s_assets_cfg));      // 素材（可选）

// 联合检查：同一次请求拿到固件 + 素材，固件优先（会 reboot），否则执行素材 OTA
cloud_ota_check_and_update(device_mac);
```

只调用 `cloud_ota_init()` 不调用 `cloud_ota_assets_init()` 时，行为与旧版本一致，只处理固件。

### 📣 素材事件（`cloud_ota_event_cb_t`）

```
CLOUD_OTA_EVENT_ASSETS_FOUND           // 🎯 发现更新 (from=已装版本, to=目标版本)
CLOUD_OTA_EVENT_ASSETS_MANIFEST_OK     // 📋 manifest 下载完成
CLOUD_OTA_EVENT_ASSETS_PLAN            // 📐 差分完成 (percent=待下载文件数, seconds=总 KB)
CLOUD_OTA_EVENT_ASSETS_FILE_START      // 📥 单文件开始 (from=相对路径, percent=序号, seconds=总数)
CLOUD_OTA_EVENT_ASSETS_TOTAL_PROGRESS  // 📊 整体字节进度 (percent=0..100)
CLOUD_OTA_EVENT_ASSETS_DONE            // ✅ 成功
CLOUD_OTA_EVENT_ASSETS_FAIL            // ❌ 失败
```

### 🌐 服务端协议

版本检查响应（仅展示 assets 部分）：
```json
"assets": {
  "version": "1.1.0",
  "manifest_url": "http://<server>/api/v1/ota/assets/1/1.1.0/manifest.json",
  "url": "<同上，兼容旧字段>",
  "force": 0
}
```

manifest.json：
```json
{
  "version": "1.1.0",
  "total_size": 4213056,
  "file_count": 23,
  "files": [
    {
      "path": "神仙/01玉皇大帝.jpg",
      "size": 53412,
      "sha256": "e3b0c4...",
      "url": "http://<server>/api/v1/ota/assets/1/1.1.0/files/%E7%A5%9E%E4%BB%99%2F01..."
    }
  ]
}
```

- `path`：相对路径，直接拼在 `/sdcard/` 之后 → 和现有 `/sdcard/神仙/X.jpg` 兼容，业务代码**零改动**
- `url`：服务端已完成百分号编码，客户端不需要再处理中文/空格

### 🔒 可靠性

| 项 | 做法 |
|----|------|
| 🔒 每文件 SHA-256 | 流式 mbedtls_sha256，失败重试 3 次 |
| 📐 差分跳过 | 本地 .ota_manifest.json 和新清单对比，sha256 相同则不下载 |
| 🔄 原子替换 | `unlink` 旧文件 + `rename` 暂存→目标（同 FAT 分区原子）|
| 🧹 残留清理 | 失败时保留 `.ota_staging/` 便于断点重试；成功后清理 |
| 🛡️ 归档安全 | 服务端解压拒绝 `..` / 绝对路径 / 符号链接 |

### 📤 发布脚本：`components/cloud_ota/upload_assets.py`

> 📖 完整手册见 [UPLOAD_ASSETS.md](UPLOAD_ASSETS.md)。

```powershell
# 🧪 dry-run：只打包看清单，不上传
python components\cloud_ota\upload_assets.py --dry-run

# 🚀 打包 sdcard_assets/ 并上传（版本号读自 sdcard_assets/VERSION）
python components\cloud_ota\upload_assets.py --release-notes "更新神仙语音"

# 🎯 手动指定版本（覆盖 VERSION 文件）
python components\cloud_ota\upload_assets.py --version 1.2.0

# 🧪 上传但不激活
python components\cloud_ota\upload_assets.py --no-activate

# ⚠️ 强制（允许降级）
python components\cloud_ota\upload_assets.py --force-update
```

脚本流程：
1. 读取 `sdcard_assets/VERSION`（工程根目录）
2. 递归打包 `sdcard_assets/` 内所有文件（除 VERSION）为 tar，保持目录结构
3. 登录 OTA 后台（复用 `components/cloud_ota/.ota_env`）
4. POST 到 `/api/admin/assets/upload`
5. 服务端按 tar 判别 → 解压 + 每文件 sha256 + manifest.json

### 🔧 常见问题

- **FAT 的 rename 不能覆盖**：代码里都是先 `unlink` 再 `rename`，无需额外处理
- **SD 卡中文文件名**：ESP-IDF FATFS 需要启用 LFN + UTF-8 码页；工程内已启用
- **manifest 上限**：当前 64 KB（`ASSETS_MANIFEST_BUF`），足够 ~500 个文件；更大请调大宏

---

## 🔥 合并固件脚本：`merge_firmware.py`

完整路径：`components/cloud_ota/merge_firmware.py`

### 🎯 用途

把 `idf.py build` 生成的所有 bin（bootloader / partition-table / ota_data / app / 从机固件等）
合并成**单一整机镜像** `merged-firmware.bin`，适用场景：

- 🏭 工厂批量烧录（一次 `write_flash 0x0`）
- ☁️ 作为"整机固件"上传到 OTA 后台分发（区别于增量 app 分区 OTA）
- 💾 固件归档/版本快照

### ⚙️ 工作原理

1. 📖 读取 `build/flasher_args.json`（IDF 编译产物，分区布局的权威来源）
2. 🗂️ 解析 `flash_files`：`{offset: bin 路径}` 映射，支持 `../` 指向项目外组件（例：C6 从机固件）
3. ⚠️ 自动校验分区是否重叠
4. 🧩 以 `0xFF` 为底按 offset 覆写每段 bin
5. 📤 输出 `build/merged-firmware.bin`，并打印 esptool 烧录命令

### 🚀 使用

```powershell
# 🟢 最常用：零参数（脚本自动定位项目根下 build/）
python components\cloud_ota\merge_firmware.py

# 📏 按 flash_size 填满整片（多数场景不需要）
python components\cloud_ota\merge_firmware.py --fill-size

# 📤 自定义输出路径
python components\cloud_ota\merge_firmware.py --output dist\firmware-v1.2.18.bin

# 📁 指定其它 build 目录
python components\cloud_ota\merge_firmware.py --build-dir path\to\build
```

### 📊 参数表

| 参数 | 默认值 | 说明 |
|------|--------|------|
| `--build-dir` | `<repo>/build` 自动定位 | IDF 编译产物目录 |
| `--output` | `<build>/merged-firmware.bin` | 合并镜像输出路径 |
| `--fill-size` | 关闭 | 按 `flash_size` 填满整片；默认只到最后一段结束（节省空间） |

### ⚠️ 注意事项

- ⏳ **必须先 `idf.py build`**，脚本依赖 `flasher_args.json`
- 🔒 合并后的镜像**不能**用于本组件的增量 OTA（`cloud_ota.c` 只更新 app 分区）；
  它只用于**整片烧录** / 整机镜像分发
- 🧭 分区重叠时脚本会报错并退出，防止生成损坏固件
- 🎯 自动从 `flasher_args.json` 读取芯片类型、flash 大小/模式/频率，不需要手写
