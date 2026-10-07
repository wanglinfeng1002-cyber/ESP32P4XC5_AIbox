#!/usr/bin/env python3
"""设备控制 Desktop、失败回滚与日志轮转回归测试。"""

from __future__ import annotations

import queue
import sys
import tempfile
import threading
import unittest
from types import SimpleNamespace
from pathlib import Path
from subprocess import CompletedProcess
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codex_desktop_ui
import codex_host_ui
import codex_tail


class DesktopControlTest(unittest.TestCase):
    def test_current_model_menu_and_fast_menuitem(self) -> None:
        def node(name, kind, children=()):
            result = mock.Mock()
            result.element_info = SimpleNamespace(name=name)
            result.kind = kind
            result.descendants.side_effect = lambda control_type: [
                child for child in children if child.kind == control_type]
            return result

        for menu_name in codex_desktop_ui.MENU_NAMES:
            for box_type in ("CheckBox", "MenuItem"):
                with self.subTest(menu=menu_name, box=box_type):
                    fast = node("启用快速模式", box_type)
                    fast.get_toggle_state.side_effect = AttributeError()
                    position = node("GPT-6 Astra 标准，第 5 项，共 6 项。", "Text")
                    menu = node(menu_name, "Menu", [fast, position])
                    picker = codex_desktop_ui.DesktopPicker()
                    picker.window = node("ChatGPT", "Window", [menu])
                    self.assertIsNotNone(codex_desktop_ui.PICKER_NAME_RE.fullmatch(menu_name))
                    self.assertIs(picker._menu(), menu)
                    self.assertEqual(picker._read_position(), ("GPT-6 Astra 标准", 5, 6))
                    self.assertIs(picker._fast_checkbox(), fast)
                    self.assertIs(picker._fast_state(fast), False)
                    fast.element_info.name = "启用标准模式"
                    self.assertIs(picker._fast_state(fast), True)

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

    def test_picker_name_accepts_desktop_26_930_labels(self) -> None:
        """26.930: 模型名带连字符, 新增 Max 档, 中/高 取代 标准/深度。"""
        for name in ("GPT-5.6-Sol 中", "GPT-5.6-Sol Max", "GPT-6.1-Sol Ultra",
                     "GPT-6-Luna 极高", "GPT-5.5 高", "GPT-6.1-Sol 极低"):
            with self.subTest(name=name):
                self.assertIsNotNone(codex_desktop_ui.PICKER_NAME_RE.match(name))
        # 普通中文按钮即使以档位字结尾也不能被当成选择器
        for name in ("提交或推送", "优先级 高", "聊天操作", "GPT-5.6-Sol"):
            with self.subTest(name=name):
                self.assertIsNone(codex_desktop_ui.PICKER_NAME_RE.match(name))

    def test_effort_labels_cover_shared_definition(self) -> None:
        self.assertEqual(set(codex_desktop_ui.EFFORT_LABELS),
                         set(codex_tail.CODEX_EFFORT_LABEL_IDS))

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
