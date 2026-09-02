本目录保存设备端小图标的源素材。

- `chatgpt-app-icon-official.png`: OpenAI 官方帮助中心提供的 1024x1024 ChatGPT iOS 图标原图；固件等比例生成 48x48 资源。
- `lucide-volume-2.svg`: 声音开启图标，来源 Lucide `volume-2`。
- `lucide-volume-x.svg`: 声音关闭图标，来源 Lucide `volume-x`。
- 倍速闪电图标直接取 Lucide `zap` 的路径坐标，由 `tools/build_zap_icon.py` 栅格化为 32x32 `codex_zap_icon.c`（白色填充，固件 recolor 上色）。

ChatGPT 图标来源为 [OpenAI 官方帮助中心](https://help.openai.com/en/articles/7905742-what-does-the-official-chatgpt-ios-app-icon-look-like)，由 `tools/build_chatgpt_logo.py` 保持比例生成 `components/codex_pet/src/generated/chatgpt_logo.c`。Lucide 图标以透明 SVG 提供，官网标注为 ISC License；固件中使用 `components/codex_pet/src/generated/codex_sound_icons.c` 的 28x28 LVGL ARGB8888 本地资源。
