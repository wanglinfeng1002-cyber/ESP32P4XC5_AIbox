#!/usr/bin/env python3
"""把项目品牌图标转换为 LVGL ARGB8888 内嵌资源。"""

from pathlib import Path

from PIL import Image


ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "assets" / "sila.ico"
OUTPUT = ROOT / "components" / "codex_pet" / "src" / "generated" / "sila_brand_logo.c"
LOGO_SIZE = 40


def format_bytes(data: bytes) -> str:
    lines = []
    for offset in range(0, len(data), 16):
        chunk = data[offset : offset + 16]
        lines.append("    " + ", ".join(f"0x{value:02X}" for value in chunk) + ",")
    return "\n".join(lines)


def main() -> None:
    with Image.open(SOURCE) as source:
        logo = source.convert("RGBA").resize(
            (LOGO_SIZE, LOGO_SIZE), Image.Resampling.LANCZOS
        )

    rgba = logo.tobytes()
    bgra = bytearray(len(rgba))
    for offset in range(0, len(rgba), 4):
        red, green, blue, alpha = rgba[offset : offset + 4]
        bgra[offset : offset + 4] = bytes((blue, green, red, alpha))

    content = f"""/* 由 assets/sila.ico 自动生成，禁止手工修改。 */

#include "codex_pet_assets.h"
#include "lvgl.h"

#define SILA_BRAND_LOGO_W {LOGO_SIZE}
#define SILA_BRAND_LOGO_H {LOGO_SIZE}
#define SILA_BRAND_LOGO_BYTES ({LOGO_SIZE} * {LOGO_SIZE} * 4)

static const uint8_t sila_brand_logo_40_data[SILA_BRAND_LOGO_BYTES] = {{
{format_bytes(bgra)}
}};

const lv_image_dsc_t sila_brand_logo_40 = {{
    .header = {{
        .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = SILA_BRAND_LOGO_W,
        .h = SILA_BRAND_LOGO_H,
        .stride = SILA_BRAND_LOGO_W * 4,
    }},
    .data_size = SILA_BRAND_LOGO_BYTES,
    .data = sila_brand_logo_40_data,
}};
"""
    OUTPUT.write_text(content, encoding="utf-8", newline="\n")
    print(f"已生成 {OUTPUT.relative_to(ROOT)} ({LOGO_SIZE}x{LOGO_SIZE})")


if __name__ == "__main__":
    main()
