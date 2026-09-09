# XL 主界面与 AI 对话移植

本轮来源为 `D:/Embedded/AC792/AC792N-XiaoZhi-XL` 的实际工作区，应用目录为
`sdk/apps/AC7923AF_XiaoZhi_AXS15260D_6_2in`。参考分支 HEAD 为 `51d0200`，
其中 `components/flip_clock/flip_clock.c` 存在来源工程已有改动；本轮按实际文件移植，未修改来源工程。

## 界面与操作

- 开机直接创建时钟月历首页，首帧完成后点亮背光，不加载开机动画。
- 首页左侧 700 像素：天气、四张 150×236 的时分翻页卡、日期与宜忌；右侧 580 像素：Wi-Fi 状态、当月月历、音量、亮度和 AI 按钮。
- 首页背景不触发对话；点击 AI 图标或说“你好小智”进入聊天。点击 Wi-Fi 区域可扫描、输入密码并连接网络，获取 IP 后保存凭据。
- 右上角联网后仅保留 Wi-Fi 信号图标，未联网时显示“点击配网”。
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
| `provision/xz_provision.c` | P4 原生配网叠加层 |
| `../main.c` | 网络/音频回调到 UI 的消息队列，以及 UI 到工作任务的操作队列 |

`clock_home` 使用 LVGL 9.5 的画布与图像 API，数字缓存约 691 KiB 放在 PSRAM。
卡片素材为 RGB565，屏幕、LVGL 显示设备、DSI 链路继续使用本工程已有 RGB888。
切主题前失效对应图像缓存，再更换像素内存；升级 LVGL 时需复核图像缓存头文件路径。
字体沿用本工程的中文字体和 `lv_font_segoeui_260`。

## 表情来源

映射来自本仓库 `xiaozhi-p4c5` 分支（本地引用 `d32596f`）的
`main/display/lvgl_display/emoji_collection.cc`，对应依赖 `78/xiaozhi-fonts ~1.6.0`。
实际像素取自本机 `E:/ESP32P4/xiaozhi-esp32-2.2.4/managed_components/78__xiaozhi-fonts`
的 1.6.0 组件，仅适配 LVGL 头文件路径，未重绘表情。64×64 以四倍缩放显示。

支持 neutral、happy、laughing、funny、sad、angry、crying、loving、embarrassed、
surprised、shocked、thinking、winking、cool、relaxed、delicious、kissy、confident、
sleepy、silly、confused。未知情绪回落 neutral；小智 `llm.emotion` 已接入显示回调。

## 范围与验证

不移植蓝牙音响播放、蓝牙扫描/配对、杰理旋钮、开机动画及品牌 GIF。
没有绑定 P4 电池数据源，不显示虚构电量。月历可显示当月并查看已有的今日黄历，
其他日期没有数据时提示暂无数据；杰理独立提醒服务及远端历史黄历查询不在本轮范围内。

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
