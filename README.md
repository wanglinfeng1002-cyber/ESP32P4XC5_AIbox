# Sila P4+C5 Codex Pet USB 终端

本分支把参考工程 `E:\ESP32P4\esp32p4_6.2in_axs15260d` 的 Codex Pet USB 应用移植到 Sila P4+C5 AIbox。参考基线为 `codex-pet-usb` 分支提交 `e576444`；显示、触摸、电源和音频按当前 AIbox 硬件重新适配，没有直接沿用参考板 GPIO。

## 当前功能

- AXS15260D 6.2 寸 MIPI-DSI 显示，物理分辨率 452×1280，应用横屏 1280×452。
- LVGL 9.5 Codex Pet 界面，左上角使用 48x48 黑色 ChatGPT 结形标识并与消息中心标题对齐；内置 8 套兜底形象、消息中心、额度卡（1 周剩余 + 双窗口套餐的短窗口剩余）、订阅徽章，以及当前会话的模型 / 推理强度 / 输出速度；横屏左侧宠物及其右上气泡相对旧位置上移 24 像素。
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

额度卡有两档布局：单窗口时内边距 12、行距 10、额度行 36 像素（文字与 8 像素进度条之间留 6 像素）；短窗口行出现时切紧凑档（10 / 8 / 32）并把宠物与气泡上提 14 像素避让，由 `codex_link_ui_t.set_dual_quota` 回调驱动。进度条是 `components/codex_pet/src/codex_quota_bar.c` 小组件：横向渐变、按剩余量变色（>50 蓝 / 20~50 琥珀 / ≤20 红，与低额度提示音阈值一致）、700 ms 缓动填充、填充到位后一道高光扫过填充区一次（不常驻动画）。

额度槽位约定（v5 起）：周窗口(10080 分钟)固定放 `secondary`，账号级短窗口(如 Plus 的 5 小时/300 分钟)放 `primary`，并附 `primary_window_minutes` 说明短窗口时长；单窗口套餐 `primary=-1`。固件额度卡是三行堆叠（会话状态 / 短窗口 / 1 周），高度自适应、底部对齐；短窗口行默认隐藏，`primary` 和 `secondary` 同时有效才显示，行标题按 `primary_window_minutes` 命名（300 → "5 小时剩余"，其余按小时/分钟），不再靠固件写死。`plan` 为空串时徽章隐藏（登出/未知）。模型专属限额（如 `codex_bengalfox`）仍然只做排除处理。

## 触摸切换推理强度

点击额度卡顶行的"强度 X"标签，按 低 → 中 → 高 → 极高 循环：板端发 `set_effort {effort}`，标签先显示"强度 X…"待定态；上位机把 `model_reasoning_effort` 写入 `~/.codex/config.toml` 顶层（临时文件 + 原子替换，其余内容不动），回 `effort_set {ok, effort, error}`，板端据此定格或回退并播放提示音。15 秒内未应答允许重试，覆盖首次无障碍树初始化和听写转录的最长等待时间。

生效语义：改的是 Codex 的默认值，对之后新开的会话或新一轮生效；正在运行的 turn 不受影响，Desktop 里手动选过的强度会覆盖该默认值。标签始终以 `turn_context` 实际生效的值为准：已写入的默认值与当前 turn 不同时显示为"强度 高→中"，新一轮按新值启动后恢复单值。循环切换从已写入的默认值继续。

## 气泡文本

**文本显示不全**：气泡随文本拉伸到上限宽度（210px，受左栏宽度约束）；超过后标签在可视区内以 45 px/s 左右往返平移，两端各停 700 ms，放得下则居中不动。不用 LVGL 自带的 `SCROLL_CIRCULAR`——它会先按固定宽度换行（中文逐字可断），结果是上下滚。

## 倍速开关与 Desktop 镜像

会话状态行布局：左侧模型名按 `gpt-5.6-sol → 5.6-Sol` 规则显示（去 `gpt-` 前缀、各段首字母大写、保留连字符）；中间只显示强度档位本身（最低/低/中/高/Ultra，优先取 Desktop 选择器/config 的默认值，切换待定时加省略号；标签放在撑满模型名与闪电之间的透明容器里居中，闪电固定贴右）；右侧是与 Desktop 相同的 Lucide 闪电图标作**倍速开关**（灰=关、琥珀=开，`tools/build_zap_icon.py` 生成 24×24 ARGB 资源，固件 recolor 上色）。Desktop 开关加速时会把 `service_tier = "priority"` 写进 config.toml，上位机每次心跳（5 秒）按 mtime 检查顶层键并随 `session_status.fast` 镜像到屏幕；同理 Desktop 改选择器的默认强度会写 `model_reasoning_effort`，随 `config_effort` 镜像，"高→中"箭头逻辑对两个方向都成立。屏幕点击倍速标签发 `set_fast {on}`，上位机写 `service_tier`（priority/default）后回 `fast_set`。进度条加宽到 12 像素。常驻动效由**能量档位**驱动：档位 = 展示强度在 minimal..xhigh 中的序号，minimal 静态，低/中/高/Ultra 的高光扫过与光点漂移速度按 1.6× / 1.0× / 0.65× / 0.38× 基准时长逐级加快；倍速开启再快 25%；Ultra 档无视剩余量改用红→品红的狂暴配色。

**Desktop 同步（Windows，`tools/codex_desktop_ui.py`）**：Codex Desktop 启动时只读一次 config.toml，之后不监视文件，所以光写 config 改不了它正在开的窗口。开机/设备重启/新线程还没有 turn_context 时，模型、档位、倍速直接取 config.toml 里 Desktop 写的 `model` / `model_reasoning_effort` / `service_tier` 兜底，设备 hello 后立即推一次，不再等第一轮对话。上位机在写完 config 后再用 UI Automation 驱动 Desktop 自己的选择器：找到标题 "ChatGPT" 的 Electron 窗口；Chromium 默认不开无障碍树（只暴露 7 个 Pane），对根 IAccessible 做一次 IServiceProvider/IAccessible2 查询后才升到完整模式，之后整个进程生命周期保持；点开输入框右下的"选择强度"按钮，菜单里 `MenuItem "强度"` 用左右方向键在 5 档（minimal/low/medium/high/ultra，文案 轻度/标准/深度/极高/Ultra；新版 Codex 第 5 档的运行时 id 是 `ultra`，`xhigh`/`max` 作为别名一律归入最高档）间移动，`CheckBox "启用快速模式"/"启用标准模式"`（名字随状态翻转）点击切换倍速，最后 ESC 关菜单并把鼠标放回原位。点击按屏幕坐标发出，若按钮所在点被其它窗口（截图工具、终端）遮挡，会先把 Codex 窗口拉到前台（最小化则还原）并校验该点属于 Codex 进程，操作完把原前台窗口还回去。实测每次 1.2~1.7 秒，Desktop 选择器随之改变，下一条消息即用新值；倍速切换 Desktop 会自己回写 config.toml。窗口不存在或非 Windows 时静默退回"只写 config"。屏幕显示始终以实际生效值为准。

## logo 一键语音对话

点左上角 ChatGPT logo：板端发 `set_dictation {action:"toggle"}`，上位机用 UI Automation 点 Desktop 输入框旁的**"听写"**按钮开始语音输入；再点一次 logo 则点**"转录并发送"**，说过的话转成文字直接发出成为新一轮对话。听写中 Desktop 那排按钮变为"取消听写 / 停止听写 / 转录并发送"，上位机按此判定状态并回 `dictation_set {ok, on}`；板端听写中把 logo 染红呼吸、开始/结束各有提示音。此功能只有 Windows 的 UI 自动化路径，没有 config 兜底。

**应答语义**：`effort_set` / `fast_set` 的 `ok` 以 Desktop 选择器是否真的改变为准——Desktop 在运行但自动化失败（被遮挡、控件没找到）回 `ok=false`，同时把刚写入的 config 恢复为旧值，板端回退并播错误音；Desktop 没运行时只写 config 也算 `ok=true`，并附 `desktop=false`。macOS 若检测到 Desktop 正在运行但没有实时自动化能力，则明确失败并回滚，避免屏幕与电脑显示不一致。板端所有待定态都有 1 秒看门狗，15 秒没应答自动回退。USB 发送不完整时重试 3 次，仍不完整则把剩余字节放回队首下次继续，不会丢半条命令。

**macOS**：`tools/codex_desktop_mac.py` 用 Accessibility API 实现与 Windows 对等的接口（`available / DesktopPicker / apply_dictation / diagnose`），上位机按平台由 `desktop_backend()` 选择后端。原理：给 Codex 应用元素设 `AXManualAccessibility=true` 让 Chromium 建 AX 树（对应 Windows 的 IAccessible2 查询），按 AXRole/标题找"选择强度"按钮、菜单里的 AXCheckBox/AXMenuItem 与"听写/转录并发送"按钮，用 `AXPress` 代替鼠标点击，方向键通过 `CGEventPostToPid` 只发给 Codex 进程（不抢前台、不动鼠标）。前置条件是给运行上位机的 python 授予"辅助功能"权限，首次调用会弹系统提示；未授权时退回只写 config。**该模块按 Chromium/Electron 的 AX 行为编写，尚未在 Mac 上实测**：请先执行 `python3 codex_desktop_mac.py dump` 导出实际控件树核对名字，`python3 codex_desktop_mac.py read` 输出分步诊断。依赖 `pyobjc-framework-Cocoa/ApplicationServices/Quartz`（requirements-host.txt 的 darwin 条件），U 盘 `Mac/install.command` 会一并复制并安装。

**后台日志**：上位机自行维护 `~/.codex_pet_host/logs/host.log`，单文件上限 8 MiB、最多保留 3 个历史文件；PM2 的标准输出改送系统空设备，避免双重持有同一日志文件和长期运行后无限增长。

## 设备重启与消息补发

固件每次上电随机生成 `boot_id` 随 `hello` 上报。上位机只在 `boot_id` 变化时补发最近 3 条回复（消息中心不持久化，重启后为空）；单纯重启上位机或 USB 抖动重连不会重放，避免重复卡片。

## 会话状态显示

上位机解析 rollout 的 `turn_context` 与 `token_count`，通过新增的 `session_status` 事件推送三个字段：

| 字段 | 来源 | 说明 |
| :--- | :--- | :--- |
| `model` | `turn_context.payload.model`，缺失时回退 `collaboration_mode.settings.model` | 例如 `gpt-5.6-sol` |
| `effort` | `turn_context.payload.collaboration_mode.settings.reasoning_effort` | 板端映射为 `最低/低/中/高/极高` |
| `tps_tenths` | 相邻两次 `token_count` 的 `total_token_usage.output_tokens` 增量 ÷ 时间差 | 输出 token/秒 ×10，负值表示未知 |

上位机只把当前活跃会话的行喂给会话状态跟踪器；其它被监听的会话文件不参与，避免两个会话的 `output_tokens` 相减得出假速度。`info` 为空的 `token_count`（只更新限额）不动速度基线。`session_status` 不附带用量快照，不会触发额度刷新或低额度提示音。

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
./tools/run_host_mac.command
```

命令行会话跟踪：

```powershell
python tools\codex_tail.py
```

上位机默认查找 `VID:PID=303A:4001` 的 USB CDC 设备。macOS 使用系统自带的 CDC/MSC 驱动，不需要安装任何 INF；`Windows/` 目录里的 xfz1986 是副屏 IDD 驱动，macOS 上没有对应实现。

app-server 候选路径按平台区分：Windows 走 AppX 仓库 → 运行中进程 → VS Code `win32-x64` 扩展；macOS 走 `/Applications` 与 `~/Applications` 下的 `Codex.app` / `ChatGPT.app`，再退到 VS Code 的 `darwin-arm64` / `darwin-x64` 扩展。两个 mac 安装脚本都会挑一个自带 tkinter 的 Python（Darwin 上优先 `/usr/bin/python3`），已有虚拟环境缺 tkinter 时自动重建。macOS 进程检查使用系统 `ps`，终止旧后台前还会核对命令行确属 Codex Pet，陈旧锁文件不会误伤复用同一 PID 的其它程序。

生成的 `dist/CodexPetHost.exe` 和 `dist/CodexPetHost` 不纳入源码分支，可分别通过 `tools/build_exe.ps1 -Clean` 和 `tools/build_exe.sh --clean` 重建。Mac 本地测试包默认以 `universal2` 架构构建，并使用 PyInstaller ad-hoc 签名；如果构建 Python 不含 universal2 运行库，PyInstaller 会直接报架构不兼容，需改用 python.org 的 universal2 Python，或仅为内部测试显式设置 `MACOS_TARGET_ARCH=arm64|x86_64`。

正式交付 Mac 客户前必须配置 Developer ID 与 notarytool 钥匙串凭据，并使用发布模式；该模式会执行签名、公证、票据装订和 Gatekeeper 校验，任何一步失败都会终止：

```bash
xcrun notarytool store-credentials "codex-pet-notary" \
  --apple-id "你的 Apple ID" --team-id "TEAMID" --password "app 专用密码"
export MACOS_CODESIGN_IDENTITY="Developer ID Application: 公司名 (TEAMID)"
export MACOS_NOTARY_PROFILE="codex-pet-notary"
./tools/build_exe.sh --release
```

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
- 上位机成品：当前协议 v5，归档内包含 8 个 CPET v2 素材包。Windows 打包排除了 pywinauto/comtypes 的测试模块和 Linux 后端；2026-09-02 本地验证生成的 `CodexPetHost.exe` 为 23,780,089 字节，SHA-256 为 `CBC29657F5CD4F93E65DEAF5C7E5C76AA45A6D9486CF11E049B4AD62C3153BA7`。该值用于核对本次构建产物，重新构建后应重新计算。2026-08-09 实测旧上位机仍保存 `snoopy-woodstock` 时，PM2 新版启动后以 Codex Desktop 的 `custom:azukisan` 为准，连接设备至完成缓存切换共 2 秒；运行期间设置变化每 0.5 秒检查一次。
- 屏幕方向与颜色、实际触摸坐标、左右喇叭出声效果仍需人工观察或操作确认；不能仅凭初始化日志判定物理效果。
