#!/usr/bin/env python3
"""macOS 后台进程识别与安全终止回归测试。"""

from __future__ import annotations

import sys
import subprocess
import tempfile
import unittest
from pathlib import Path
from subprocess import CompletedProcess
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codex_host_ui


class CodexHostMacProcessTest(unittest.TestCase):
    @unittest.skipIf(sys.platform.startswith("win"), "此用例验证 macOS / Unix 的 venv 符号链接")
    def test_background_python_preserves_virtual_environment(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            venv = Path(temp_dir) / "独立环境"
            subprocess.run([sys.executable, "-m", "venv", "--without-pip", str(venv)],
                           check=True, capture_output=True)
            python = venv / "bin" / "python"
            with mock.patch.object(codex_host_ui.sys, "executable", str(python)):
                exe, _ = codex_host_ui.host_executable()
            result = subprocess.run(
                [str(exe), "-c", "import sys; print(sys.prefix != sys.base_prefix)"],
                check=True, capture_output=True, text=True,
            )
            self.assertEqual(result.stdout.strip(), "True")

    def test_running_codex_desktop_is_detected_on_macos(self) -> None:
        result = CompletedProcess(
            ["pgrep"], 0, "123\n", "")
        with (
            mock.patch.object(codex_host_ui.sys, "platform", "darwin"),
            mock.patch.object(codex_host_ui.subprocess, "run",
                              return_value=result) as run,
        ):
            self.assertTrue(codex_host_ui.macos_codex_desktop_running())
        self.assertEqual(run.call_args.args[0][0], "pgrep")

    def test_pid_parent_uses_ps_on_macos(self) -> None:
        result = CompletedProcess(
            ["ps", "-o", "ppid=", "-p", "123"], 0, "456\n", "")
        with (
            mock.patch.object(codex_host_ui.sys, "platform", "darwin"),
            mock.patch.object(codex_host_ui.subprocess, "run",
                              return_value=result) as run,
        ):
            self.assertEqual(codex_host_ui._pid_parent(123), 456)

        run.assert_called_once_with(
            ["ps", "-o", "ppid=", "-p", "123"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=3,
        )

    def test_pm2_parent_is_recognized_on_macos(self) -> None:
        with (
            mock.patch.object(codex_host_ui.sys, "platform", "darwin"),
            mock.patch.object(codex_host_ui, "_pid_parent", return_value=456),
            mock.patch.object(
                codex_host_ui, "_process_command",
                return_value="PM2 v6: God Daemon (/Users/test/.pm2)",
            ),
        ):
            self.assertTrue(codex_host_ui._is_pm2_child(123))

    def test_stale_pid_never_kills_unrelated_process(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            lock_path = Path(temp_dir) / "codex_host.lock"
            lock_path.write_text("123\n", encoding="utf-8")
            with (
                mock.patch.object(codex_host_ui, "INSTANCE_LOCK_PATH", lock_path),
                mock.patch.object(codex_host_ui, "_is_pm2_child",
                                  return_value=False),
                mock.patch.object(codex_host_ui, "_is_codex_pet_host_process",
                                  return_value=False),
                mock.patch.object(codex_host_ui.os, "kill") as kill,
            ):
                codex_host_ui.stop_existing_background_host()
            kill.assert_not_called()


if __name__ == "__main__":
    unittest.main()
