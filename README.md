# Sila P4+C5 Codex Pet USB 终端

本分支把参考工程 `E:\ESP32P4\esp32p4_6.2in_axs15260d` 的 Codex Pet USB 应用移植到 Sila P4+C5 AIbox。参考基线为 `codex-pet-usb` 分支提交 `e576444`；显示、触摸、电源和音频按当前 AIbox 硬件重新适配，没有直接沿用参考板 GPIO。

## 当前功能

- AXS15260D 6.2 寸 MIPI-DSI 显示，物理分辨率 452×1280，应用横屏 1280×452。
- LVGL 9.5 Codex Pet 界面，左上角使用 48x48 黑色 ChatGPT 结形标识并与消息中心标题对齐；内置 8 套兜底形象、消息中心和一周剩余额度显示，不再显示已取消的 5 小时窗口，横屏左侧宠物及其右上气泡已同步下移 16 像素。
- USB CDC + MSC 复合设备：上位机通过 CDC 推送 Codex 事件和动态宠物素材，同时提供按 `Mac/`、`Windows/` 分类的内置工具 U 盘。
- 独立 `pet_assets` A/B 素材分区：电脑切换形象后按 SHA-256 判断是否需要上传，完整 CRC 校验通过后热切换，传输中断继续使用旧槽。
- AXS15260D 触摸使用 GPIO27 INT 唤醒独立任务，LVGL 回调只读取缓存；触摸与 AXP2101 复用 I2C1。
- ES8389 提示音输出，单声道 Opus 解码后复制到左右两个输出通道。
- Windows 和 macOS 上位机源码、安装脚本及自检工具位于 `tools/`。

## 移植边界

参考工程和 AIbox 的板级差异如下：

| 功能 | 参考工程 | 当前 AIbox |
| :--- | :--- | :--- |
| LCD 复位 | GPIO24 | GPIO26 |
| LCD 背光 | GPIO29 | GPIO30 |
| 触摸总线 | I2C0，GPIO26/27 | I2C1，GPIO28/29 |
| 触摸中断 | GPIO25 | GPIO27 |
| 触摸复位 | GPIO28 | 与 LCD 复位共线，驱动按未连接处理 |
| 电源管理 | 无 AXP2101 前置初始化 | AXP2101：ALDO2=1.8V、ALDO3=1.5V、ALDO4=3.3V |
| 音频 Codec | ES8311 | ES8389，无 MCLK，PA_CTRL=GPIO31 |
| 方向按键 | GPIO47 | 未引出，固定横屏 |

## 显示与触摸链路

显示沿用已知可用 AXS15260D 组合：LVGL 内部色深 16 位，面板和显示层使用 RGB888；显示缓冲位于 PSRAM，双缓冲、软件旋转，`avoid_tearing=false`。应用在创建界面前设置 `LV_DISPLAY_ROTATION_90`。针对 `esp_lvgl_port 2.7.2` 显示注册返回后会释放内部递归锁的时序，主任务用外层 LVGL 锁覆盖“注册显示 + 初始旋转”，避免 LVGL 任务在两者之间抢占。

触摸链路为：

```text
GPIO27 INT
    -> codex_touch 独立任务读取 AXS15260D
    -> 严格验帧与 I2C 恢复
    -> 更新最近坐标和按压状态
    -> LVGL 事件模式读取缓存
```

全 `FF` 空闲帧和“没有新事件”不会伪造松开动作；持续非法帧由现有触摸驱动执行 I2C 总线恢复。

## 主要目录

| 路径 | 作用 |
| :--- | :--- |
| `main/main.c` | AXP2101、LCD、LVGL、触摸和 Codex Pet 启动顺序 |
| `main/axs15260_lcd.c` | AIbox AXS15260D 板级显示实现 |
| `main/codex_link.c` | USB CDC JSON 事件、宠物素材二进制流接收与界面更新 |
| `main/codex_sound.cpp` | ES8389 提示音解码与双通道输出 |
| `components/codex_pet/` | 宠物、A/B 素材存储、消息流、气泡、字体和内置图像资源 |
| `components/esp_lcd_axs15260/` | AXS15260D LCD 与稳定触摸底层驱动 |
| `main/boards/sila-p4c5/` | AXP2101 和 AIbox 板级引脚配置 |
| `tools/` | Codex 会话跟踪、图形上位机、安装和自检工具 |
| `usb_driver_disk/` | 驱动 U 盘镜像源：`Windows/` 副屏 INF/CAT/DLL，`Mac/` macOS 上位机 |

## 构建

```powershell
cd E:\ESP32P4\ESP32P4C5_AIbox
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env'
cmd /c '"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat" && idf.py build'
```

构建成功以输出包含 `Project build complete` 为准。构建成功只能证明固件可编译；烧录后仍需通过串口日志和实机确认供电、方向、颜色、触摸及左右声道。

## 订阅与额度显示

`token_count` 事件携带可选 `plan` 字段（`plus/pro/prolite/free/team/business/enterprise/edu`），来自官方 app-server 返回的 `planType`——auth.json 里的 JWT claim 可能过期，不用它。固件在 "Codex" 标题右侧显示徽章（`plus`→Plus、`pro`/`prolite`→Pro，未知套餐原样显示），收到 plan 前徽章隐藏。

额度槽位约定（v5 起）：周窗口(10080 分钟)固定放 `secondary`，账号级短窗口(如 Plus 的 5 小时/300 分钟)放 `primary`；单窗口套餐 `primary=-1`。固件额度行是两格 flex 布局——"5 小时"格默认隐藏，`primary` 和 `secondary` 同时有效才显示，此时与"1 周"格并排各占一半；隐藏时"1 周"格自动占满整行，卡高恒定 88 像素，不挤宠物。模型专属限额（如 `codex_bengalfox`）仍然只做排除处理。

## 会话状态显示

上位机解析 rollout 的 `turn_context` 与 `token_count`，通过新增的 `session_status` 事件推送三个字段：

| 字段 | 来源 | 说明 |
| :--- | :--- | :--- |
| `model` | `turn_context.payload.model`，缺失时回退 `collaboration_mode.settings.model` | 例如 `gpt-5.6-sol` |
| `effort` | `turn_context.payload.collaboration_mode.settings.reasoning_effort` | 板端映射为 `最低/低/中/高/极高` |
| `tps_tenths` | 相邻两次 `token_count` 的 `total_token_usage.output_tokens` 增量 ÷ 时间差 | 输出 token/秒 ×10，负值表示未知 |

速度用 α=0.4 的指数平滑：工具调用期间不产出 token 但时间在走，单次采样会掉到个位数，平滑后实测区间从 3.3~49.1 收敛到 17.7~40.2。相邻两次差值小于 0.5 t/s 不重发；空闲超过 300 秒重新取基准而不是算出虚低的均速。

切换会话时整扫一遍 rollout 播种（`turn_context` 在文件开头，不能像 `token_count` 那样只读尾部窗口），之后由 tail 增量喂给同一个跟踪器。设备重新枚举时上位机也会补推一次。

协议版本随之从 4 升到 5，旧固件配新上位机会明确回 `version_mismatch` 并提示刷固件，而不是静默丢事件。

## 上位机

Windows 一键入口：

```powershell
tools\run_host_windows.cmd
```

Windows 调试入口：

```powershell
tools\run_host_debug_windows.cmd
```

macOS 入口：

```bash
chmod +x tools/install_mac.sh tools/run_host_mac.command
./tools/run_host_mac.command
```

命令行会话跟踪：

```powershell
python tools\codex_tail.py
```

上位机默认查找 `VID:PID=303A:4001` 的 USB CDC 设备。macOS 使用系统自带的 CDC/MSC 驱动，不需要安装任何 INF；`Windows/` 目录里的 xfz1986 是副屏 IDD 驱动，macOS 上没有对应实现。

app-server 候选路径按平台区分：Windows 走 AppX 仓库 → 运行中进程 → VS Code `win32-x64` 扩展；macOS 走 `/Applications` 与 `~/Applications` 下的 `Codex.app` / `ChatGPT.app`，再退到 VS Code 的 `darwin-arm64` / `darwin-x64` 扩展。两个 mac 安装脚本都会挑一个自带 tkinter 的 Python（Darwin 上优先 `/usr/bin/python3`），已有虚拟环境缺 tkinter 时自动重建。生成的 `dist/CodexPetHost.exe` 和 `dist/CodexPetHost` 不纳入源码分支，可分别通过 `tools/build_exe.ps1 -Clean` 和 `tools/build_exe.sh --clean` 重建。

## 动态宠物素材

- 内置的 8 个 `.cpet` 包位于 `assets/codex_pets/packages/`，上位机成品会将其一并打包。
- 默认 8 套形象直接使用固件内置资源，只发送形象 ID，不再重复上传同一份像素数据。
- CPET v2 每帧使用 `96x104` 的 I8 索引图、256 色 BGRA 调色板和透明索引；LVGL 以 2 倍缩放显示为 `192x208`，相较旧版 `48x52` 源帧提供 4 倍有效像素，同时每包仅从 556.3 KiB 增至 613.3 KiB。
- `CONFIG_LV_BIN_DECODER_RAM_LOAD=y` 让 LVGL 9.5 先完整解码索引帧再缩放，规避局部行解码器按显示宽度读取源索引造成的越界。
- 自定义素材切换时读取设备 A/B 两槽的形象 ID、SHA-256 和大小；活动槽一致时直接切换，非活动槽命中时只原子更新首扇区并复用整包。
- 两槽都未命中时，使用 64 KiB Block Erase 加速擦除非活动槽，再通过 CDC 发送原始二进制包；设备校验包头、载荷 CRC32、ID 和 SHA-256 后，最后写入有效头并切换槽。
- 设备启动时选择 generation 最大的有效槽；两个槽都无效时使用固件内置 Codex 形象。
- 自定义素材包可放到 `%USERPROFILE%\.codex\avatar_assets\<形象ID>.cpet`，同名用户包优先于程序内置包。
- Codex Desktop 社区形象安装在 `%USERPROFILE%\.codex\pets\<形象ID>\`；设置项写入的 `custom:<形象ID>` 会由上位机规范化为设备素材 ID，再自动查找并同步同名 `.cpet` 包。
- Codex Desktop 当前选择是自动同步的优先信息源，上位机保存的形象只在客户端未写入选择时回退；配置变化每 0.5 秒检查一次，已缓存或内置形象通常 1 秒内生效，首次上传还需约 2～3 秒。

从 `assets/codex_pets/<形象ID>.webp` 生成设备包：

```powershell
python tools\build_pet_assets.py --format package --pets codex seedy
```

动态分区表第一次启用时必须执行完整 `idf.py flash`，只烧应用程序无法创建新的驱动盘和宠物素材分区。

## 驱动 U 盘

- 设备保持 `VID:PID=303A:4001`，接口 0/1 为 CDC，接口 2 为 MSC 大容量存储。
- `assets` FAT 分区位于 `0x810000`，大小 `0x400000`（4 MiB），随 `idf.py flash` 自动烧录。2 MiB 布局在 Windows 首次写入系统卷信息后实测不稳定，因此没有继续采用。
- 私有 `pet_assets` 分区位于 `0xC10000`，大小 `0x3F0000`；不会作为盘符暴露给 Windows，设备按分区容量动态划分为两个约 1.94 MiB 的原子更新槽。
- U 盘镜像只取 `usb_driver_disk/`，不会把 `assets/codex_pets/` 等开发素材打进 Flash。
- 盘内分为 `Mac/` 和 `Windows/`：Mac 目录提供可独立安装的 Codex Pet macOS 上位机源码与脚本；Windows 目录提供 `xfz1986_usb_graphic.inf`、已签名的 CAT、UMDF DLL、`install_driver.cmd` 和安装说明。
- `autorun.inf`、`sila.ico` 和平台选择说明保留在根目录，确保 Windows 盘符名称与图标继续生效。
- 副屏驱动只匹配 `USB\VID_303A&PID_2987` 或 `USB\VID_303A&PID_2986&MI_00`；当前 Codex Pet 的 `PID_4001` 使用 Windows 内置 CDC/MSC 驱动，不会绑定副屏驱动。
- 一周剩余额度由上位机调用 Codex 官方 app-server 的 `account/rateLimits/read` 获取，只采用 `limitId=codex` 且窗口为 10080 分钟的账号周额度；模型专属额度不会再被误显示为账号周额度。
- Windows 商店版 Codex 升级后，上位机优先从当前用户的 AppX 注册信息定位最新 `codex.exe`，不依赖 PM2 启动时固化的旧 `PATH`；WindowsApps 核心程序会复制为带版本指纹的缓存，并在请求失败时重新发现、切换新版重试。VS Code 扩展和上一版有效缓存作为兜底，因此 Codex Desktop 常规升级后无需手工修改路径。

## 验证状态

- 源码与板级适配：已移植。
- ESP-IDF 5.5.4 构建：已通过，输出包含 `Project build complete`。
- COM10 烧录：已通过，ESP32-P4 rev v1.3，Bootloader、分区表和应用镜像哈希校验通过。
- 串口启动：已确认 32 MiB PSRAM、AXP2101、MIPI DSI、AXS15260D、LVGL 场景、触摸固件 `0x0013`、GPIO27 INT、USB CDC 和 ES8389/I2S 初始化成功。
- USB CDC：已收到电脑端 `token_count`、`pet_avatar`、`ping` 和 `function_call` 事件，界面刷新日志正常。
- 周额度：2026-08-11 12:48 在 Codex Desktop 已升级到 `26.803.10989.0`、PM2 仍保留旧版环境变量的条件下，实测自动定位新版 app-server，读取官方账号 `Codex Weekly` 10080 分钟窗口并向板端发送剩余 89%、重置日期 8 月 18 日；设备随后上报协议 v4、固件 `b3c8cb9`。模型专属第二窗口不可用时显示未知，不再冒充账号周额度。
- 动态素材：协议 v4、素材协议 v2 实测 613.3 KiB 高清素材首次上传 2.467～2.483 秒，A/B 已缓存素材复用 47 ms；Dewey 与 Fireball 两次真实擦写后连续动画无 Guru、panic 或 WDT，硬件复位可从槽 A 恢复 Dewey 57 帧 `96x104` I8 素材。
- 社区形象：2026-08-09 已移除 GUGUGAGA、ikunchick 和 Usagi，改为安装 Snoopy & Woodstock、Lucky Cat 和 Azukisan；三个网站 V2 包均通过 8×11、1536×2288 与透明度校验，设备 CPET 包已逐个真实上传和切换，硬件复位可从素材分区恢复 `snoopy-woodstock` 57 帧素材。
- USB MSC：4 MiB `assets.bin` 已解包校验，根目录、`Mac/`、`Windows/` 内共 13 个文件，文件大小和 SHA-256 与 `usb_driver_disk/` 源文件全部一致。
- 上位机成品：协议 v4 `CodexPetHost.exe` 大小 13,419,909 字节，归档内包含 8 个 CPET v2 素材包；2026-08-11 构建产物与 PM2 部署副本 SHA-256 均为 `03681CC72C4CAEA9ECCEE43E5A31C2F553E91D9BFCB2F2AB8B9D998C71C7388B`。2026-08-09 实测旧上位机仍保存 `snoopy-woodstock` 时，PM2 新版启动后以 Codex Desktop 的 `custom:azukisan` 为准，连接设备至完成缓存切换共 2 秒；运行期间设置变化每 0.5 秒检查一次。
- 屏幕方向与颜色、实际触摸坐标、左右喇叭出声效果仍需人工观察或操作确认；不能仅凭初始化日志判定物理效果。
