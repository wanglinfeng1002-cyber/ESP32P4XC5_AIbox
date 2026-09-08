#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
🔥 合并 ESP-IDF 编译产物为单一烧录固件

自动读取 build/flasher_args.json，识别所有分区及其 offset，
把全部 bin 写到同一个 image 中，未填充区域保持 0xFF，
生成 merged-firmware.bin，可用 esptool 一条命令烧录到 0x0，
也可直接上传到云 OTA 后台作为整机镜像分发。

用法：
    python components/cloud_ota/merge_firmware.py
    python components/cloud_ota/merge_firmware.py --build-dir build --output out.bin
    python components/cloud_ota/merge_firmware.py --fill-size    # 📏 按 flash_size 填满整片
"""
# 🐍 让 PEP 604 联合类型（dict | None 等）在 Python 3.7~3.9 也能解析
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

# 🪟 Windows 控制台默认 GBK 编不了 emoji，强制 UTF-8
if sys.stdout.encoding and sys.stdout.encoding.lower() != "utf-8":
    try:
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
    except Exception:
        pass


# 📦 Flash 尺寸字符串 → 字节
FLASH_SIZE_MAP = {
    "1MB": 1 * 1024 * 1024,
    "2MB": 2 * 1024 * 1024,
    "4MB": 4 * 1024 * 1024,
    "8MB": 8 * 1024 * 1024,
    "16MB": 16 * 1024 * 1024,
    "32MB": 32 * 1024 * 1024,
    "64MB": 64 * 1024 * 1024,
    "128MB": 128 * 1024 * 1024,
}


def parse_offset(s):
    """🔢 支持 '0x1000' / '4096' / int"""
    if isinstance(s, int):
        return s
    s = str(s).strip()
    return int(s, 16) if s.lower().startswith("0x") else int(s, 0)


def resolve_bin_path(build_dir: Path, rel: str) -> Path:
    """📂 flasher_args.json 中的路径以 build/ 为基准，可能带 ../ 指向项目外组件"""
    return (build_dir / rel).resolve()


def load_flasher_args(build_dir: Path):
    fa = build_dir / "flasher_args.json"
    if not fa.is_file():
        print(f"❌ 未找到 {fa}，请先执行 idf.py build", file=sys.stderr)
        sys.exit(1)
    with fa.open("r", encoding="utf-8") as f:
        return json.load(f)


def collect_segments(build_dir: Path, data: dict):
    """🗂️ 从 flash_files 收集 (offset, path, size) 并按 offset 排序"""
    segments = []
    for off_s, rel in data.get("flash_files", {}).items():
        offset = parse_offset(off_s)
        path = resolve_bin_path(build_dir, rel)
        if not path.is_file():
            print(f"❌ 缺少文件: {path}", file=sys.stderr)
            sys.exit(1)
        segments.append((offset, path, path.stat().st_size))
    segments.sort(key=lambda x: x[0])
    return segments


def check_overlap(segments):
    """⚠️ 校验分区是否有重叠"""
    prev_end = 0
    prev_name = None
    for off, path, size in segments:
        if off < prev_end:
            print(f"❌ 分区重叠: {path.name} @ 0x{off:X} < 上一段结束 0x{prev_end:X} ({prev_name})",
                  file=sys.stderr)
            sys.exit(1)
        prev_end = off + size
        prev_name = path.name


def merge(segments, total_size: int, output: Path):
    """🧩 以 0xFF 为底，按 offset 覆写每段 bin"""
    image = bytearray(b"\xFF" * total_size)
    for off, path, size in segments:
        if off + size > total_size:
            print(f"❌ 越界: {path.name} @ 0x{off:X}+{size} 超过镜像 0x{total_size:X}",
                  file=sys.stderr)
            sys.exit(1)
        with path.open("rb") as f:
            image[off:off + size] = f.read()
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("wb") as f:
        f.write(image)


def main():
    ap = argparse.ArgumentParser(description="🔥 合并 ESP-IDF bin 为单一烧录固件")
    ap.add_argument("--build-dir", default=None,
                    help="📁 build 目录（默认自动定位项目根下 build/）")
    ap.add_argument("--output", default=None,
                    help="📤 输出文件路径（默认 <build-dir>/merged-firmware.bin）")
    ap.add_argument("--fill-size", action="store_true",
                    help="📏 按 flash_size 填满整片 flash（默认仅到最后一段结束）")
    args = ap.parse_args()

    # 🧭 自动定位：脚本位于 <root>/components/cloud_ota/
    if args.build_dir is None:
        project_root = Path(__file__).resolve().parent.parent.parent
        args.build_dir = str(project_root / "build")

    build_dir = Path(args.build_dir).resolve()
    if not build_dir.is_dir():
        print(f"❌ build 目录不存在: {build_dir}", file=sys.stderr)
        sys.exit(1)

    data = load_flasher_args(build_dir)
    chip = data.get("extra_esptool_args", {}).get("chip", "esp32")
    flash_size_str = data.get("flash_settings", {}).get("flash_size", "4MB")
    flash_mode = data.get("flash_settings", {}).get("flash_mode", "dio")
    flash_freq = data.get("flash_settings", {}).get("flash_freq", "40m")

    flash_size_bytes = FLASH_SIZE_MAP.get(flash_size_str)
    if flash_size_bytes is None:
        print(f"❌ 未知 flash_size: {flash_size_str}", file=sys.stderr)
        sys.exit(1)

    segments = collect_segments(build_dir, data)
    check_overlap(segments)

    last_end = max(off + size for off, _, size in segments)
    total_size = flash_size_bytes if args.fill_size else last_end

    output = Path(args.output).resolve() if args.output else build_dir / "merged-firmware.bin"

    # 📝 打印一览
    print(f"🎯 芯片: {chip}   💾 Flash: {flash_size_str} ({flash_mode}/{flash_freq})")
    print(f"📦 将合并以下 {len(segments)} 个分区：")
    print(f"   {'OFFSET':<10} {'SIZE':<12} FILE")
    for off, path, size in segments:
        print(f"   0x{off:<8X} {size:<12} {path.name}")
    print(f"📏 输出镜像大小: {total_size} 字节 (0x{total_size:X})"
          f"{'（已按 flash_size 填满）' if args.fill_size else '（仅到最后一段结束）'}")

    merge(segments, total_size, output)

    print(f"✅ 合并完成: {output}")
    print(f"🔥 烧录命令示例（整片烧 0x0）：")
    print(f"   python -m esptool --chip {chip} -b 460800 "
          f"--before default_reset --after hard_reset write_flash "
          f"--flash_mode {flash_mode} --flash_size {flash_size_str} --flash_freq {flash_freq} "
          f"0x0 \"{output}\"")


if __name__ == "__main__":
    main()
