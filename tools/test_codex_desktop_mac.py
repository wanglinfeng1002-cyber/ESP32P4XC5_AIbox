#!/usr/bin/env python3
"""macOS Desktop 后端的纯逻辑回归: 六档映射、选择器名字匹配、档位文案复核 (不依赖真机)。"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codex_desktop_mac as mac


class MacEffortMappingTest(unittest.TestCase):
    def test_slots_follow_measured_desktop_order(self) -> None:
        """26.8 实测 config=high 停在第 3 项; 26.930 在极高与 Ultra 之间新增 Max, 共六档。"""
        self.assertEqual(mac.EFFORT_SLOTS, ("low", "medium", "high", "xhigh", "max", "ultra"))
        self.assertEqual(mac.DesktopPicker.effort_from_slot(3), "high")
        self.assertEqual(mac.DesktopPicker.effort_from_slot(5), "max")
        self.assertEqual(mac.DesktopPicker.effort_from_slot(6), "ultra")
        self.assertIsNone(mac.DesktopPicker.effort_from_slot(7))

    def test_labels_map_to_effort_ids(self) -> None:
        cases = {
            # 26.8 文案
            "GPT-6 Astra 轻度": "low",
            "GPT-6 Astra 标准": "medium",
            "GPT-6 Astra 深度": "high",
            "GPT-6 Astra 极高": "xhigh",
            "GPT-6 Astra Ultra": "ultra",
            "5.6 Sol 高": "high",
            # 26.930 文案
            "GPT-5.6-Sol 中": "medium",
            "GPT-5.6-Sol Max": "max",
            "GPT-6.1-Sol 极低": "minimal",
            "GPT-6-Astra 持续": "persistent",
        }
        for label, expected in cases.items():
            with self.subTest(label=label):
                self.assertEqual(mac.DesktopPicker.effort_from_label(label), expected)
        self.assertIsNone(mac.DesktopPicker.effort_from_label("Select effort"))

    def test_aliases_keep_max_distinct_from_ultra(self) -> None:
        self.assertEqual(mac.EFFORT_ALIASES["minimal"], "low")
        self.assertNotIn("max", mac.EFFORT_ALIASES)
        self.assertNotIn("xhigh", mac.EFFORT_ALIASES)

    def test_label_table_matches_shared_definition(self) -> None:
        import codex_tail
        self.assertEqual(mac.EFFORT_LABEL_IDS, codex_tail.CODEX_EFFORT_LABEL_IDS)

    def test_picker_name_matches_real_button_titles(self) -> None:
        for name in ("GPT-6 Astra 高", "GPT-6 Astra Ultra", "5.3 Codex Spark 极高", "选择强度",
                     "GPT-5.6-Sol Max", "GPT-5.6-Sol 中"):
            with self.subTest(name=name):
                self.assertIsNotNone(mac.PICKER_NAME_RE.match(name))
        for name in ("听写", "Select effort", "开启语音聊天", "GPT-6 Astra"):
            with self.subTest(name=name):
                self.assertIsNone(mac.PICKER_NAME_RE.match(name))

    def test_position_text_with_trailing_period(self) -> None:
        m = mac.POSITION_RE.search("GPT-6 Astra 深度，第 3 项，共 5 项。")
        self.assertIsNotNone(m)
        self.assertEqual((m.group(1), m.group(2), m.group(3)), ("GPT-6 Astra 深度", "3", "5"))

    def test_fast_toggle_names(self) -> None:
        self.assertIsNotNone(mac.FAST_CHECKBOX_RE.match("启用快速模式"))
        self.assertIsNotNone(mac.FAST_CHECKBOX_RE.match("启用标准模式"))
        self.assertIn("AXMenuItem", mac.TOGGLE_ROLES)


if __name__ == "__main__":
    unittest.main()
