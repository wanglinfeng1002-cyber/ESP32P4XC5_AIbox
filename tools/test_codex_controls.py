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

    def test_fast_failure_restores_previous_config(self) -> None:
        worker = self.make_worker()
        with (
            mock.patch.object(codex_host_ui.codex_tail, "read_codex_config_top",
                              return_value={"service_tier": "default"}),
            mock.patch.object(codex_host_ui.codex_tail, "set_codex_fast_mode"),
            mock.patch.object(codex_host_ui.codex_tail,
                              "restore_codex_config_value") as restore,
            mock.patch.object(codex_host_ui.codex_tail, "write_control_event") as write,
            mock.patch.object(worker, "drive_desktop", return_value="failed"),
        ):
            worker.handle_set_fast(mock.Mock(), {"on": True})
        restore.assert_called_once_with("service_tier", "default")
        self.assertFalse(write.call_args.args[1]["ok"])

    def test_effort_unsupported_restores_missing_config(self) -> None:
        worker = self.make_worker()
        with (
            mock.patch.object(codex_host_ui.codex_tail, "read_codex_config_top",
                              return_value={}),
            mock.patch.object(codex_host_ui.codex_tail,
                              "set_codex_reasoning_effort", return_value="high"),
            mock.patch.object(codex_host_ui.codex_tail,
                              "restore_codex_config_value") as restore,
            mock.patch.object(codex_host_ui.codex_tail, "write_control_event") as write,
            mock.patch.object(worker, "drive_desktop", return_value="unsupported"),
        ):
            worker.handle_set_effort(mock.Mock(), {"effort": "high"})
        restore.assert_called_once_with("model_reasoning_effort", None)
        self.assertFalse(write.call_args.args[1]["ok"])

    def test_missing_backend_falls_back_to_config_only(self) -> None:
        """没有可用自动化后端(缺 pyobjc/pywinauto 等)时只写 config, 不能报失败。"""
        worker = self.make_worker()
        with mock.patch.object(codex_host_ui, "desktop_backend", return_value=None):
            self.assertEqual(worker.drive_desktop("effort", "high"), "absent")

    def test_backend_failure_is_reported_as_failed(self) -> None:
        """后端在跑但没切成 -> failed, 上层据此回滚 config 并向设备报失败。"""
        worker = self.make_worker()
        picker = mock.Mock()
        picker.connect.return_value = True
        picker.set_effort.return_value = False
        backend = mock.Mock(DesktopPicker=mock.Mock(return_value=picker))
        with mock.patch.object(codex_host_ui, "desktop_backend", return_value=backend):
            self.assertEqual(worker.drive_desktop("effort", "high"), "failed")

    def test_backend_success_is_reported_as_synced(self) -> None:
        worker = self.make_worker()
        picker = mock.Mock()
        picker.connect.return_value = True
        picker.set_fast.return_value = True
        backend = mock.Mock(DesktopPicker=mock.Mock(return_value=picker))
        with mock.patch.object(codex_host_ui, "desktop_backend", return_value=backend):
            self.assertEqual(worker.drive_desktop("fast", True), "synced")

    def test_desktop_not_running_is_absent(self) -> None:
        """Desktop 没启动: 只写 config 是合理结果, 不向设备报失败。"""
        worker = self.make_worker()
        picker = mock.Mock()
        picker.connect.return_value = False
        backend = mock.Mock(DesktopPicker=mock.Mock(return_value=picker))
        backend.desktop_process_running.return_value = False
        with mock.patch.object(codex_host_ui, "desktop_backend", return_value=backend):
            self.assertEqual(worker.drive_desktop("effort", "high"), "absent")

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
