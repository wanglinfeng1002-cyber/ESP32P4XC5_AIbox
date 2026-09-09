#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""由 assets/ui 的 ARGB8888 raw 素材生成 LVGL9 静态图片 C 源文件。

背景：范例工程 esp32p4_6.2in_axs15260d 曾把素材降级成 LVGL8 的
TRUE_COLOR_ALPHA（RGB565 小端 + Alpha，3 字节/像素），本工程用 LVGL 9.5，
需要 ARGB8888（内存字节序 B,G,R,A，4 字节/像素）。素材已从范例仓库
e137e72^ 提交取回原始 ARGB8888 版本，这里直接按 LVGL9 描述符重新生成。

全不透明的图会自动降成 RGB888，原因见 main() 里的注释。

用法（默认按仓库内相对路径工作，无需参数）：
    python tools/gen_static_images.py
"""

from __future__ import annotations

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
UI_DIR = ROOT / "assets" / "ui"
OUT_C = ROOT / "main" / "app" / "generated_assets" / "app_static_images.c"
HEADER_H = ROOT / "main" / "app" / "app_assets.h"

# 期望的输入格式：只接受 LVGL9 原生 ARGB8888，避免误把 LVGL8 素材再打包一次
EXPECTED_CF = "LV_COLOR_FORMAT_ARGB8888"
SRC_BYTES_PER_PX = 4
BYTES_PER_LINE = 16


def read_enum_order() -> list[str]:
    """从 app_assets.h 读取 app_image_id_t 顺序，保证 switch 分支与枚举一致。"""
    text = HEADER_H.read_text(encoding="utf-8")
    start = text.index("typedef enum {")
    end = text.index("} app_image_id_t;", start)
    ids = []
    for line in text[start:end].splitlines()[1:]:
        name = line.strip().split("=")[0].strip().rstrip(",").strip()
        if not name or name == "APP_IMAGE_COUNT":
            continue
        ids.append(name)
    return ids


def to_rgb888(raw: bytes) -> bytes:
    """丢掉 alpha 字节。ARGB8888 内存序是 B,G,R,A，RGB888 是 B,G,R，前三字节直接沿用。"""
    out = bytearray(len(raw) // 4 * 3)
    out[0::3] = raw[0::4]
    out[1::3] = raw[1::4]
    out[2::3] = raw[2::4]
    return bytes(out)


def emit_array(out, symbol: str, raw: bytes) -> None:
    out.write(f"static LV_ATTRIBUTE_LARGE_CONST const uint8_t {symbol}[] = {{\n")
    for i in range(0, len(raw), BYTES_PER_LINE):
        chunk = raw[i:i + BYTES_PER_LINE]
        out.write("  " + ", ".join(f"0x{b:02x}" for b in chunk) + ",\n")
    out.write("};\n\n")


def emit_descriptor(out, symbol: str, item: dict, cf: str, px_bytes: int) -> None:
    w, h = int(item["w"]), int(item["h"])
    out.write(
        f"static const lv_image_dsc_t {symbol} = {{\n"
        f"  .header = {{\n"
        f"    .magic = LV_IMAGE_HEADER_MAGIC,\n"
        f"    .cf = {cf},\n"
        f"    .w = {w},\n"
        f"    .h = {h},\n"
        f"    .stride = {w * px_bytes},\n"
        f"  }},\n"
        f"  .data_size = sizeof({symbol}_data),\n"
        f"  .data = {symbol}_data,\n"
        f"}};\n\n"
    )


def main() -> None:
    manifest = json.loads((UI_DIR / "manifest.json").read_text(encoding="utf-8"))
    by_name = {item["name"]: item for item in manifest}

    enum_ids = read_enum_order()
    # 枚举名 APP_IMAGE_XXX 与 manifest 里的素材名 xxx 一一对应
    ordered = []
    for enum_id in enum_ids:
        name = enum_id[len("APP_IMAGE_"):].lower()
        if name not in by_name:
            raise SystemExit(f"素材缺失: {enum_id} 期望 assets/ui/{name}.raw")
        ordered.append((enum_id, name, by_name[name]))

    unused = set(by_name) - {name for _, name, _ in ordered}
    if unused:
        raise SystemExit(f"manifest 中存在未被枚举引用的素材: {sorted(unused)}")

    OUT_C.parent.mkdir(parents=True, exist_ok=True)
    total_bytes = 0
    with OUT_C.open("w", encoding="utf-8", newline="\n") as out:
        out.write(
            "// -*- coding: utf-8 -*-\n"
            "// 🖼️ 由 tools/gen_static_images.py 从 assets/ui 生成，请勿手工编辑。\n"
            "// 格式：带透明度的用 LVGL9 ARGB8888，全不透明的降成 RGB888（都是 B,G,R 内存序）。\n"
            '#include "app_static_images.h"\n'
            "\n"
            "#include <stdint.h>\n"
            "\n"
        )

        for _, name, item in ordered:
            raw = (UI_DIR / item["file"]).read_bytes()
            w, h = int(item["w"]), int(item["h"])
            if item["cf"] != EXPECTED_CF:
                raise SystemExit(f"{item['file']} 颜色格式不是 {EXPECTED_CF}: {item['cf']}")
            expected = w * h * SRC_BYTES_PER_PX
            if len(raw) != expected:
                raise SystemExit(f"{item['file']} 大小不匹配: {len(raw)}/{expected}")

            # 🚀 全不透明的图存成 RGB888：省 25% flash，更重要的是让 LVGL 走直接拷贝
            #    而不是逐像素 alpha 混合，且与面板原生 RGB888 一致、无需色彩转换。
            #    主页那张 1280x452 的全屏背景正是这种情况，它每次轮播都要整屏重绘。
            if raw[3::4].count(255) == w * h:
                data, cf, px_bytes = to_rgb888(raw), "LV_COLOR_FORMAT_RGB888", 3
            else:
                data, cf, px_bytes = raw, "LV_COLOR_FORMAT_ARGB8888", 4

            symbol = f"s_img_{name}"
            emit_array(out, f"{symbol}_data", data)
            emit_descriptor(out, symbol, item, cf, px_bytes)
            total_bytes += len(data)
            print(f"  {name:<16} {w:>5}x{h:<5} {cf[len('LV_COLOR_FORMAT_'):]:<9} "
                  f"{len(data) / 1024:>8.0f} KB")

        out.write("const lv_image_dsc_t *app_static_images_get(app_image_id_t id) {\n")
        out.write("  switch (id) {\n")
        for enum_id, name, _ in ordered:
            out.write(f"    case {enum_id}:\n      return &s_img_{name};\n")
        out.write("    default:\n      return NULL;\n  }\n}\n\n")
        out.write("size_t app_static_images_count(void) {\n  return APP_IMAGE_COUNT;\n}\n")

    print(f"已生成 {OUT_C.relative_to(ROOT)}：{len(ordered)} 张图，"
          f"{total_bytes / 1024 / 1024:.2f} MB 像素数据")


if __name__ == "__main__":
    main()
