# 📤 upload_assets.py 使用说明

SD 卡素材包差分 OTA 上传脚本。读取工程根目录的 `sdcard_assets/`，打包为 `.tar` 后上传到 OTA 后台；服务端会自动解压并生成 `manifest.json`，设备端按 manifest 差分下载变更文件。

---

## 📁 目录约定

脚本固定从 **工程根目录下的 `sdcard_assets/`** 读取素材：

```
Esp32p4-1.8in-guide/
├── components/cloud_ota/
│   ├── upload_assets.py        ← 本脚本
│   ├── upload_ota.py           ← 固件上传（参考/凭据共用）
│   └── .ota_env                ← 凭据文件（两脚本共用）
└── sdcard_assets/              ← 素材源目录（位于工程根）
    ├── VERSION                 ← 版本号（纯文本一行，如 "1.0.0"）
    ├── 神仙/
    │   └── 01玉皇大帝.jpg
    ├── 神仙旁白/
    │   └── 01玉皇大帝.ogg
    └── 背景颜色/
        └── bg.bin
```

> 🗂️ `sdcard_assets/` 下的子路径 **1:1 映射**到 SD 卡根目录：
> `sdcard_assets/神仙/X.jpg` → 设备上 `/sdcard/神仙/X.jpg`。
> 业务代码继续按原有 `/sdcard/...` 路径读取，无需改动。

`VERSION` 文件不会被打进 tar，仅作为上传版本号来源。

---

## 🔑 凭据配置

与 `upload_ota.py` 共用 `components/cloud_ota/.ota_env`：

```env
OTA_SERVER=http://8.160.177.229
OTA_USERNAME=sila
OTA_PASSWORD=你的密码
```

> 📌 若未配置密码，脚本会在运行时交互式提示输入（getpass，不回显）。

---

## 🚀 常用命令

### 默认上传（读 `VERSION` → **patch+1 → 回写 → 上传**）

```bash
python components/cloud_ota/upload_assets.py
```

> 🔢 **每次运行自动递增**：读 `sdcard_assets/VERSION`（例 `1.0.0`）→ 改为 `1.0.1`（patch 位 +1）→ 写回文件 → 打包上传。
> 上传失败时自动回滚 VERSION 文件，不会跳号。

### 不递增，按当前 VERSION 上传

```bash
python components/cloud_ota/upload_assets.py --no-bump
```

### 仅验证打包内容（不访问服务器，**不修改 VERSION**）

```bash
python components/cloud_ota/upload_assets.py --dry-run
```

输出 tar 内的文件列表与总大小，确认无误再正式上传。

### 手动指定版本（覆盖写入 VERSION）

```bash
python components/cloud_ota/upload_assets.py --version 1.2.0
```

### 上传后不立即激活（留作灰度）

```bash
python components/cloud_ota/upload_assets.py --no-activate
```

### 强制推送（设备侧忽略版本号比较）

```bash
python components/cloud_ota/upload_assets.py --force-update
```

---

## 🔄 工作流时序

```
本机                                  服务端                          设备
 │                                      │                               │
 │ 1. 读 sdcard_assets/VERSION          │                               │
 │ 2. 打包 sdcard_assets/* → .tar       │                               │
 │ 3. POST /api/auth/login              │                               │
 │ 4. POST /api/admin/assets/upload ───▶│                               │
 │                                      │ 5. 判别 tar → 安全解压        │
 │                                      │ 6. 生成 manifest.json         │
 │                                      │ 7. 入库 Asset（is_active）    │
 │                                      │                               │
 │                                      │◀──── 8. /api/v1/ota/ 检查 ────│
 │                                      │ 9. 下发 manifest_url          │
 │                                      │──────────────────────────────▶│
 │                                      │◀──── 10. 拉 manifest.json ────│
 │                                      │ 11. 差分：仅下载变更文件      │
 │                                      │──────────────────────────────▶│
 │                                      │ 12. 逐文件 sha256 校验 → 原子替换
```

---

## 🛡️ 安全与可靠性

| 环节 | 机制 |
|------|------|
| 打包 | 固定 PAX 格式 + 排序，保证可复现 |
| 上传 | HTTP multipart/form-data，全量 sha256 存库 |
| 解压 | 拒绝绝对路径、`..`、符号/硬链接 |
| manifest | 每文件 sha256 预生成，URL 预 quote 编码（兼容中文/空格）|
| 下发 | 按文件名后缀分流：`.tar` → manifest 差分；`.bin` → v1 分区整包 |

---

## ❓ 常见问题

**Q：上传提示"版本已存在 409"？**
A：同 `product_id + version` 已入库。先到后台删除旧记录，或改 `VERSION` 后重传。

**Q：中文文件名会乱码吗？**
A：打包用 PAX（UTF-8），服务端 manifest 的 URL 用 `urllib.parse.quote` 预编码，设备侧直接拼接即可。

**Q：`--dry-run` 能看到服务器上的现状吗？**
A：不能。`--dry-run` 完全离线，仅本地打包预览。要查服务器现状去后台或直接 `GET /api/v1/ota/assets/{pid}/{ver}/manifest.json`。

**Q：素材包很大（几十 MB）会不会超时？**
A：`upload_assets.py` 使用 `urllib.request.urlopen` 默认无超时；服务端 FastAPI/uvicorn 默认也没硬限制。上传中断时重跑即可（幂等，同 sha 覆盖落盘、解压目录先清空）。

**Q：能和原 `.bin` 分区模式共存吗？**
A：可以。服务端按上传文件类型自动分流：`.tar` → SD 差分（本脚本）；`.bin` → 传统 assets SPIFFS 分区刷写。两种版本可同时入库，只有被 `is_active` 的那条会下发。
