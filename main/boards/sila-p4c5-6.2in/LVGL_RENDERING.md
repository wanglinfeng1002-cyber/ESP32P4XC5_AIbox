# LVGL 绘制线程适配

当前适配基于 LVGL 9.5.0、esp_lvgl_port 及 ESP-IDF 5.5.4，仅作用于 Sila 6.2 寸板。保留现有 RGB888、PSRAM 双缓冲和 PPA 旋转。

## 任务与锁

两个软件绘制线程需要 `CONFIG_LV_OS_FREERTOS=y`、`CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT=2`。绘制线程配置栈大小为 8192 字节，默认优先级为 3；不强制绑定 CPU，以便 FreeRTOS 调度器分配空闲核心。

LVGL 9.5.0 的 `lv_thread_init()` 将字节数除以 `sizeof(StackType_t)` 后交给 `xTaskCreate()`，但 ESP-IDF 的该参数直接使用字节。这会令 8192 字节配置只分配 2048 字节，导致复杂渲染栈溢出风险。

`lvgl_freertos_compat.cmake` 在构建目录生成适配副本，恢复字节参数并替换 LVGL 目标的这一个源文件，不修改 `managed_components`。上游转换表达式变化后构建会停止，升级 LVGL 或 IDF 时必须重新审查此适配。

界面操作统一通过 `lvgl_port_lock()`；消息队列和 LVGL 定时器处理来自业务任务的更新。port 任务先获取 port 锁，`lv_timer_handler()` 再获取 LVGL 内部锁；UI 回调可递归获取 port 锁。业务代码禁止先获取 `lv_lock()` 再等待 port 锁，也不得从软件绘制线程访问会阻塞的业务服务。目前此板业务代码没有这样的反向锁路径。

## 验证方式

`CONFIG_XZ_DISPLAY_DIAGNOSTICS` 默认关闭，开启后每五秒报告实际渲染次数、平均与最大耗时、内部堆和 LVGL 任务栈余量。渲染耗时包含当前分块绘制及刷新调用的等待，并非面板实际帧率；比较时应保持界面、网络和音频负载一致。

单线程与双线程固件需分别验证首页翻页、月历与黄历弹窗、提醒列表、对话 GIF、播报中触摸打断。检查无死锁、看门狗复位、栈溢出、花屏或音频中断，再据同场景耗时决定是否保留双线程。

本次不调整 assets 素材、资源打包策略或分区布局。

## 2026-09-10 软件验证

- 单绘制单元基线和双绘制单元诊断版本均已编译通过，分别保存在 `.cache/lvgl-single/`、`.cache/lvgl-dual/`，包含固件、ELF、map 和对应 sdkconfig，供接板后对照。
- `tools/tests/lvgl_freertos_stack_test.py` 提取实际构建副本的任务创建函数，验证 4/8/16/32 KiB 均按字节传递，以及任务创建失败返回值。
- `tools/tests/afe_playback_policy_test.py`、`tools/tests/touch_interrupt_test.py` 通过，覆盖音频控制与触摸打断。
- `tools/tests/reminder_ui_host_test.py` 和 `--draw-units 2` 均通过。后者使用 Windows OS 后端运行真实 LVGL 双绘制线程；首页、提醒列表、提醒弹窗的 RGB 输出与单线程逐字节相同。该结果验证桌面渲染一致性，不能代替 ESP32-P4 FreeRTOS、PPA、音频并发实测。
- 正常配置关闭 `CONFIG_XZ_AUDIO_DIAGNOSTICS` 和 `CONFIG_XZ_DISPLAY_DIAGNOSTICS`，保留唤醒事件、错误、提醒音频统计及启动时绘制配置日志。

后续已接入当前工程配置的 COM86（ESP32-P4 v1.0），包含首页提示栏的正式双线程固件已烧录并通过哈希校验。`.cache/home-notice-boot.log` 在 1.251 秒确认 `操作系统=2 软件绘制单元=2`；20.654 秒捕获“你好小智”唤醒，随后完成对话、10 秒提醒与 Wi-Fi 配网扫描。正常固件无周期音频探针输出。该轮属于启动与功能并发初验，尚未取得同场景单/双线程帧耗时比较，不能声称已测得提速或长期稳定性。
