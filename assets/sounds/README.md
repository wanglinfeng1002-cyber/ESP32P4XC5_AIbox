# Codex 提示音素材

当前固件内置 5 个短 Ogg/Opus 提示音，板端通过 `main/codex_sound.cpp`
解包并送到 ES8311 播放。

素材来源：本机开源工程 `E:\ESP32P4\xiaozhi-esp32-2.2.4` 的
`main/assets/common/*.ogg`，上游项目为 MIT License。

映射关系：

- `popup.ogg`: USB 连接、收到新回复、切换宠物形象
- `vibration.ogg`: 正在思考、正在运行、任务开始
- `success.ogg`: 任务完成
- `exclamation.ogg`: 错误、协议版本不匹配
- `low_battery.ogg`: 剩余额度低于 20%
