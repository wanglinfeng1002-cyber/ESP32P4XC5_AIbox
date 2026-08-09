# 项目文件整理说明

本文件记录当前工程的文件用途、清理依据和后续维护边界，避免后续把生成物、临时文件和真实源码混在一起。

## 当前结论

- 固件源码集中在 `main/`、`components/esp_lcd_axs15260/` 和 `components/codex_pet/`。
- 上位机源码集中在 `tools/codex_tail.py`、`tools/codex_host_ui.py` 和对应安装脚本。
- 宠物图片源素材集中在 `assets/codex_pets/`，由 `tools/build_pet_assets.py` 生成固件内嵌 C 资源。
- 字体源文件集中在 `tools/fontgen/DingTalk JinBuTi.ttf`，字符集来自根目录 `常用字体库.txt`。
- `build/`、`managed_components/`、`.host_venv/`、`__pycache__/`、`*.pyc` 都属于本地生成物或依赖目录，不进入版本库。

## 本次清理

已清理以下无用文件:

| 路径 | 处理原因 |
|------|----------|
| `DingTalk JinBuTi.ttf` | 根目录重复字体，内容与 `tools/fontgen/DingTalk JinBuTi.ttf` 完全一致，脚本实际读取后者 |
| `avatar-mascot-button-BKPQHpoo.js` | 根目录重复打包文件，内容与 `assets/codex_pets/avatar-mascot-button.js` 完全一致 |
| `tools/__pycache__/` | Python 运行缓存 |
| `tools/lvgl_native_preview/build/` | 本地 CMake 预览构建缓存 |

## 保留文件说明

以下文件体积较大，但当前是必要文件:

- `components/codex_pet/src/generated/codex_pet_assets_*.c`: 固件编译直接链接的宠物帧资源。
- `components/codex_pet/src/generated/chatgpt_logo.c`: 固件左上角 ChatGPT 结形标识资源，由 `tools/build_chatgpt_logo.py` 从 OpenAI 官方高清图标生成。
- `components/codex_pet/src/fonts/font_dingtalk_20.c` 和 `font_dingtalk_40.c`: 固件 UI 中文字体资源。
- `assets/codex_pets/*.webp` 和 `assets/codex_pets/png/*.png`: 宠物素材源文件，用于重新生成 C 资源。
- `tools/fontgen/DingTalk JinBuTi.ttf` 和 `常用字体库.txt`: 字体生成输入文件。

## 维护约定

- 重新生成宠物资源时运行 `python tools/build_pet_assets.py`。
- 重新生成字体时运行 `python tools/fontgen/gen_dingtalk.py`。
- 修改固件 C/C++、CMake、Kconfig、分区或配置后，必须执行 `idf.py build`，成功后按当前板卡端口烧录对应分区。
- 修改上位机 Python 后，至少执行 `python -m py_compile tools/codex_tail.py tools/codex_host_ui.py` 和 `python tools/smoke_test.py --help`。
- 新增临时导出文件时优先放到 `releases/` 或本地忽略目录，确认要长期维护后再纳入源码树。

## 版本库边界

应该提交:

- 固件源码、组件源码、上位机源码、安装脚本、说明文档。
- 生成固件必需的 C 资源文件和对应源素材。
- 当前项目需要复现构建的默认配置和分区表。

不应该提交:

- `build/`、`managed_components/`、`.host_venv/`。
- `__pycache__/`、`*.pyc`、本地 CMake 预览 build 缓存。
- 根目录散落的重复网页打包片段和重复字体副本。
