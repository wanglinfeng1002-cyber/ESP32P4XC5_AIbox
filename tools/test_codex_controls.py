#!/usr/bin/env python3
"""设备控制 Desktop、失败回滚与日志轮转回归测试。"""

from __future__ import annotations

import queue
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from subprocess import CompletedProcess
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codex_desktop_ui
import codex_host_ui


class DesktopControlTest(unittest.TestCase):
    def make_worker(self) -> codex_host_ui.HostWorker:
        return codex_host_ui.HostWorker(
            {}, queue.Queue(), queue.Queue(), threading.Event())

    def test_picker_name_accepts_multi_word_model(self) -> None:
        self.assertIsNotNone(codex_desktop_ui.PICKER_NAME_RE.match("5.6 Sol 极高"))
        self.assertIsNotNone(codex_desktop_ui.PICKER_NAME_RE.match("GPT-6 Astra 高"))
        self.assertIsNotNone(codex_desktop_ui.PICKER_NAME_RE.match("Select effort"))
        self.assertIsNotNone(
            codex_desktop_ui.PICKER_NAME_RE.match("5.3 Codex Spark 极高"))
        self.assertIsNone(codex_desktop_ui.PICKER_NAME_RE.match("普通按钮"))

    @unittest.skipUnless(sys.platform.startswith("win"), "pywinauto 只在 Windows 安装")
    def test_desktop_automation_dependency_is_available_on_windows(self) -> None:
        self.assertTrue(codex_desktop_ui.available())

    def test_available_is_false_off_windows(self) -> None:
        with mock.patch.object(codex_desktop_ui.sys, "platform", "darwin"):
            self.assertFalse(codex_desktop_ui.available())

    def test_running_desktop_is_not_mistaken_for_absent(self) -> None:
        result = CompletedProcess(
            ["tasklist"], 0, "ChatGPT.exe 123 Console 1 10,000 K\n", "")
        with (
            mock.patch.object(codex_desktop_ui.sys, "platform", "win32"),
            mock.patch.object(codex_desktop_ui.subprocess, "run", return_value=result),
        ):
            self.assertTrue(codex_desktop_ui.desktop_process_running())

    def test_oversized_log_is_compacted(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            log_path = Path(temp_dir) / "host.log"
            log_path.write_bytes((b"old line\n" * 100) + b"latest line\n")
            with (
                mock.patch.object(codex_host_ui, "HOST_LOG_PATH", log_path),
                mock.patch.object(codex_host_ui, "HOST_LOG_MAX_BYTES", 128),
            ):
                codex_host_ui.compact_oversized_host_log()
            data = log_path.read_bytes()
            self.assertLessEqual(len(data), 128)
            self.assertIn(b"latest line", data)


if __name__ == "__main__":
    unittest.main()
