**简体中文** | [English](README_EN.md)

# ESP32-P4/C5 AIbox

当前分支 `6.2in-desk-setup` 已升级至小智 **2.6.0** 并迁移至 **ESP-IDF v6.1**，目标板为 `sila-p4c5-6.2in`：
ESP32-P4、ESP32-C5 ESP-Hosted Wi-Fi（2.12.9）、AXS15260D 6.2 寸屏及 ES8389 音频。
入口为 `main/main.cc` 和 `main/application.cc`，板级实现在 `main/boards/sila-p4c5-6.2in/`。

启动时 GPIO30 保持背光关闭。桌面首帧提交到 DPI 后，显示任务等待至少三次帧完成回调，确保新缓冲已经切入并扫描完整一帧，再恢复已保存的背光亮度。

默认唤醒词为“你好小智”（`CONFIG_USE_AFE_WAKE_WORD=y` + `wn9_nihaoxiaozhi_tts`）。首页采用暖木工作室场景，显示本地时间、年月日和星期，场景里的台钟由同一时钟驱动。六个应用直接绘在场景里，点物件或下方名称即可打开。2048、小恐龙和打砖块的游玩画面沿用大厅的木制玩具主题。AI 聊天随情绪切换 21 张暖木机器人静态表情。桌面铭牌、六个一级应用、游戏内画面和操作弹窗使用象牙色哑光底板、倒角木质按键与暖木桌面场景，翻页时钟以六位时分秒全屏显示，底部显示日期和星期，右上角可打开设置，配有三种暖色面板，界面说明见 [界面文档](main/ui/README.md)。

已移除原天气、万年历 MQTT 服务和黄历 HTTP 查询，包括联网启动、定时刷新及黄历弹窗。
日期和星期由系统时间在本地计算，联网校时继续使用 SNTP；桌面标注天气未启用。股票页支持在本机保存和管理自选代码，行情查询及后台刷新任务已移除。

当前默认采用触摸打断模式（`CONFIG_TOUCH_ONLY_INTERRUPTION=y`，关闭设备端/服务端 AEC）：ES8389 仅采集单声道麦克风（满档 `+36.5 dB` PGA 增益，无回放参考通道），回答期间关闭语音检测以彻底避免大音量播报/放歌自打断；若需在代码层切换为设备端 AEC，驱动仍保留经实测的 ES8389 硬件防削顶（`18.5 dB` PGA + `REG0x28=181`）、`REG0x73=0x00` 断开 ADCR 模拟麦串扰与 `FD_HIGH_PERF` 对话常开 AEC 支持。
显示采用 RGB888 整屏逻辑缓冲，PPA 将整帧旋转到 DPI 后台帧缓冲，再同步切换扫描地址。等待两次帧完成事件后复用旧缓冲；在 **ESP-IDF v6.1** 上原生支持 MIPI D-PHY `0x22=0x88`（1~1.5Gbps 模拟电路支持）与整帧 `vtotal` 欠载中断，板级初始化同时保持 DW-GDMA AXI QoS 15/15 优先级与 LDO 稳定延时（并保留 `< 6.0.0` 条件编译兼容）。触摸、配网页和时钟共用此路径。
在对话页短点表情区、聊天区或状态栏，会清除剩余播报并进入聆听；聆听和连接期间点击不重复触发。
“首页”按钮仍用于返回时钟页。待机时保留“你好小智”唤醒。

## 内部 SRAM 与 Wi-Fi 稳定性优化（v2.6.0 + IDF 6.1）

- **LVGL PSRAM TLSF 内存池**：启用 `CONFIG_LV_USE_BUILTIN_MALLOC=y` 与 `CONFIG_LV_MEM_SIZE_KILOBYTES=4096`，并在 `main/CMakeLists.txt` 为 ESP32-P4 注入 `LV_MEM_POOL_INCLUDE="lvgl_psram_pool.h"`，将 LVGL 控件、样式、字体和动态表情分配全部迁出内部 SRAM。
- **PSRAM 内部堆阈值、大栈外迁与保留值**：`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024`、`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=102400`、`CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`，并将 `opus_codec`（24KB）、`audio_afe`（8KB）与 2 个 LVGL 绘制线程（2×12KB）任务栈迁入 PSRAM；`taskLVGL`（16KB）保留在内部 SRAM 避免界面 NVS 回调触发写 Flash 断言，`audio_output` 扩至 6KB，关闭 C++ 异常/RTTI（`CONFIG_COMPILER_CXX_EXCEPTIONS=n`），同时开启开机复位原因打印与 `PANIC_REBOOT_DELAY_SECONDS=2`。内部 SRAM 稳定保持在 **130~155+ KB**，彻底消除 `H_SDIO_DRV: mempool OOM`。
- **ESP-Hosted SDIO RPC 稳定性**：USB-C 桌搭设备重写 `SetPowerSaveLevel` 固定保持 `WIFI_PS_NONE`（`PERFORMANCE`），避免空闲/对话切换反复下发 `Req_WifiSetPs`；UI 定时器内的 `wifi.GetRssi()` 由每 500ms 改为仅首次连网或空闲时每 10 秒轮询一次，消除语音会话期间的 SDIO RPC 阻塞。

已移植 XL 的闹钟和任务计划：秒级倒计时、指定时刻单次提醒、每日闹钟、列表和删除、NVS 保存、联网主动播报与离线响铃。
首页顶部有计划和闹钟两个入口；具体 MCP 契约、原版交互规则和验证入口见 [提醒文档](main/services/reminder/README.md)。
闹铃与 Wi-Fi 信号之间的提示栏显示激活码、配网和异常信息；点击查看完整详情，正常联网且无待处理提示时隐藏。

已清理未使用的大字体及其访问器，麦克风和 AFE 周期探针改为 `CONFIG_XZ_AUDIO_DIAGNOSTICS` 默认关闭。双软件绘制单元使用 FreeRTOS 后端，并修正 LVGL 与 ESP-IDF 的任务栈单位差异；锁顺序、诊断配置和验证状态见 [绘制线程适配](main/boards/sila-p4c5-6.2in/LVGL_RENDERING.md)。

## ESP32-P4X（ESP32-P4 芯片 v3.x）适配说明

本仓库各分支自 2026-09 起以 **ESP32-P4X**（ESP32-P4 芯片版本 v3.x，实测 v3.2）为目标板，
当前 `6.2in-desk-setup` 分支使用 **ESP-IDF v6.1**（v3.x 最低要求 v5.5.3 / v6.0）。v3.x 与 v1.x 固件**互不兼容**，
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

## 构建与验证

使用 **ESP-IDF v6.1**（`C:/Espressif/frameworks/esp-idf-v6.1`）与 Python 虚拟环境 `C:/Espressif/python_env/idf6.1_py3.13_env`，设置 `IDF_TOOLS_PATH=C:/Espressif` 和 `IDF_PYTHON_ENV_PATH` 后执行 `export.bat` 与 `idf.py build`。
Windows 下根目录 `CMakeLists.txt` 已自动启用 Ninja/CMake 响应文件，避免 85 个组件头文件超过 32KB 命令行限制。
编译成功以 `Project build complete` 为准。

当前应用为 `build/xiaozhi.bin`，烧录布局以本次构建生成的 `build/flasher_args.json` 为准，不能沿用旧 `p4_6_2in_xiaozhi.bin` 的地址。
ESP32-P4 的 RTC FAST heap 已禁用，保留 WakeNet 优化内核的内存兼容配置。

## 唤醒排查

2026-09-10 现场日志显示麦克风及 AFE 帧持续流动，但没有实际唤醒事件。
本轮修正了 AFE 输出探针未编入的问题，随后按使用要求切换为 `CONFIG_TOUCH_ONLY_INTERRUPTION=y`，完全关闭本板 AEC 和回放参考采集。
通用引擎仍保留其他模式的 AEC 控制策略；具体实现、统计含义及回归入口见 [音频文档](main/audio/README.md)。
实际识别以串口 `Wake word detected: 你好小智` 和后续会话状态为准，不能仅凭初始化完成判断唤醒正常。
后续 `.cache/reminder-boot-0910.log` 已在 109.750 秒捕获现场“你好小智”唤醒并进入对话。
此前动态 AEC 修正版已构建并烧录，确认待机 AEC 关闭和输入电平恢复；实际唤醒成功证据见上述后续现场日志。

触摸打断版已完成构建、会话状态回归和 COM107 应用烧录，烧录哈希校验通过。
启动日志 `.cache/touch-interrupt-boot-0910.log` 确认 ES8389 输入为单声道、AEC 参考关闭、AFE 流程无 AEC；38.37 秒和 44.905 秒记录触摸打断后转入聆听，现场已确认可正常打断并继续聆听。
