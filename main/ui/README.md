# XL 主界面与 AI 对话移植

界面源码本身来自 `D:/Embedded/AC792/AC792N-XiaoZhi-XL`（应用目录
`sdk/apps/AC7923AF_XiaoZhi_AXS15260D_6_2in`，参考分支 HEAD `51d0200`）。

⚠️ 2026-09-10 起，本工程的框架已整体换成 xiaozhi-esp32（`xiaozhi-p4c5` 分支那套
`Application` / `Board` / `Display`），原来的 `main.c` + `app_page_registry` +
`xiaozhi_chat_component` 全部废弃。这套界面现在由
`main/boards/sila-p4c5-6.2in/axs15260_display.cc` 驱动：

| 原来（自研框架） | 现在（xiaozhi 框架） |
| --- | --- |
| `main.c` 的 ui_queue / command_queue | `Axs15260Display` 重写 `SetStatus`/`SetChatMessage`/`SetEmotion` + `Application::Schedule` |
| `xiaozhi_chat_component_*` | `Application::GetInstance()` |
| `wifi_scanner` / `wifi_config_store` | 配网 AP 自己的 `/scan`、`/submit`、`/exit`（见下） |
| `sntp_helper` | xiaozhi 自带校时 |
| `board_display_backlight_set` | `Board::GetBacklight()->SetBrightness()` |
| `services/weather` | 原样保留，由界面定时器在联网后启动 |

### 触摸屏配网（`ui/provision/` + `boards/sila-p4c5-6.2in/xl_provision_backend.cc`）

未配网时**自动弹出**屏上配网页：左边是附近网络列表，右边是密码输入框和虚拟键盘，
选网络、打密码、点连接即可，不需要手机连热点。首页新增提示栏显示当前配网或激活要求。

后端没有自己去调 `esp_wifi` 扫描，而是走配网 AP 自己的 HTTP 接口（回环到
`192.168.4.1`，不出设备）：

- `GET /scan` 取它缓存的 AP 列表
- `POST /submit` 用它自己的连接+重试+保存逻辑校验密码（和手机网页配网完全一致）
- `POST /exit` 退出配网模式，之后由 `WifiBoard::TryWifiConnect()` 正式连接

原因：未配网时框架一定在配网 AP 模式，AP 每 10 秒自己扫一次；而 esp_wifi 的扫描结果
是「读一次就清空」，谁的 `WIFI_EVENT_SCAN_DONE` 先跑谁拿到，我们再起一次扫描会和它抢，
两边都可能拿到空表。`WifiConfigurationAp` 实例又被 `WifiManager` 私有持有，拿不到。
走它的 HTTP 接口既没有竞争，也不用改 `managed_components/`（该目录在 .gitignore 里，
改了会被依赖更新冲掉）。

⚠️ 开机约 6 秒进配网模式时 AP 的首次扫描还没回来，第一次取到的一定是空表，
所以 `DoScan()` 会按 2.5 秒间隔重试最多 6 轮，实测约第 9 秒拿到列表。

## 界面与操作

- 闹铃与 Wi-Fi 信号之间新增 440×60 的两行提示栏：持久显示六位激活码和激活地址，支持配网、未联网、升级、异常及限时通知；正常联网且无提示时隐藏。
- 点击提示栏显示完整详情，状态改变后自动收起详情。激活信息不会被普通通知、TTS 空分句或重复版本查询覆盖；激活完成进入正常状态后清除。
- 待激活或升级期间点击 Wi-Fi 会展示提示详情，不再调用当前状态不允许的切换配网操作，也不再打开必然扫描失败的网络列表。
- `home_notice.h` 负责提示优先级；通知仍通过显示消息队列交给 LVGL 任务，遵守双绘制单元的锁顺序。`tools/tests/home_notice_test.py` 验证状态逻辑，`tools/tests/reminder_ui_host_test.py --draw-units 2` 验证真实界面布局和详情交互。
- 提示栏版已完成编译和上述测试，并烧录到 COM86，通过哈希校验；`.cache/home-notice-boot.log` 确认双绘制单元、唤醒对话、提醒与配网扫描正常运行。此板在本次启动时已具备服务配置，未重新要求六位激活码；激活码布局和保持逻辑由主机回归验证，未清除设备绑定来强制复现。
- 开机版本检查阶段显示实际状态文本，只有收到六位激活码时才显示“激活码”。本次约 150 秒串口采集覆盖提醒播放和配网后重新联网，未见崩溃或死锁；不等同于长期稳定性验证。
- 最终文案版本为 `build/xiaozhi.bin`（6,066,480 字节，SHA256 `1cbf1f42eea2f202050cc672cf3c3b67c315b45fb62860d02e9b404ec7445c00`），应用烧录日志为 `.cache/home-notice-final-flash.log`，最终启动日志为 `.cache/home-notice-final-boot.log`。

- 开机直接创建时钟月历首页，首帧完成后点亮背光，不加载开机动画。
- 首页左侧 700 像素：天气、四张 150×236 的时分翻页卡、日期与宜忌；右侧 580 像素：Wi-Fi 状态、当月月历、音量、亮度和 AI 按钮。
- 首页背景不触发对话；点击 AI 图标或说“你好小智”进入聊天。点击 Wi-Fi 区域可扫描、输入密码并连接网络，获取 IP 后保存凭据。
- 右上角只保留 Wi-Fi 信号图标；未联网时不写「点击配网」，而是直接弹出配网页。
- 亮度菜单包含暖琥珀、浅灰、午夜蓝三个主题；音量控制本机 ES8389。音量、亮度与主题在停止操作 1.5 秒后写入 NVS。
- 对话页状态栏高 56，表情区宽 460，聊天区宽 820。用户气泡右对齐，小智左对齐，系统提示居中。
- 同一轮 TTS 的分句合并为一条回复，TTS 结束或新用户消息结束合并；单泡合并上限 4096 字节，超过后另起一泡。历史最多 40 条。
- 聆听/回答状态自动退出首页；活动对话不会因 20 秒没有触摸而返回时钟。服务端结束会话后回首页并重新开启唤醒检测；聊天页的“首页”按钮停止当前录音/播放并请求打断。
- 无有效系统时间时显示 `00:00` 和“等待联网校时”；联网后启用 SNTP。天气与万年历使用当前 P4 工程已有服务，网络数据不可用时保留占位，不生成虚构数据。

## 文件归属

| 文件 | 内容 |
| --- | --- |
| `clock_home/flip_clock.c` | 从 XL 提取的数字预渲染、翻片动画、月历、布局、配色及 P4 控制适配 |
| `clock_home/flip_clock_home_icons.inc` | XL 原有首页图标像素 |
| `clock_home/flip_clock_weather_icons.c` | XL 原有天气图标像素 |
| `shell/xz_shell.c` | 三区对话页、表情切换、分句合并与首页切换 |
| `emoji/` | 历史分支的 21 种 Twemoji64 表情 |
| `../boards/sila-p4c5-6.2in/axs15260_display.cc` | 面板/LVGL 初始化，以及本界面与 xiaozhi 框架之间的全部适配 |

`clock_home` 使用 LVGL 9.5 的画布与图像 API，数字缓存约 691 KiB 放在 PSRAM。
卡片素材为 RGB565，屏幕、LVGL 显示设备、DSI 链路继续使用本工程已有 RGB888。
切主题前失效对应图像缓存，再更换像素内存；升级 LVGL 时需复核图像缓存头文件路径。
字体沿用本工程的中文字体和 `lv_font_segoeui_260`。

## 表情素材

字体构建改为明确列出正在使用的 DingTalk25、Segoe UI260 和静态图标源文件。已移除未使用的 DingTalk40、Bebas320、Alimama20 字体源，以及标题 40px、大数字 40px、Bebas320 的访问器、旧接口和游戏字体预热调用链；Montserrat40 同时停用。移除项原先已被链接器裁剪，此次主要消除误引用和无效编译，不代表固件缩小约 810 KiB。

双绘制单元的配置、锁顺序与验证方法见 [LVGL 适配说明](../boards/sila-p4c5-6.2in/LVGL_RENDERING.md)。

首选 **21 个 240×240 的 3D 动态表情**（`main/assets/emoji3d_240/*.gif`，
来自 microsoft/fluentui-emoji-animated，MIT），随 assets 分区烧录，
由 `Assets`（main/assets.cc）解析 index.json 后挂到主题的表情集上，
`Axs15260Display::ApplyEmotion()` 用 `LvglGif` 播放，每解一帧推给表情控件。

⚠️ 这套素材 7.0MB，双 OTA 槽腾不出空间，所以 `partitions/v2/16m_xl.csv`
**砍掉了备用 OTA 槽**（经用户确认：以后只走 USB 烧录）：
单 app 槽 6MB + assets 9.875MB，实测 assets 镜像 10,167,624 字节，余约 183KB。
换素材前先算这笔账，超了 `idf.py build` 不会报错，只有烧录时才发现装不下。

⚠️ GIF 解码缓冲约 288KB（`5 × 240 × 240` + LZW 缓存），靠
`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096` 落到 PSRAM；这项若被改小到大于
288KB，缓冲会挤进只剩 70KB 的内部 RAM 直接失败。

固件里仍保留下面那 21 个静态 Twemoji（约 258KB）作为兜底：assets 还没装载完
（开机前 8 秒）、或者遇到素材里没有的情绪名（如 xiaozhi 激活时用的
`microchip_ai`），就退回静态图。

## 静态兜底表情来源

映射来自本仓库 `xiaozhi-p4c5` 分支（本地引用 `d32596f`）的
`main/display/lvgl_display/emoji_collection.cc`，对应依赖 `78/xiaozhi-fonts ~1.6.0`。
实际像素取自本机 `E:/ESP32P4/xiaozhi-esp32-2.2.4/managed_components/78__xiaozhi-fonts`
的 1.6.0 组件，仅适配 LVGL 头文件路径，未重绘表情。64×64 以四倍缩放显示。

支持 neutral、happy、laughing、funny、sad、angry、crying、loving、embarrassed、
surprised、shocked、thinking、winking、cool、relaxed、delicious、kissy、confident、
sleepy、silly、confused。未知情绪回落 neutral；小智 `llm.emotion` 已接入显示回调。

## 范围与验证

2026-09-10 改为触摸打断：回答时短点对话页表情区、聊天区或状态栏，停止剩余播报并进入聆听。
滑动聊天记录和长按不触发打断；聆听或连接期间忽略点击。“首页”按钮保留原有返回时钟页行为。
设备端及服务端 AEC 关闭，回答期间停用录音上传和唤醒词检测，待机仍可说“你好小智”。

不移植蓝牙音响播放、蓝牙扫描/配对、杰理旋钮、开机动画及品牌 GIF。
没有绑定 P4 电池数据源，不显示虚构电量。月历可显示当月并查看已有的今日黄历，
其他日期没有数据时提示暂无数据。闹钟与任务计划已于 2026-09-10 补齐，详见 [提醒文档](../services/reminder/README.md)。

唤醒模型沿用默认 `CONFIG_SR_WN_WN9_NIHAOXIAOZHI_TTS=y`，不是客户自定义唤醒词。
本轮完成 ESP-IDF 构建及实际 LVGL 9.5 源码的宿主离屏回归。
2026-09-09 按用户要求通过 COM107 烧录 ESP32-P4 v1.3，六个分区均通过哈希校验，未提交或推送。
复位后的串口日志确认：约 2.43 秒创建 XL 首页，2.56 秒开启背光，16.72 秒获得 IP，
17.04 秒完成 SNTP 校时，18.67 秒连接小智 MQTT，18.74 秒启用 `wn9_nihaoxiaozhi_tts` 监听。
天气与万年历已收到有效数据；实际语音触发、TTS 听感及屏幕观感仍需现场确认。
现场反馈的无法唤醒问题已定位：16 kHz 输入无需重采样器，但原读取函数把空重采样器判为失败，在读取麦克风前直接返回，唤醒与对话录音都受影响。
已参照 `xiaozhi-p4c5` 的 `AudioService::ReadAudioData` 增加同采样率 PCM 直通；`tools/tests/xiaozhi_audio_input_test.py` 验证 16 kHz 直通、48 kHz 转换、通道选择与失败处理。
日志中的“监听已启动”仅表示任务初始化完成；实际采样需检查输入能量日志，识别成功需看到“唤醒词触发”。
修复版已构建并烧录校验通过；`.cache/xl-wake-boot.log` 在 18.27 秒记录音频输入开启，之后每约 3.2 秒记录 100 帧麦克风采样统计，确认 PCM 已持续送入 AFE。实际口令识别仍以现场触发记录为准。
本机验证日志为 `.cache/xl-ui-flash.log` 与 `.cache/xl-ui-boot.log`，不纳入提交。

离屏测试入口：`tools/tests/xl_ui_host_test.py`（从仓库根目录运行）。
使用项目缓存中的 Zig 0.13.0 和本机 CMake/Ninja，所有构建输出在 `.cache/xl-ui-preview`，
不依赖显示器或 SDL，不接触串口。验证首页触摸边界、语音状态映射、气泡角色与合并、
长对话不被待机打断、40 条历史限制、主题重绘、键盘边界和反复进出首页。
