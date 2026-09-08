# 📤 upload_ota.py 使用说明

固件 OTA 上传脚本。默认流程：**读 `CMakeLists.txt` 中 `PROJECT_VER` → patch+1 → 回写 → `idf.py build` → 登录 OTA 后台 → 上传 `build/aoa_broadcast.bin` → 激活**。

---

## 🔑 凭据配置

与 `upload_assets.py` 共用 `components/cloud_ota/.ota_env`：

```env
OTA_SERVER=http://8.160.177.229
OTA_USERNAME=sila
OTA_PASSWORD=你的密码
```

> 未配置密码会交互式提示（getpass，不回显）。

---

## 🚀 常用命令

### 默认：递增 + 编译 + 上传

```powershell
python components\cloud_ota\upload_ota.py
```

效果：`CMakeLists.txt` 里的 `set(PROJECT_VER "1.2.18")` 变成 `"1.2.19"`，重新编译，上传并激活为当前版本。

> 🔢 **每次运行都会递增**，即使 `build/` 下已有产物。这是为了保证源码改动后上传出去的一定是新编译的固件。
> 编译失败时自动回滚 `PROJECT_VER`，不会跳号。

### 跳过编译，直接上传 `build/` 现有 bin

```powershell
python components\cloud_ota\upload_ota.py --skip-build
```

适用场景：已手动 `idf.py build` 过，只想把现有产物推上去（不递增版本、不重新构建）。

### 手动指定版本

```powershell
python components\cloud_ota\upload_ota.py --version 1.3.0
```

会写入 `CMakeLists.txt` 并重新编译。

### 上传后不激活（灰度）

```powershell
python components\cloud_ota\upload_ota.py --no-activate
```

### 强制更新（设备忽略版本比较）

```powershell
python components\cloud_ota\upload_ota.py --force-update
```

---

## 🔄 工作流时序

```
┌─ 本机 ──────────────────────────────────────────────┐    ┌─ 服务器 ─┐
│ 1. 读 CMakeLists.txt 中 PROJECT_VER = X             │    │         │
│ 2. 递增 patch → X'（例 1.2.18 → 1.2.19）            │    │         │
│ 3. 写回 CMakeLists.txt                              │    │         │
│ 4. 临时 bat：export.bat → idf.py build              │    │         │
│    ↳ 失败时回滚 PROJECT_VER 为 X                    │    │         │
│ 5. 读 build/project_description.json 校验版本匹配   │    │         │
│ 6. POST /api/auth/login ────────────────────────────┼───▶│         │
│ 7. POST /api/admin/firmwares/upload (form-data) ───┼───▶│ 落盘     │
│                                                    │    │ 激活     │
└────────────────────────────────────────────────────┘    └─────────┘
```

---

## 🧰 IDF 环境自动发现

脚本从 `.vscode/settings.json` 读 `idf.currentSetup`（IDF 根目录），从 `C:/Espressif/esp_idf.json` 读 `idfInstalled.*.python`（虚拟环境路径），自动生成临时 `export.bat` 进行编译（规避 Git Bash 透传 `MSYSTEM` 导致 `export.bat` 提前退出的坑）。

---

## ❓ 常见问题

**Q：编译报错，版本号是否已更新？**
A：脚本会在 `subprocess.CalledProcessError` 时把 `PROJECT_VER` 回滚到原值。若脚本被 Ctrl-C 强制打断，可能留在递增后的状态 —— 手动看一下 `CMakeLists.txt` 改回即可。

**Q：想复用已编译好的 bin，不想重编译？**
A：加 `--skip-build`。此时不 bump、不编译，按 `PROJECT_VER` 当前值上传现有 bin。

**Q：服务器返回 409 版本已存在？**
A：同产品同版本已入库。用 `--version` 指定一个新版本，或先去后台删除旧记录。

**Q：首次运行没有 `.ota_env` 怎么办？**
A：脚本会提示路径并交互式读密码。写一次密码后，以后跑脚本即免密。
