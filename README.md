# ESP32-P4/C5 AIbox

当前分支 `6.2in-desk-setup` 使用小智 2.4.2，目标板为 `sila-p4c5-6.2in`：
ESP32-P4、ESP32-C5 ESP-Hosted Wi-Fi、AXS15260D 6.2 寸屏及 ES8389 音频。
入口为 `main/main.cc` 和 `main/application.cc`，板级实现在 `main/boards/sila-p4c5-6.2in/`。

默认唤醒词为“你好小智”。主界面保留 XL 时钟、月历及对话布局，界面说明见 [界面文档](main/ui/README.md)。

当前使用触摸打断：设备端和服务端 AEC 均关闭，回答期间停止录音上传和唤醒词检测。
在对话页短点表情区、聊天区或状态栏，会清除剩余播报并进入聆听；聆听和连接期间点击不重复触发。
“首页”按钮仍用于返回时钟页。待机时保留“你好小智”唤醒。

已移植 XL 的闹钟和任务计划：秒级倒计时、指定时刻单次提醒、每日闹钟、列表和删除、NVS 保存、联网主动播报与离线响铃。
首页顶部有计划和闹钟两个入口；具体 MCP 契约、原版交互规则和验证入口见 [提醒文档](main/services/reminder/README.md)。
闹铃与 Wi-Fi 信号之间的提示栏显示激活码、配网和异常信息；点击查看完整详情，正常联网且无待处理提示时隐藏。

已清理未使用的大字体及其访问器，麦克风和 AFE 周期探针改为 `CONFIG_XZ_AUDIO_DIAGNOSTICS` 默认关闭。双软件绘制单元使用 FreeRTOS 后端，并修正 LVGL 与 ESP-IDF 的任务栈单位差异；锁顺序、诊断配置和验证状态见 [绘制线程适配](main/boards/sila-p4c5-6.2in/LVGL_RENDERING.md)。

## 构建与验证

从 `.vscode/settings.json` 的 `idf.currentSetup` 读取 ESP-IDF 路径，执行该路径的 `export.bat` 后运行 `idf.py build`。
本机使用 `C:/Espressif/python_env/idf5.5_py3.11_env`；必要时设置 `IDF_TOOLS_PATH=C:/Espressif` 和 `IDF_PYTHON_ENV_PATH`。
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
