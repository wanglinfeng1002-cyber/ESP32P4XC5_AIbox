#!/usr/bin/env python3
"""从 OpenAI 官方高清图标生成 LVGL ARGB8888 ChatGPT Logo。"""

from pathlib import Path

from PIL import Image, ImageOps


ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "assets" / "icons" / "chatgpt-app-icon-official.png"
OUTPUT = ROOT / "components" / "codex_pet" / "src" / "generated" / "chatgpt_logo.c"
SOURCE_SIZE = 1024
LOGO_SIZE = 48


def format_bytes(data: bytes) -> str:
    lines = []
    for offset in range(0, len(data), 16):
        chunk = data[offset : offset + 16]
        lines.append("    " + ", ".join(f"0x{value:02X}" for value in chunk) + ",")
    return "\n".join(lines)


def main() -> None:
    with Image.open(SOURCE) as source:
        source_rgb = source.convert("RGB")
    if source_rgb.size != (SOURCE_SIZE, SOURCE_SIZE):
        raise ValueError(
            f"官方源图尺寸必须为 {SOURCE_SIZE}x{SOURCE_SIZE}，当前为 {source_rgb.size}"
        )

    alpha = ImageOps.invert(ImageOps.grayscale(source_rgb))
    bounds = alpha.getbbox()
    if bounds is None:
        raise ValueError("官方源图中未找到黑色 Logo")
    mark_alpha = alpha.crop(bounds)
    mark = Image.new("RGBA", mark_alpha.size, (0, 0, 0, 0))
    mark.putalpha(mark_alpha)
    mark.thumbnail((LOGO_SIZE, LOGO_SIZE), Image.Resampling.LANCZOS)

    logo = Image.new("RGBA", (LOGO_SIZE, LOGO_SIZE), (0, 0, 0, 0))
    logo.alpha_composite(
        mark,
        ((LOGO_SIZE - mark.width) // 2, (LOGO_SIZE - mark.height) // 2),
    )

    rgba = logo.tobytes()
    bgra = bytearray(len(rgba))
    for offset in range(0, len(rgba), 4):
        red, green, blue, alpha = rgba[offset : offset + 4]
        bgra[offset : offset + 4] = bytes((blue, green, red, alpha))

    content = f"""/* 由 OpenAI 官方 1024x1024 ChatGPT 图标自动生成，禁止手工修改。 */

#include "codex_pet_assets.h"
#include "lvgl.h"

#define CHATGPT_LOGO_W {LOGO_SIZE}
#define CHATGPT_LOGO_H {LOGO_SIZE}
#define CHATGPT_LOGO_BYTES ({LOGO_SIZE} * {LOGO_SIZE} * 4)

static const uint8_t chatgpt_logo_48_data[CHATGPT_LOGO_BYTES] = {{
{format_bytes(bgra)}
}};

const lv_image_dsc_t chatgpt_logo_48 = {{
    .header = {{
        .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = CHATGPT_LOGO_W,
        .h = CHATGPT_LOGO_H,
        .stride = CHATGPT_LOGO_W * 4,
    }},
    .data_size = CHATGPT_LOGO_BYTES,
    .data = chatgpt_logo_48_data,
}};
"""
    OUTPUT.write_text(content, encoding="utf-8", newline="\n")
    print(f"已生成 {OUTPUT.relative_to(ROOT)} ({LOGO_SIZE}x{LOGO_SIZE})")


if __name__ == "__main__":
    main()
