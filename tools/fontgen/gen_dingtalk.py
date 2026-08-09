#!/usr/bin/env python3
"""调 lv_font_conv 生成钉钉锦布体的 LVGL 9 字体文件.

用法:
    python tools/fontgen/gen_dingtalk.py
读取项目根目录的 `常用字体库.txt` 作为字符集.
"""

from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TTF = ROOT / "tools" / "fontgen" / "DingTalk JinBuTi.ttf"
CHARSET = ROOT / "常用字体库.txt"
OUT_DIR = ROOT / "components" / "codex_pet" / "src" / "fonts"


def load_charset() -> tuple[str, str]:
    """返回 (range_str, symbols_str)."""
    text = CHARSET.read_text(encoding="utf-8-sig")
    # 文件形如:  0x20-0x7F --symbols  <符号...>
    marker = "--symbols"
    idx = text.find(marker)
    if idx < 0:
        raise SystemExit("`--symbols` not found in 常用字体库.txt")
    range_part = text[:idx].strip()
    symbols_part = text[idx + len(marker):].strip()
    # 去掉换行等空白(只保留字符)
    symbols_clean = "".join(symbols_part.split())
    return range_part, symbols_clean


def run_conv(size: int, var_name: str, out_file: Path,
             range_str: str, symbols: str) -> None:
    out_file.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "npx", "--yes", "lv_font_conv",
        "--font", str(TTF),
        "--size", str(size),
        "--bpp", "4",
        "--no-compress",                  # plain bitmap → LVGL 9 直接用
        "--format", "lvgl",
        "--lv-font-name", var_name,
        "--lv-include", "lvgl.h",
        "-r", range_str,
        "--symbols", symbols,
        "-o", str(out_file),
    ]
    print(f"[{size}px] generating {out_file.name}... (charset {len(symbols)} chars)")
    # Windows: npx 是 .ps1, 用 shell=True
    use_shell = sys.platform == "win32"
    result = subprocess.run(cmd, shell=use_shell, capture_output=True, text=True)
    if result.returncode != 0:
        print(result.stdout)
        print(result.stderr, file=sys.stderr)
        raise SystemExit(f"lv_font_conv failed (exit {result.returncode})")
    print(f"[{size}px] done -> {out_file.relative_to(ROOT)} "
          f"({out_file.stat().st_size:,} bytes)")


def main() -> int:
    if not TTF.exists():
        raise SystemExit(f"TTF not found: {TTF}")
    if not shutil.which("npx") and not shutil.which("npx.cmd"):
        raise SystemExit("npx not on PATH (need Node.js)")
    range_str, symbols = load_charset()
    print(f"charset: range={range_str!r}, symbols={len(symbols)} chars")

    # 20px: 全字符集 (中文正文)
    run_conv(20, "font_dingtalk_20", OUT_DIR / "font_dingtalk_20.c",
             range_str, symbols)
    # 40px: 仅 ASCII (用于品牌 / 数字大字), 节省 flash
    run_conv(40, "font_dingtalk_40", OUT_DIR / "font_dingtalk_40.c",
             "0x20-0x7F", ",")
    print("OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
