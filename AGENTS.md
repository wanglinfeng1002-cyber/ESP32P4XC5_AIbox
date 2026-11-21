# Agent 项目规则

本文件是当前工程内 Agent 的执行准则。所有规则默认适用于本仓库，除非用户在单次任务中给出更高优先级的明确要求。

## 1. 💎 基本原则

- 全部回复、提交信息、代码注释和界面文本使用简体中文。
- 源码中的中文界面文本、注释和常量字符串必须直接写原始中文字符。
- 禁止把中文写成 `\x..`、`\u....`、`\U....`、八进制转义或字符串转义拼接。
- 修改已有文件前，先观察原文件编码和既有中文写法，优先沿用当前可正常工作的编码风格。
- 如果终端显示乱码，优先判断为终端编码或显示问题；不要直接把源码里的中文或 Emoji 改成转义字符串。
- 发现输出出现乱码迹象时，先检查编码设置，再继续执行后续步骤。

## 2. 🛡️ 编码规则

- 所有新增或修改的代码、Markdown、配置文档默认使用 UTF-8 without BOM。
- PowerShell 命令必须先设置 UTF-8 输出编码：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
```

- C 源文件中如需写入中文或 Emoji，优先确保文件保持 UTF-8；必要时在文件头部加入 `// -*- coding: utf-8 -*-`。
- `sdkconfig.defaults`、`sdkconfig.defaults.esp32p4` 等 Kconfig 默认配置文件禁止出现中文和 Emoji。

## 3. 📝 语言与日志

- `ESP_LOGx` 日志必须包含中文描述。
- 日志中的图标只能使用本文件第 4 节列出的安全 Emoji。
- 错误日志优先包含模块、动作和失败原因，便于串口输出中快速定位。
- 注释只解释必要的硬件时序、协议约束、兼容性原因和非显然逻辑；避免重复代码字面含义。

## 4. ✅ 安全 Emoji 清单

只能使用以下已验证可正常显示的 Emoji。未列入表格的 Emoji 禁止用于源码、日志、Markdown 标题和提交信息。

| 分类 | 允许使用 |
| :--- | :--- |
| 状态/核心 | ✅ ❌ ⚠️ ⏳ 💎 🛡️ |
| 硬件/电源 | 🔧 ⚡ 🔌 🚀 📡 |
| 显示/交互 | 🖥️ 🖼️ 📱 🖱️ 💡 |
| 存储/文件 | 💾 📜 📄 📑 📌 |
| 逻辑/开发 | 🔍 📝 🛠️ 🧪 ⚙️ |
| 数据/流程 | 📊 🧱 🧩 ⛓️ ⏰ |

## 5. 🛠️ 工作流程

- 开始任务前先看 `git status --short`，确认当前工作区是否已有用户改动。
- 不回退、不覆盖用户已有改动；遇到同文件改动时先理解上下文再编辑。
- 优先查看 `.agents/workflows/` 下的 `.md` 文件；如果存在匹配工作流，按工作流执行。
- 标记有 `// turbo` 的自动化步骤可直接执行，无需再次询问。
- 文件搜索优先使用 `rg` 和 `rg --files`。
- 手工修改文件优先使用补丁方式，避免用脚本粗暴重写大段未知内容。

## 6. 🧪 构建验证

- 修改 C/C++、CMake、Kconfig、组件依赖、分区或工程配置后，必须直接执行构建验证。
- 修改纯文档时，可不触发固件构建，但需要检查 Markdown 内容是否清晰、路径是否准确。
- 构建环境从 `.vscode/settings.json` 的 `idf.currentSetup` 动态读取。
- 标准构建命令：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$settings = Get-Content -Encoding UTF8 .vscode/settings.json | ConvertFrom-Json;
$idfPath = $settings.'idf.currentSetup'.TrimEnd('/','\');
cmd /c "`"$idfPath\export.bat`" && idf.py build"
```

- 构建成功以输出包含 `Project build complete` 为准。
- 如果 `export.bat` 提示找不到 Python 虚拟环境，先检查 `C:\Espressif\python_env`。当前机器已知可用环境为 `C:\Espressif\python_env\idf5.5_py3.11_env`，可在当前命令进程中临时设置：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env';
cmd /c "`"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py build"
```

## 7. ⚠️ 核心禁区

- 严禁删除 `sdkconfig`。该文件包含当前工程动态状态，只能在明确需要时由配置同步产生变更。
- 修改默认配置优先改 `sdkconfig.defaults` 或 `sdkconfig.defaults.esp32p4`，再同步验证。
- 严禁手动修改 `components/eezui`；如该组件存在，UI 变更必须通过 EEZ Studio 重新导出。
- 不使用 `git reset --hard`、`git checkout --` 等破坏性命令，除非用户明确要求。
- 不在无确认的情况下清理未跟踪文件、删除生成物或改动无关文件。

## 8. 🧱 组件与硬件规则

- `components/esp_lcd_gx610` 是 GX610 LCD 与触摸驱动组件，LCD/触摸底层改动优先收敛在该组件内。
- GX610 当前分辨率按 `140x1920`、2 Lane MIPI DSI、RGB565 链路处理。
- 默认初始化序列参考 `doc/9159_140x1920_MIPI_V0.8_5.c` 和 GX610 手册资料。
- 涉及 MIPI DSI Generic 包、ACK、Video Mode、DPI 时序等改动时，必须在注释或 README 中说明硬件依据。
- 直接依赖 ESP-IDF 私有结构或 HAL 细节时，必须标注适配的 IDF 版本风险。

## 9. 📄 文档同步

- 修改 `main`、显示、触摸、GX610 驱动或硬件配置后，同步更新相关 README。
- 根目录 `README.md` 记录项目入口、构建方式和当前硬件状态。
- `components/esp_lcd_gx610/README.md` 记录组件 API、时序来源、兼容别名和移植注意事项。
- 复杂问题解决后，主动建议沉淀为 Antigravity Knowledge Items。

## 10. 📌 Git 与部署

- 提交前必须执行 `git status --short`，确认没有遗漏关键文件。
- 提交应保持原子性，只包含当前任务相关改动。
- 本项目的固件、界面、资源或固件配置修改完成并编译通过后，默认自动烧录，无需再次确认。每次按当前连接核对目标板，写入后校验、重启并读取启动日志，完成后释放串口。目标板无法确认或未连接时，保留构建产物并报告。
- 烧录失败若疑似串口占用，可自动检查占用进程并关闭相关 monitor。
- Windows 下优先使用 `netstat -ano`、`Get-Process`、`Stop-Process` 排查串口或端口占用；类 Unix 环境可使用 `lsof`。

Elevating code with intelligence.
