#!/usr/bin/env python3
"""把 Codex Desktop spritesheet 转成 LVGL C 数组或设备动态素材包。

每张 sheet = 8 列 x 9 行, 原始帧 192x208, 默认下采样到 96x104.
输出:
- components/codex_pet/src/generated/codex_pet_assets_<pet>.c
- assets/codex_pets/packages/<pet>.cpet

像素格式: LV_COLOR_FORMAT_I8，每帧包含 256 色 B,G,R,A 调色板和索引数据。
帧索引 (state, frame_in_state) → 全局帧号 的映射由 codex-avatar.js 决定.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets" / "codex_pets"
# Codex Desktop 社区形象 (npx petscodex install <id>) 的安装目录:
#   ~/.codex/pets/<id>/pet.json + spritesheet.webp, 与内置 8 套同为 8x9 格 1536x1872
CODEX_HOME = Path(os.environ.get(
    "CODEX_HOME", str(Path(os.environ.get("USERPROFILE", str(Path.home()))) / ".codex")))
CODEX_PETS_DIR = CODEX_HOME / "pets"
# 上位机优先查找的用户素材包目录
USER_PACKAGE_DIR = CODEX_HOME / "avatar_assets"
OUT_DIR = ROOT / "components" / "codex_pet" / "src" / "generated"
DEFAULT_PETS = [
    "codex",
    "dewey",
    "fireball",
    "rocky",
    "seedy",
    "stacky",
    "bsod",
    "null-signal",
]

GRID_COLS = 8
GRID_ROWS = 9
SRC_FRAME_W = 192
SRC_FRAME_H = 208
PACKAGE_MAGIC = b"CPET"
PACKAGE_VERSION = 2
PACKAGE_HEADER_SIZE = 256
PACKAGE_PIXEL_I8 = 2
I8_PALETTE_COLORS = 256
I8_PALETTE_BYTES = I8_PALETTE_COLORS * 4
PACKAGE_HEADER_FORMAT = "<4sHHIIHHHHHHIIIIII64s32s108s"


@dataclass(frozen=True)
class FrameSpec:
    row: int
    col: int
    duration_ms: int


def _row(row: int, n: int, base: int, last: int) -> list[FrameSpec]:
    return [
        FrameSpec(row, c, last if c == n - 1 else base) for c in range(n)
    ]


# 来自 codex-avatar.js (v4) 的 (row, frame_count, base_ms, last_ms).
# idle 行手写了每帧的时长.
IDLE = [
    FrameSpec(0, 0, 280),
    FrameSpec(0, 1, 110),
    FrameSpec(0, 2, 110),
    FrameSpec(0, 3, 140),
    FrameSpec(0, 4, 140),
    FrameSpec(0, 5, 320),
]

ANIMATIONS: dict[str, list[FrameSpec]] = {
    "idle": IDLE,
    "running_right": _row(1, 8, 120, 220),
    "running_left": _row(2, 8, 120, 220),
    "waving": _row(3, 4, 140, 280),
    "jumping": _row(4, 5, 140, 280),
    "failed": _row(5, 8, 140, 240),
    "waiting": _row(6, 6, 150, 260),
    "running": _row(7, 6, 120, 220),
    "review": _row(8, 6, 150, 280),
}


def _used_cells(animations: dict[str, list[FrameSpec]]) -> list[tuple[int, int]]:
    seen: set[tuple[int, int]] = set()
    order: list[tuple[int, int]] = []
    for frames in animations.values():
        for f in frames:
            key = (f.row, f.col)
            if key not in seen:
                seen.add(key)
                order.append(key)
    return order


def _i8_bytes(img: Image.Image) -> bytes:
    """PIL RGBA → LVGL I8：256 色 B,G,R,A 调色板 + 8 位索引。"""
    indexed = img.quantize(
        colors=I8_PALETTE_COLORS,
        method=Image.Quantize.FASTOCTREE,
        dither=Image.Dither.NONE,
    )
    palette_rgba = bytes(indexed.getpalette("RGBA"))
    if len(palette_rgba) != I8_PALETTE_BYTES:
        raise ValueError(f"unexpected I8 palette size: {len(palette_rgba)}")

    palette_bgra = bytearray(I8_PALETTE_BYTES)
    palette_bgra[0::4] = palette_rgba[2::4]
    palette_bgra[1::4] = palette_rgba[1::4]
    palette_bgra[2::4] = palette_rgba[0::4]
    palette_bgra[3::4] = palette_rgba[3::4]
    return bytes(palette_bgra) + indexed.tobytes()


def _emit_pixel_array(name: str, data: bytes, cols_per_line: int = 16) -> str:
    lines = [f"static const uint8_t {name}[{len(data)}] = {{"]
    for i in range(0, len(data), cols_per_line):
        chunk = data[i : i + cols_per_line]
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def resolve_sheet(pet_name: str) -> Path:
    """仓库内置 assets/codex_pets/<id>.webp 优先; 没有就找 ~/.codex/pets/<id>/ 里
    pet.json 声明的 spritesheetPath (默认 spritesheet.webp)。"""
    builtin = ASSETS / f"{pet_name}.webp"
    if builtin.exists():
        return builtin
    pet_dir = CODEX_PETS_DIR / pet_name
    sheet_name = "spritesheet.webp"
    manifest = pet_dir / "pet.json"
    if manifest.exists():
        try:
            data = json.loads(manifest.read_text(encoding="utf-8"))
            sheet_name = str(data.get("spritesheetPath") or sheet_name)
        except (OSError, json.JSONDecodeError, AttributeError) as exc:
            raise ValueError(f"{manifest} 无法解析: {exc}") from exc
    sheet = pet_dir / sheet_name
    if sheet.exists():
        return sheet
    raise FileNotFoundError(
        f"找不到 {pet_name} 的 spritesheet: 既无 {builtin}, 也无 {sheet}; "
        f"社区形象可先执行 npx petscodex install {pet_name}")


def _render_frames(pet_name: str, frame_w: int, frame_h: int) -> tuple[list[tuple[int, int]], list[bytes]]:
    src = resolve_sheet(pet_name)

    sheet = Image.open(src).convert("RGBA")
    expected = (GRID_COLS * SRC_FRAME_W, GRID_ROWS * SRC_FRAME_H)
    if sheet.size != expected:
        raise ValueError(f"{src} 尺寸 {sheet.size} 不是 {expected} (8 列 x 9 行, 每帧 192x208)")
    cells = _used_cells(ANIMATIONS)
    frames: list[bytes] = []
    for row, col in cells:
        frame = sheet.crop(
            (col * SRC_FRAME_W, row * SRC_FRAME_H,
             (col + 1) * SRC_FRAME_W, (row + 1) * SRC_FRAME_H)
        ).resize((frame_w, frame_h), Image.NEAREST)
        frames.append(_i8_bytes(frame))
    return cells, frames


def convert_pet(pet_name: str, frame_w: int, frame_h: int) -> Path:
    cells, rendered_frames = _render_frames(pet_name, frame_w, frame_h)
    # 帧 → 全局索引
    cell_to_idx = {cell: i for i, cell in enumerate(cells)}

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    out_path = OUT_DIR / f"codex_pet_assets_{pet_name.replace('-', '_')}.c"

    pet_sym = pet_name.replace("-", "_")
    bytes_per_frame = I8_PALETTE_BYTES + frame_w * frame_h

    parts: list[str] = [
        "/* auto-generated by tools/build_pet_assets.py - DO NOT EDIT */",
        "",
        '#include "codex_pet_assets.h"',
        '#include "lvgl.h"',
        "",
        f"#define PET_FRAME_W {frame_w}",
        f"#define PET_FRAME_H {frame_h}",
        f"#define PET_FRAME_BYTES ({I8_PALETTE_BYTES} + {frame_w} * {frame_h})",
        "",
    ]

    # 每帧一个像素数组, 命名 pet_<pet>_frame_<idx>
    for idx, data in enumerate(rendered_frames):
        assert len(data) == bytes_per_frame
        parts.append(_emit_pixel_array(f"pet_{pet_sym}_frame_{idx}_data", data))
        parts.append("")

    # lv_image_dsc_t 数组
    parts.append(
        f"static const lv_image_dsc_t pet_{pet_sym}_frames[{len(cells)}] = {{"
    )
    for idx in range(len(cells)):
        parts.append(
            "    {"
            ".header = {.cf = LV_COLOR_FORMAT_I8, "
            f".w = PET_FRAME_W, .h = PET_FRAME_H, .stride = PET_FRAME_W"
            "}, "
            f".data_size = PET_FRAME_BYTES, "
            f".data = pet_{pet_sym}_frame_{idx}_data}},"
        )
    parts.append("};")
    parts.append("")

    # 每个动画 -> (frame_idx, duration) 列表
    for anim_name, frames in ANIMATIONS.items():
        sym = f"pet_{pet_sym}_anim_{anim_name}"
        parts.append(
            f"static const codex_pet_anim_frame_t {sym}_frames[{len(frames)}] = {{"
        )
        for f in frames:
            idx = cell_to_idx[(f.row, f.col)]
            parts.append(
                f"    {{ .frame = &pet_{pet_sym}_frames[{idx}], "
                f".duration_ms = {f.duration_ms} }},"
            )
        parts.append("};")
        parts.append("")

    # 总入口
    parts.append(
        f"const codex_pet_anim_t pet_{pet_sym}_anims[CODEX_PET_STATE_COUNT] = {{"
    )
    for anim_name in ANIMATIONS:
        sym = f"pet_{pet_sym}_anim_{anim_name}"
        parts.append(
            f"    [CODEX_PET_STATE_{anim_name.upper()}] = "
            f"{{ .frames = {sym}_frames, .count = "
            f"sizeof({sym}_frames) / sizeof({sym}_frames[0]) }},"
        )
    parts.append("};")
    parts.append("")

    out_path.write_text("\n".join(parts), encoding="utf-8", newline="\n")

    total_bytes = bytes_per_frame * len(cells)
    print(
        f"[{pet_name}] frames={len(cells)} "
        f"frame={frame_w}x{frame_h} "
        f"total={total_bytes / 1024:.1f} KiB "
        f"-> {out_path.relative_to(ROOT)}"
    )
    return out_path


def _display_path(path: Path) -> str:
    """输出目录可能在仓库外 (~/.codex/avatar_assets), 不能强行取相对路径。"""
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


def build_package(pet_name: str, frame_w: int, frame_h: int,
                  package_dir: Path) -> Path:
    """生成设备可直接播放的 CPET v2 I8 素材包。"""
    cells, rendered_frames = _render_frames(pet_name, frame_w, frame_h)
    cell_to_idx = {cell: i for i, cell in enumerate(cells)}

    states = bytearray()
    entries = bytearray()
    entry_count = 0
    for frames in ANIMATIONS.values():
        states.extend(struct.pack("<HH", entry_count, len(frames)))
        for frame in frames:
            entries.extend(struct.pack(
                "<HH", cell_to_idx[(frame.row, frame.col)], frame.duration_ms
            ))
        entry_count += len(frames)

    state_offset = PACKAGE_HEADER_SIZE
    frame_offset = state_offset + len(states)
    pixel_offset = (frame_offset + len(entries) + 15) & ~15
    padding = bytes(pixel_offset - frame_offset - len(entries))
    pixels = b"".join(rendered_frames)
    payload = bytes(states) + bytes(entries) + padding + pixels
    total_size = PACKAGE_HEADER_SIZE + len(payload)
    payload_crc = zlib.crc32(payload) & 0xFFFFFFFF
    content_sha = hashlib.sha256(payload).digest()
    avatar_bytes = pet_name.encode("ascii")
    if len(avatar_bytes) >= 64:
        raise ValueError(f"avatar id too long: {pet_name}")
    avatar_field = avatar_bytes + bytes(64 - len(avatar_bytes))

    values = (
        PACKAGE_MAGIC, PACKAGE_VERSION, PACKAGE_HEADER_SIZE,
        total_size, 0,
        frame_w, frame_h, len(cells), entry_count, len(ANIMATIONS),
        PACKAGE_PIXEL_I8,
        state_offset, frame_offset, pixel_offset, len(pixels),
        payload_crc, 0,
        avatar_field, content_sha, bytes(108),
    )
    header = struct.pack(PACKAGE_HEADER_FORMAT, *values)
    assert len(header) == PACKAGE_HEADER_SIZE
    header_crc = zlib.crc32(header) & 0xFFFFFFFF
    values = values[:16] + (header_crc,) + values[17:]
    header = struct.pack(PACKAGE_HEADER_FORMAT, *values)

    package_dir.mkdir(parents=True, exist_ok=True)
    out_path = package_dir / f"{pet_name}.cpet"
    out_path.write_bytes(header + payload)
    print(
        f"[{pet_name}] package={total_size / 1024:.1f} KiB "
        f"sha256={content_sha.hex()} -> {_display_path(out_path)}"
    )
    return out_path


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument(
        "--pets", nargs="+", default=DEFAULT_PETS,
        help="pet names without extension",
    )
    p.add_argument("--w", type=int, default=96, help="output frame width")
    p.add_argument("--h", type=int, default=104, help="output frame height")
    p.add_argument(
        "--format", choices=("c", "package", "both"), default="c",
        help="生成 C 数组、动态素材包，或两者都生成",
    )
    p.add_argument(
        "--package-dir", type=Path, default=ASSETS / "packages",
        help="动态素材包输出目录",
    )
    p.add_argument(
        "--user", action="store_true",
        help=f"社区形象模式: 输出到上位机优先查找的 {USER_PACKAGE_DIR}",
    )
    args = p.parse_args()
    if args.user:
        args.package_dir = USER_PACKAGE_DIR
        if args.format == "c":
            args.format = "package"

    for pet in args.pets:
        if args.format in {"c", "both"}:
            convert_pet(pet, args.w, args.h)
        if args.format in {"package", "both"}:
            build_package(pet, args.w, args.h, args.package_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
