# 设备端故障回归

在仓库根目录运行 `.host_venv/Scripts/python.exe tools/firmware_host/run_tests.py`。

脚本直接编译 `components/codex_pet/src/codex_pet_storage.c`，并提取当前 `main/codex_link.c` 的接收解析和会话复位函数；模拟 Flash 大小与当前 `pet_assets` 分区一致。原子变量桩只用于顺序故障注入，不证明真实多核时序。

覆盖：

- A/B 有效槽准备、擦除目标槽后中止，确认旧活动槽仍有效且备用槽不会假报可用。
- 二进制传输中断后会话清理，旧丢弃计数清零，恢复 JSON 命令解析。
- CRC 正确但帧表无效的包被拒绝。
- 合法包逐字节接收、提交及读回检查。
- CRC-32 黄金向量 `123456789` 及分块结果。
- 激活时发现备用槽 Flash 载荷损坏并使缓存失效。
- CDC 仅写入消息前两个字节时注入八条消息填满队列，恢复后验证旧消息尾部与八条新消息全部保持顺序。
- 上位机真实增量读取函数接收分段 hello。

输出位于 `build/pet_firmware_tests/results.json`。C 探针返回零表示对应场景通过。ROM CRC 桩使用标准逐位算法，实际 ROM 行为还需要通过真实素材上传和启动读回验证。

当前工具链路径在脚本末尾配置：NDK `24.0.8215888` 的 Clang 与 Espressif `esp-19.1.2_20250312` 的 LLD。跨机器运行时按本机路径调整。生成的头文件、对象文件和 DLL 全部写入已忽略的 `build/`。
