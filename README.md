**简体中文** | [English](README_EN.md)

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

## 可靠性修复（2026-09-05）

默认 INFO 日志仅记录 CDC 实际连接变化、用量 UI 摘要、控制结果和关键启动状态；重复线路设置不打印，事件接收详情、会话同步和周期电源快照降为 DEBUG。运行统计每 60 秒输出一次，初始化电源快照与警告、错误日志保留。

会话列表会排除 `session_meta.source.subagent.other = guardian` 的内部审批会话，避免审批事件占用最近任务名额、覆盖用户任务的模型及消息状态；正常用户任务和协作子任务仍保留。USB 未识别时上位机会等待重新连接，电脑端额度查询成功不代表屏幕已收到数据。

底部控制已改为“桌面当前任务下一次发送的设置”：屏幕仅发送下一档/切换快速模式动作，上位机从实际菜单读取档位范围，不按固定档数推断 `high/ultra`。控制不再预写或回滚全局 `config.toml`，回读成功后才确认；全局默认与历史会话日志不会覆盖底部控制状态。

`control_status` 提供短期上下文令牌，`control_request` 携带 `request_id/context/action`，`control_result` 回显编号及原令牌。上位机核对窗口、项目、任务标题、Git 分支和模型，拒绝过期或变化的上下文；重复请求只执行一次，固件忽略迟到应答。UI Automation 的上下文依据可见标题，并非服务端任务 UUID；同窗口内项目、标题、Git 分支及模型完全相同的任务无法严格区分。Windows 当前支持该控制；Mac 未实现新的确认接口时显示未就绪，不退回修改全局默认。

后台每 3 秒仅做无弹窗读取；快速模式只有菜单可见或刚执行后回读才确定，确认结果保留最多 10 秒，随后图标降低亮度表示未知。点按始终先读取实际开关再切换，不能把闪电称为固定 1.5 倍速。强度保持原文字并加省略号表示等待，快速模式等待时显示黄色；两项共享单次在途限制，15 秒无应答转为待确认。若用户正在操作 Desktop 菜单，控制会拒绝抢占。

若 Desktop 要求确认 Ultra 与完整访问权限的组合，上位机只取消本次待确认操作并提示在电脑端处理，不自动批准权限。该档位须完成 Desktop 自身确认后才能正常切入。

- CDC 线路关闭、USB 卸载和重新连接按会话清理半行、素材流、丢弃计数及旧发送消息；素材传输连续 30 秒没有进展时中止。上传未完成时的取消使用关闭 DTR/RTS，不向二进制流中塞入 JSON。
- A/B 目标槽擦除前立即标为无效，复用前重新读取并校验；布局、CRC、状态表、帧索引及帧时长全部通过才提交。CRC 使用 ESP-IDF 5.5.4 ROM 接口并保持原包格式。
- 提交/激活成功应答在 LVGL 真正热加载完成后发送；失败保留旧 PSRAM 形象并允许重试。新固件的 `avatar_status.apply_ack` 允许上位机对相同素材的再次应用也等待确认。
- CDC 发送任务独立保存半包及偏移，队列满不再丢弃已发送消息的尾部。上位机使用有界增量行解析及事件邮箱，等待素材应答时保留触摸控制消息，并处理串口短写。
- UI 事件队列上限为 32；额度、会话和气泡状态合并，正式消息保持顺序。相同额度快照不重复刷新，相同进度条值不重建动画。高强度模式仍保留常驻特效。
- 触摸明确读错误持续 200ms 时恢复松开；无新事件和全 FF 空闲帧不直接伪造释放。音频队列空闲 500ms 或静音后关闭输出，物理电流及爆音需实机确认。
- 上位机账号额度查询转为后台单任务，打字机帧间处理设备事件。Mac 工具盘源码与 `tools/` 同步；显示/PPA 参数沿用原稳定配置。
- Windows 打开串口前预设 DTR/RTS 为关闭，清理缓冲后再拉高；板端按 TinyUSB 的 DTR 连接语义划分会话，避免 RTS 保持开启时漏发重连握手。音频适配 `esp_codec_dev 1.5.11` 重新配置前关闭 I2S 的行为，在重新开启输出前恢复通道，避免重复关闭错误；升级组件时需复核此顺序。
- Windows Desktop 选择器识别兼容 `GPT-6 Astra 高` 按钮和中英混用的 `Select effort` 菜单，避免把选择器名称变化误判为窗口不可访问。

2026-09-11 补充（已编译，未烧录实机）：

- 低额度提示音改为跨阈值触发：上位机每 30 秒强制重发 `token_count`，原先按当前值判断会在周额度 ≤20% 期间每分钟响一声直到额度重置；现在只在从 >20% 跌到 ≤20% 时响一次，回升后再跌才重新提醒。
- 触摸回调栈：`control_request` / `set_dictation` 的行缓冲从 1 KB 缩到 192 字节，TX 队列项改为临时堆分配，`codex_touch` 任务栈提到 6144。此前点按强度/闪电/logo 时该 4 KB 栈上要叠 2 KB 缓冲加 newlib 格式化路径，余量不足。
- 驱动 U 盘挂载失败不再 `ESP_ERROR_CHECK` 重启整机，改为告警后以纯 CDC 继续运行；esp_tinyusb 2.2.1 在没有存储时按“无介质”应答 MSC。
- 握手补救：Windows 上位机进程被 PM2 强杀后，板端收不到 DTR 下降沿，仍把线路当作已连接，之后每次重新打开串口都不再发 `hello`（但 JSON 查询照常应答）；COM3 实测复现，不依赖固件版本。上位机 `open_codex_serial` 现在等不到 hello 时依次：显式发 `{"type":"hello"}`（新固件原样重发）、用 `avatar_status` 探测线路是否在线、在线则把 DTR/RTS 拉低 0.5 秒再拉高重新握手，10 秒内仍失败才放弃；实测 4/4 冷启动均在 3.5 秒内恢复。固件同步新增 `hello` 请求处理。
- Windows 安装脚本：`tools/install_windows.ps1` 的 `Invoke-BasePython` 参数原来叫 `$Args`，会被 PowerShell 自动变量遮蔽，首次安装（还没有 `.host_venv`）时 `py -3` 不带参数进入交互式 REPL 卡死；已改名并检查退出码。三个 `.ps1` 补上 UTF-8 BOM：Windows PowerShell 5.1 把无 BOM 文件按 GBK 解码，行尾为“。”的中文注释会吞掉下一行（`monitor_host.ps1` 的 `$env:PATH` 设置就是这样被注释掉的）。PM2 空日志路径改为 `\\.\NUL`，裸写 `NUL` 会在仓库根目录生成真实文件。
- 未处理、待后续决定的项：任务看门狗仍整体关闭；提示音开输出后立即拉高 PA 可能爆音；CDC RX 512 字节与每 256 字节一次 Flash 写限制素材上传速度；`main/usb_screen/`、`main/app_video.c`、`main/assets/` 是本分支不编译的遗留文件。

回归命令：

```powershell
.host_venv/Scripts/python.exe -m unittest discover -s tools -p 'test_*.py'
.host_venv/Scripts/python.exe tools/firmware_host/run_tests.py
```

第二条命令直接编译生产存储代码和接收逻辑，在 Windows 使用 NDK Clang 与 Espressif LLD；只对 Flash、串口及 RTOS 外部依赖使用桩。测试说明见 [设备端回归](tools/firmware_host/README.md)。历史实机结果见文末；不能把历史固件验收当作本次固件已经烧录。

2026-09-05 本轮修复已在 COM94 烧录至 ESP32-P4 v1.3，运行 CDC 为 COM13。36 项 Python 测试及 7 项 C 回归通过；实机验证上传中断恢复、30 秒超时、非法素材拒绝、有效素材上传与槽切换、连续重连 10 次及连续 1000 条气泡事件后应答正常。最终固件连续采集 240 秒未见崩溃或看门狗，RX 栈最小余量 1540 字节，PSRAM 空闲约 19.8 MiB；重启后能恢复 Azukisan 素材。触摸操作期间仍有间歇性 I2C 读取 `ESP_ERR_INVALID_STATE`，画面闪烁、漏点和实际听感需现场确认，不能视作已全面消除。最终固件、上位机哈希及分轮日志见本机 `build/pet_firmware_tests/验证记录.md`。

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

## ESP32-P4X（ESP32-P4 芯片 v3.x）适配说明

本仓库各分支自 2026-09 起以 **ESP32-P4X**（ESP32-P4 芯片版本 v3.x，实测 v3.2）为目标板，
使用 ESP-IDF **v5.5.5**（v3.x 最低要求 v5.5.3 / v6.0）。v3.x 与 v1.x 固件**互不兼容**，
把 v1.x 固件烧进 P4X 会下载失败或起不来。本分支已做的改动：

- `sdkconfig.defaults*` / `sdkconfig`：`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`、
  `CONFIG_ESP32P4_REV_MIN_300=y`（v3.0/v3.1/v3.2 都能启动）、`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y`。
  旧 v1.x 板改回 `=y / REV_MIN_100 / 360 MHz`。
- **DSI PHY 时钟**：旧宏 `MIPI_DSI_PHY_CLK_SRC_DEFAULT` 固定为 `PLL_F20M`，v3.x 的 PHY PLL 参考源只剩
  XTAL/APLL/CPLL/SPLL/MPLL，`esp_lcd_new_dsi_bus` 会直接 `abort()`；所有屏驱动的 `phy_clk_src` 已改为 `0`
  （由驱动按芯片版本自动选：v1.x → PLL_F20M，v3.x → XTAL）。
- **ESP-Hosted SDIO 只能 1-bit**（用到 C5 联网的分支）：P4X 板 4-bit 模式下 D2/D3（P4 IO16/IO17 ↔ C5
  GPIO14/GPIO13）读回位被置 1，ROM 下载模式和运行态都失败；`CONFIG_ESP_HOSTED_SDIO_1_BIT_BUS=y`，
  D1=IO15 作中断线。硬件修好 D2/D3 后改回 4-bit。P4 经 SDIO 给空白 C5 首刷固件的流程见 `main` 分支。
- **AXP2101**：P4X 板上电默认 `DCDC3=0.9V 开`，新版电源树未确认 DCDC3 负载前，板级代码不再关闭
  DCDC3（原 v1.x 板代码会关）。AXP 在 I2C1（IO28/29）地址 0x34，`AXP_IRQ=IO6`，均已实测。
- **esp_video**（用摄像头的分支）：1.3.1 在 v3.x 上启动 ISP 报 `subwindow exceeds window range`
  （AWB 参数未清零），需升级到 ≥ 2.2.0（本仓库用 `^2.4.1`）。
- Windows 构建注意：组件仓库用 `components-file.espressif.cn` 镜像；VS Code 扩展导出的 `ESP_IDF_VERSION`
  必须是 `5.5`（major.minor），写成 `5.5.5` 会让 Wi-Fi Remote 配置整段消失。详见 `main` 分支 README。

各分支在 P4X 上的实机验证状态以该分支提交说明为准；未注明"已验证"的表示只做了编译验证。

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

## 思考等级与快速模式

底部左侧直接显示模型名称，中间原样显示 Desktop 选择器的思考等级，右侧闪电控制快速模式。设置作用于当前可见任务的下一次发送，不改变正在运行的轮次。等级只按实际菜单的当前位置和总项数循环，回到第一项时也必须回读确认；不同模型不共用固定的档位表。

Windows 上位机通过 UI Automation 操作选择器，按窗口、项目、任务标题、Git 分支及模型核对上下文。后台刷新不打开菜单；点按时才打开菜单、执行一次动作并重新打开回读结果。遇到任务切换、菜单占用或权限确认则失败提示，不修改全局配置兜底。请求编号、令牌、重复请求处理和超时行为见“可靠性修复”。

闪电灰色表示已确认关闭，琥珀色表示已确认开启，黄色表示等待；状态无法确认或确认超过 10 秒时降低亮度。快速模式没有固定 1.5 倍速承诺。额度条动效使用独立的文案映射，未知等级保持静态，快速状态未知时不叠加加速动效。

## logo 一键语音对话

点左上角 ChatGPT logo：板端发 `set_dictation {action:"toggle"}`，上位机用 UI Automation 点 Desktop 输入框旁的**"听写"**按钮开始语音输入；再点一次 logo 则点**"转录并发送"**，说过的话转成文字直接发出成为新一轮对话。听写中 Desktop 那排按钮变为"取消听写 / 停止听写 / 转录并发送"，上位机按此判定状态并回 `dictation_set {ok, on}`；板端听写中把 logo 染红呼吸、开始/结束各有提示音。此功能只有 UI 自动化路径（Windows UIA / macOS AX），没有 config 兜底。

**应答语义**：底部只接受与在途请求编号及原上下文匹配的 `control_result`，旧版 `effort_set` / `fast_set` 不再改变底部状态。上位机拒绝旧版设置命令并提示更新固件，避免不带上下文的操作修改错误任务。

**macOS**：`tools/codex_desktop_mac.py` 用 Accessibility API 实现与 Windows 对等的接口（`available / DesktopPicker / apply_dictation / diagnose / access_hint`），上位机按平台由 `desktop_backend()` 选择后端。已在 Codex Desktop 152.x（`ChatGPT.app`，bundle `com.openai.codex`）上核对控件树：Chromium 默认只暴露两个 `AXMenuBar`，给应用元素设 `AXManualAccessibility` / `AXEnhancedUserInterface` 后才出现 `AXWindow → AXWebArea`，判定就绪必须看到窗口和网页区域而不能数节点总数（菜单栏本身就有两百多项）；主窗口在其它桌面空间或被最小化时 `AXWindows` 为空，后端明确报"窗口不可访问"。选择器是输入框右下的 `AXPopUpButton`，标题为 `<模型名> <档位>`（如 `GPT-6 Astra 高`，模型名不限定格式，空态为 `选择强度`）；听写按钮 `AXButton "听写" / "停止听写" / "转录并发送"` 与 Windows 同名。菜单实测为 `AXGroup "Select effort"`（英文 aria-label）内的 `AXMenuItem "强度"`、带 `AXValue` 的 `AXMenuItem "启用快速模式/启用标准模式"` 倍速开关和 `AXStaticText "<模型> <档位>，第 N 项，共 5 项。"`，名字全在 `AXDescription` 上，所以按名字而非角色匹配，搜索范围限定在窗口内以跳过菜单栏。26.8 时按真机实测为五档 轻度/标准/深度/极高/Ultra，config 为 high 时选择器停在第 3 项、按钮短标签为"高"；Desktop 26.930 在极高与 Ultra 之间新增 Max，`EFFORT_SLOTS` 改为 `(low, medium, high, xhigh, max, ultra)`，档位少的模型是同一顺序的前缀，到达目标项后再用文案复核（新旧文案都收录）。这与 Windows 后端按 minimal 起算的 `EFFORT_ORDER` 差一档，Windows 侧尚未用同样方法实测。Desktop 改选择器不回写 config.toml，所以上位机写 config 与驱动选择器两步都要做。在 gpt-6-astra 上实测：切 中/Ultra/高 各 2~3 秒，倍速开关和听写开始/取消均成功。用 `AXPress` 代替鼠标点击，方向键/ESC 通过 `CGEventPostToPid` 只发给 Codex 进程（不抢前台、不动鼠标）。前置条件是授予"辅助功能"权限：TCC 按解释器真实路径记账，`venv/bin/python` 是符号链接，要放行的是 `accessibility_target_path()` 解析出的 Homebrew/python.org 可执行文件；`python3 codex_desktop_mac.py grant` 会打开设置页并在 Finder 里选中该文件，`trust` 查看状态，系统提示框每个进程只弹一次。未授权时后端返回失败并通过 `access_hint()` 让上位机日志写明原因（每分钟最多一次）。诊断命令：`read` 分步自检、`dump` 导出窗口控件树、`menu` 打开选择器菜单并导出新增节点。依赖 `pyobjc-framework-Cocoa/ApplicationServices/Quartz`（requirements-host.txt 的 darwin 条件），U 盘 `Mac/install.command` 会一并复制、安装、清理旧模块并在结尾检查授权状态。

**macOS 与底部控制**：底部强度/倍速已改为带上下文确认的 `control_snapshot / control_action` 协议（见"可靠性修复"），Mac 后端的 `set_effort / set_fast / read_state` 尚未接到这套协议上，所以 Mac 上底部等级和快速模式显示未就绪、点按不生效，不退回修改全局 config；听写、诊断与授权提示不受影响。接入方式是在 `DesktopPicker` 上补 `control_snapshot()`（读选择器按钮标题，不开菜单）与 `control_action()`（开菜单按实际项数移动/切换后回读），`ControlCoordinator` 即可自动启用。

**后台日志**：上位机自行维护 `~/.codex_pet_host/logs/host.log`，单文件上限 8 MiB、最多保留 3 个历史文件；PM2 的标准输出改送系统空设备，避免双重持有同一日志文件和长期运行后无限增长。

## 设备重启与消息补发

固件每次上电随机生成 `boot_id` 随 `hello` 上报。上位机只在 `boot_id` 变化时补发最近 3 条回复（消息中心不持久化，重启后为空）；单纯重启上位机或 USB 抖动重连不会重放，避免重复卡片。注意 `open_codex_serial()` 在打开串口时就把第一条 `hello` 读走了，它挂在 `ser.codex_hello` 上，`HostWorker` 连接后立刻交给 `handle_hello()` 处理（记录固件版本、推会话快照、按 boot_id 补发）；此前这条 hello 被吞掉，导致设备重启后既不补发也不推 `session_status`。上位机日志会在会话状态的模型/强度/倍速变化时记一条"发送会话状态"，便于确认设备到底收到了什么。其它已修的上位机缺陷：图形界面保存配置只覆盖有控件的键（`merge_ui_config`），不再抹掉手改的 `heartbeat_seconds` 等项；`save_config` 失败写 warning 而非静默；`pet_package_info` 按 (大小, mtime) 缓存，形象每 0.5 秒轮询时不再重读并重算 600 KiB 包的 CRC/SHA；Windows 进程查询改用 PowerShell `Get-CimInstance`（wmic 在 Windows 11 24H2 起移除），无 PowerShell 时回退 wmic；Desktop 自动化失败时把后端 `last_error` 写进日志（窗口不可访问、档位不可达、按钮不存在等）。构建注意：macOS 上 `export.sh` 会按 PATH 里的 `python3` 选虚拟环境，Homebrew 的 3.14 与已安装的 `idf5.5_py3.9_env` 不匹配时需 `PATH=/usr/bin:$PATH` 先选系统 3.9；组件仓库 `components-file.espressif.com` 经本地代理会 TLS 失败，构建时去掉 `HTTP_PROXY/HTTPS_PROXY`。

## 会话状态显示

上位机解析 rollout 的 `turn_context` 与 `token_count`，通过新增的 `session_status` 事件推送三个字段：

| 字段 | 来源 | 说明 |
| :--- | :--- | :--- |
| `model` | `turn_context.payload.model`，缺失时回退 `collaboration_mode.settings.model` | 例如 `gpt-5.6-sol` |
| `effort` | `turn_context.payload.collaboration_mode.settings.reasoning_effort`；CLI 0.160 起中途切换时另读 `thread_settings_applied.thread_settings.reasoning_effort` | 板端映射为 `极低/轻度/中/高/极高/Max/Ultra`（另有 `无`、`持续`），`xhigh`、`max`、`ultra` 是三个独立档位 |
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

app-server 候选路径按平台区分：Windows 走 AppX 仓库 → 运行中进程 → VS Code `win32-x64` 扩展；macOS 走 `/Applications` 与 `~/Applications` 下的 `Codex.app` / `ChatGPT.app`，再退到 VS Code 的 `darwin-arm64` / `darwin-x64` 扩展。两个 mac 安装脚本要求 Python 3.10+、Tk 8.6+，并实际创建隐藏窗口验证图形运行时；同时搜索 PATH、python.org 和 Homebrew 的版本目录，跳过 Xcode 附带的旧 Python。已有环境不兼容时先保留带时间戳的备份，再创建虚拟环境。后台启动保留虚拟环境解释器路径，避免符号链接解析导致依赖丢失。macOS 进程检查使用系统 `ps`，终止旧后台前还会核对命令行确属 Codex Pet，陈旧锁文件不会误伤复用同一 PID 的其它程序。

Homebrew Python 3.14 缺少 tkinter 时执行 `brew install python-tk@3.14`；其他版本安装对应的 `python-tk@版本`。U 盘安装日志保存在 `~/.codex_pet_host/logs/install.log`，失败时终端会保留报错；`bash usb_driver_disk/Mac/install.command --check` 可以执行安装和依赖检查而不打开部署窗口。U 盘 `Mac/` 目录里的上位机源码必须与 `tools/` 逐字节一致，改完 `tools/` 后执行 `tools/sync_mac_driver_disk.sh` 同步，`tools/test_driver_disk_mirror.py` 会校验；修改 `usb_driver_disk/` 后需要重新生成并烧录 assets 分区（0x810000，4 MiB），设备 U 盘内容才会更新。macOS 源码安装没有 `.cpet` 素材包（4.8 MiB 放不进 4 MiB 的 U 盘），内置形象按 `pet_asset_key()` 记键，只同步一次，不再每个轮询周期重发。

生成的 `dist/CodexPetHost.exe` 和 `dist/CodexPetHost` 不纳入源码分支，可分别通过 `tools/build_exe.ps1 -Clean` 和 `tools/build_exe.sh --clean` 重建。Mac 本地测试包默认以 `universal2` 架构构建，并使用 PyInstaller ad-hoc 签名；如果构建 Python 不含 universal2 运行库，PyInstaller 会直接报架构不兼容，需改用 python.org 的 universal2 Python，或仅为内部测试显式设置 `MACOS_TARGET_ARCH=arm64|x86_64`。

正式交付 Mac 客户前必须配置 Developer ID 与 notarytool 钥匙串凭据，并使用发布模式；该模式会执行签名、公证、票据装订和 Gatekeeper 校验，任何一步失败都会终止：

```bash
xcrun notarytool store-credentials "codex-pet-notary" \
  --apple-id "你的 Apple ID" --team-id "TEAMID" --password "app 专用密码"
export MACOS_CODESIGN_IDENTITY="Developer ID Application: 公司名 (TEAMID)"
export MACOS_NOTARY_PROFILE="codex-pet-notary"
./tools/build_exe.sh --release
```

### 上位机回归测试

测试位于 `tools/test_*.py`，用带 tkinter 的解释器逐个运行（macOS 用 `.host_venv/bin/python` 或 `~/.codex_pet_host/venv/bin/python`，Windows 用 `.host_venv\Scripts\python`）：

```bash
for t in tools/test_*.py; do ~/.codex_pet_host/venv/bin/python "$t"; done
```

| 文件 | 覆盖内容 |
| :--- | :--- |
| `test_codex_rate_limits.py` | 账号额度换算、`token_count` 归一化 |
| `test_avatar_sync.py` | 形象来源优先级、内置形象只同步一次 |
| `test_codex_controls.py` | 选择器按钮名匹配、Desktop 进程判定、日志压缩 |
| `test_control_coordinator.py` | 底部控制协调器：上下文令牌、过期/重复请求、菜单档位循环、Ultra 权限弹窗 |
| `test_device_stream.py` | 串口分段行解析、事件邮箱、短写、握手失败关端口、额度查询后台化 |
| `test_session_selection.py` | 审批(guardian)会话不占用最近任务名额 |
| `test_codex_cli_0160_compat.py` | 用 `tools/testdata/` 中真实 rollout 脱敏样本校验新版格式解析；云端宠物 ID、六档强度（含与固件 `EFFORT_TABLE` 一致性）、按数据库活动时间选会话 |
| `test_codex_host_macos.py` | macOS 进程识别与安全终止、venv 解释器保留 |
| `test_codex_desktop_mac.py` | Mac 后端六档映射、按钮名匹配、档位文案解析 |
| `test_host_bugfixes.py` | 配置键保留、素材包缓存、Windows 进程查询、听写失败原因透出 |
| `test_driver_disk_mirror.py` | U 盘 `Mac/` 与 `tools/` 逐字节一致 |

依赖 pywinauto 的用例在非 Windows 上自动跳过；`test_driver_disk_mirror.py` 失败时执行 `tools/sync_mac_driver_disk.sh` 同步后重跑。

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

社区形象（`npx petscodex install <id>`，装在 `~/.codex/pets/<id>/`，spritesheet 同为 8×9 格 1536×1872）用 `--user` 模式直接打成上位机优先查找的用户包：

```bash
npx petscodex install pikachu
python3 tools/build_pet_assets.py --user --pets pikachu trump ikun
```

输出到 `~/.codex/avatar_assets/<id>.cpet`，无需改仓库；上位机下一次轮询即可上传并切换。Node 走本地代理需设 `NODE_USE_ENV_PROXY=1`，否则 `raw.githubusercontent.com` 会 `fetch failed`。2026-09-06 已在 Mac 上安装 ikun / trump / pikachu 并真实上传切换验证。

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

## Codex 版本兼容（Desktop 26.930 / CLI 0.160，2026-10-07）

上位机最初按 Codex Desktop 26.8 适配，原有测试全部基于手写数据，Codex 升级后不会报错。用本机 Desktop `26.930.7945.0`、内置 CLI `0.160.1` 调用上位机自身函数实测后，修复了以下变化：

| 变化 | 影响 | 处理 |
| :--- | :--- | :--- |
| 本地自定义宠物迁到云端，`config.toml` 的 `selected-avatar-id` 变成 `pet_<hex>` | 形象回退成 Codex | 从 `.codex-global-state.json` 中 `electron-persisted-atom-state → migrated-cloud-pet-ids-v1` 反查 `custom:<名字>`，按键名递归查找；没有迁移记录的云端宠物仍回退 Codex |
| 推理强度变为 `low/medium/high/xhigh/max/ultra` 六档（`models_cache.json`） | `xhigh`、`max` 被合并显示成 Ultra，固件不认 `max` | 上位机、两个 Desktop 后端与固件 `EFFORT_TABLE` 统一六档；额度条能量档扩展为 0～6，仅 Ultra 用狂暴配色 |
| Desktop 中文档位文案改为 极低/轻度/中/高/极高/Max/Ultra/持续/无，型号名带连字符（`GPT-5.6-Sol`） | Windows 选择器正则匹配不上 | 文案取自安装包 `app.asar` 的 zh-CN 资源，新旧两套文案都收录；正则只要求首词含字母或数字 |
| 不再写 `event_msg.user_message`，用户输入改由 `item_completed` 的 `UserMessage` 承载 | 宠物任务卡不更新、听写呼吸不结束 | 解析 `UserMessage`；`response_item` 中 `role=user` 混有环境、IDE、浏览器上下文注入，不采用 |
| Windows 上 Codex 持续追加写 rollout 时文件 mtime 不刷新 | 多会话时可能选错当前会话 | 排序取 `max(文件 mtime, state_5.sqlite threads.updated_at)`，数据库不可用时退回 mtime |

界面自动化依赖的其余锚点（"选择强度"、"强度"、"{档位}，第 N 项，共 M 项。"、"启用快速模式/启用标准模式"、"聊天操作"、"提交或推送"）已在 26.930 安装包资源中核对仍存在，但切换强度、快速模式和听写尚未在真机界面上点测。账号额度 `account/rateLimits/read` 实测正常，当前套餐只有 10080 分钟周窗口，按"仅周额度"路径显示。

Codex 再次升级后，先从新版 rollout 按同样方式（每类记录一条、去掉正文与账号标识）替换 `tools/testdata/codex_cli_0_160_rollout.jsonl` 并运行 `test_codex_cli_0160_compat.py`。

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
