本目录保存设备端小图标的源素材。

- `chatgpt-app-icon-official.png`: OpenAI 官方帮助中心提供的 1024x1024 ChatGPT iOS 图标原图；固件等比例生成 30 像素高资源，与 `Codex` 首字母的实际字形高度一致。
- `lucide-volume-2.svg`: 声音开启图标，来源 Lucide `volume-2`。
- `lucide-volume-x.svg`: 声音关闭图标，来源 Lucide `volume-x`。

ChatGPT 图标来源为 [OpenAI 官方帮助中心](https://help.openai.com/en/articles/7905742-what-does-the-official-chatgpt-ios-app-icon-look-like)，由 `tools/build_chatgpt_logo.py` 保持比例生成 `components/codex_pet/src/generated/chatgpt_logo.c`。Lucide 图标以透明 SVG 提供，官网标注为 ISC License；固件中使用 `components/codex_pet/src/generated/codex_sound_icons.c` 的 28x28 LVGL ARGB8888 本地资源。
