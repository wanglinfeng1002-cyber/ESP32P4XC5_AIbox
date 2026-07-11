# ESP32 项目 Agent 规范

本文件适用于当前 ESP-IDF 仓库及其子目录。若子目录存在更近层级的 `AGENTS.md`，以局部规则为准；用户在当前任务中的明确要求优先级最高。

## 1. 基本要求

- 回复、提交信息、代码注释、日志描述和界面文本使用简体中文；API、协议字段和第三方术语可保留原文。
- 新增或修改的文本文件默认使用 UTF-8 without BOM，并沿用原文件的换行符和既有风格。
- 中文必须直接写原始字符，不得改写为 `\x`、`\u`、`\U` 或八进制转义。
- 终端出现乱码时，先检查编码和字体，不得直接修改源码字符。
- PowerShell 命令执行前设置 UTF-8 输出编码：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
```

## 2. 开始任务

- 先执行 `git status --short --branch`，确认分支和已有改动。
- 查看仓库内是否存在适用的工作流、README、硬件说明和局部 `AGENTS.md`。
- 修改前阅读相关实现和配置，明确任务是否包含构建、烧录、提交、推送或发布。
- 不得覆盖、回退或混入用户已有改动。

## 3. 修改原则

- 修改保持最小、聚焦，不顺带重构无关代码。
- 文件搜索优先使用 `rg` 和 `rg --files`，手工编辑优先使用补丁方式。
- 沿用现有代码结构、命名、日志风格和错误处理方式。
- `ESP_LOGx` 日志使用清晰中文；错误日志应包含模块、动作、原因和必要的返回值。
- 注释只说明硬件时序、协议约束、兼容性原因和非显然逻辑。
- 使用 ESP-IDF 私有 API、HAL 细节或版本相关行为时，必须注明适配版本和升级风险。

## 4. 配置与文件安全

- 严禁删除 `sdkconfig`；仅在任务需要时通过配置工具更新它。
- 默认配置优先修改 `sdkconfig.defaults` 或目标芯片对应的 `sdkconfig.defaults.*`，并验证配置实际生效。
- Kconfig 默认配置文件不得包含中文或 Emoji。
- 未经确认，不得删除未跟踪文件、生成物或修改无关文件。
- 未经用户明确授权，不得执行 `git reset --hard`、`git checkout --` 等可能覆盖改动的命令。
- 构建、烧录、提交、推送和发布是独立操作，不得自动扩大授权范围。

## 5. 构建与验证

- 修改 C/C++、CMake、Kconfig、组件依赖、分区表或工程配置后，必须执行 `idf.py build`。
- 修改脚本时，执行对应的语法检查或最小运行验证。
- 纯文档修改可不构建固件，但必须检查内容、命令和路径。
- 构建前优先使用项目已有的 ESP-IDF 环境配置；未激活环境时，再根据本机安装路径执行 `export.bat` 或 `export.sh`。
- 构建成功以输出包含 `Project build complete` 为准。
- 验证失败时，报告首个有效错误、失败阶段和已完成的排查，不得声称验证通过。

Windows 下可按项目的 VS Code 配置启动构建环境：

```powershell
$settings = Get-Content -Encoding UTF8 .vscode/settings.json | ConvertFrom-Json;
$idfPath = $settings.'idf.currentSetup'.TrimEnd('/', '\');
cmd /c "`"$idfPath\export.bat`" && idf.py build"
```

若项目没有 `.vscode/settings.json`，应使用当前已激活的 ESP-IDF 环境或查询本机实际安装路径，不得写死版本号。

## 6. 文档与交付

- 修改硬件配置、公共 API、构建方式或用户可见行为后，同步更新相关 README。
- 文档中的命令、路径、引脚和配置必须与当前实现一致。
- 完成后执行 `git diff --check` 和 `git status --short`，确认无冲突标记、空白错误、遗漏或无关文件。
- 汇报修改内容、验证结果、剩余风险和未执行事项。

## 7. Git、烧录与发布

- 仅在用户明确要求时执行提交、推送、烧录或发布。
- 提交必须原子化，只包含当前任务相关文件；提交前检查完整差异。
- 烧录失败且疑似串口占用时，可定位并关闭相关 monitor，但不得终止无关进程。
- 推送、烧录或发布完成后，必须提供远端引用、串口日志、版本信息或其他可验证证据。
