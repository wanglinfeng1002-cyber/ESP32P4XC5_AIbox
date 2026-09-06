#!/usr/bin/env python3
"""上位机缺陷回归: 配置键保留、素材包缓存、Windows 进程查询、后端失败原因透出。"""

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

import codex_host_ui
import codex_tail


class ConfigMergeTest(unittest.TestCase):
    def test_ui_overrides_keep_hand_edited_keys(self) -> None:
        base = dict(codex_host_ui.DEFAULT_CONFIG, heartbeat_seconds=9,
                    replay_on_hello=False, hello_replay_count=7, avatar_id="codex")
        merged = codex_host_ui.merge_ui_config(base, {"avatar_id": "pikachu", "baud": 921600})
        self.assertEqual(merged["avatar_id"], "pikachu")
        self.assertEqual(merged["baud"], 921600)
        self.assertEqual(merged["heartbeat_seconds"], 9)
        self.assertFalse(merged["replay_on_hello"])
        self.assertEqual(merged["hello_replay_count"], 7)
        self.assertEqual(set(codex_host_ui.DEFAULT_CONFIG), set(codex_host_ui.DEFAULT_CONFIG) & set(merged))

    def test_save_config_logs_instead_of_swallowing(self) -> None:
        with (
            mock.patch.object(codex_host_ui, "CONFIG_PATH", Path("/nonexistent-dir/x.json")),
            mock.patch.object(codex_host_ui.codex_tail.LOG, "warning") as warn,
        ):
            codex_host_ui.save_config({"a": 1})
        warn.assert_called_once()


class PetPackageCacheTest(unittest.TestCase):
    def test_unchanged_package_is_parsed_once(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            pkg = Path(temp_dir) / "codex.cpet"
            pkg.write_bytes(b"x" * 300)
            calls = {"n": 0}
            def fake_parse(path, avatar_id, stat):
                calls["n"] += 1
                return {"path": path, "asset_key": (str(path), stat.st_mtime_ns, 300, "h")}
            with (
                mock.patch.object(codex_tail, "pet_package_path", return_value=pkg),
                mock.patch.object(codex_tail, "_parse_pet_package", side_effect=fake_parse),
                mock.patch.dict(codex_tail._PET_PACKAGE_CACHE, {}, clear=True),
            ):
                first = codex_tail.pet_package_info("codex")
                second = codex_tail.pet_package_info("codex")
                self.assertEqual(calls["n"], 1)
                self.assertEqual(first["asset_key"], second["asset_key"])
                pkg.write_bytes(b"y" * 301)  # 大小变化 -> 重新解析
                codex_tail.pet_package_info("codex")
                self.assertEqual(calls["n"], 2)


class WindowsProcessQueryTest(unittest.TestCase):
    def test_parent_pid_prefers_powershell_cim(self) -> None:
        result = CompletedProcess(["powershell.exe"], 0, "456\r\n", "")
        with (
            mock.patch.object(codex_host_ui.sys, "platform", "win32"),
            mock.patch.object(codex_host_ui.subprocess, "run", return_value=result) as run,
        ):
            self.assertEqual(codex_host_ui._pid_parent(123), 456)
        args = run.call_args.args[0]
        self.assertEqual(args[0], "powershell.exe")
        self.assertIn("Get-CimInstance Win32_Process", args[-1])
        self.assertIn("ProcessId=123", args[-1])

    def test_falls_back_to_wmic_when_powershell_missing(self) -> None:
        wmic = CompletedProcess(["wmic"], 0, "\r\nCommandLine=C:\\x\\CodexPetHost.exe --headless\r\n", "")
        def fake_run(args, **kwargs):
            if args[0] == "powershell.exe":
                raise OSError("no powershell")
            return wmic
        with (
            mock.patch.object(codex_host_ui.sys, "platform", "win32"),
            mock.patch.object(codex_host_ui.subprocess, "run", side_effect=fake_run),
        ):
            self.assertIn("codexpethost", codex_host_ui._process_command(123).lower())


class BackendFailureReasonTest(unittest.TestCase):
    def make_worker(self) -> codex_host_ui.HostWorker:
        return codex_host_ui.HostWorker({}, queue.Queue(), queue.Queue(), threading.Event())

    def logs(self, worker) -> list[str]:
        out = []
        while True:
            try:
                out.append(str(worker.ui_events.get_nowait()[1]))
            except queue.Empty:
                return out

    def test_set_effort_failure_reason_is_logged(self) -> None:
        worker = self.make_worker()
        picker = mock.Mock(last_error="强度档位 5 (ultra) 不可达, 停在第 4 项")
        picker.connect.return_value = True
        picker.set_effort.return_value = False
        backend = mock.Mock(DesktopPicker=mock.Mock(return_value=picker))
        with mock.patch.object(codex_host_ui, "desktop_backend", return_value=backend):
            self.assertEqual(worker.drive_desktop("effort", "ultra"), "failed")
        self.assertTrue(any("不可达" in line for line in self.logs(worker)))

    def test_dictation_failure_uses_backend_last_error(self) -> None:
        worker = self.make_worker()
        backend = mock.Mock()
        backend.apply_dictation.return_value = (False, None)
        backend.last_error.return_value = "Codex Desktop 窗口不可访问"
        del backend.access_hint
        with (
            mock.patch.object(codex_host_ui, "desktop_backend", return_value=backend),
            mock.patch.object(codex_host_ui.codex_tail, "write_control_event") as write,
        ):
            worker.handle_set_dictation(mock.Mock(), {"action": "toggle"})
        self.assertTrue(any("窗口不可访问" in line for line in self.logs(worker)))
        self.assertFalse(write.call_args.args[1]["ok"])


if __name__ == "__main__":
    unittest.main()
