#!/usr/bin/env bash
# 把 tools/ 里的 macOS 上位机源码同步到 U 盘镜像目录 usb_driver_disk/Mac。
# 设备端 U 盘由固件构建时打包 (main/CMakeLists.txt fatfs_create_spiflash_image),
# 同步后需要重新构建并烧录 assets 分区, 设备里的安装包才会更新。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/tools"
DST="$ROOT/usb_driver_disk/Mac"
FILES=(codex_host_ui.py codex_tail.py codex_desktop_mac.py requirements-host.txt)
for name in "${FILES[@]}"; do
    cp "$SRC/$name" "$DST/$name"
    echo "已同步 $name"
done
# U 盘里不应残留 tools/ 已删除的模块
for path in "$DST"/*.py; do
    base="$(basename "$path")"
    if [[ ! -e "$SRC/$base" ]]; then
        rm -f "$path"
        echo "已删除过期模块 $base"
    fi
done
echo "完成: 请重新构建固件并烧录 assets 分区 (0x810000) 更新设备 U 盘"
