#!/usr/bin/env python3
"""U 盘 Mac 目录必须与 tools/ 里的上位机源码逐字节一致, 否则设备里装的是旧版。"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
MAC_DISK = ROOT / "usb_driver_disk" / "Mac"
MIRRORED = ("codex_host_ui.py", "codex_tail.py", "codex_desktop_mac.py",
            "requirements-host.txt")


class DriverDiskMirrorTest(unittest.TestCase):
    def test_mac_disk_copies_match_tools(self) -> None:
        for name in MIRRORED:
            with self.subTest(file=name):
                self.assertEqual(
                    (MAC_DISK / name).read_bytes(), (TOOLS / name).read_bytes(),
                    f"{name} 与 tools/ 不一致, 请执行 tools/sync_mac_driver_disk.sh")

    def test_mac_disk_has_no_stale_modules(self) -> None:
        for path in MAC_DISK.glob("*.py"):
            self.assertTrue((TOOLS / path.name).exists(),
                            f"U 盘里多出 tools/ 没有的模块: {path.name}")


if __name__ == "__main__":
    unittest.main()
