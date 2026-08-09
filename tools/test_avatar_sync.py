#!/usr/bin/env python3
"""上位机宠物选择优先级回归测试。"""

from __future__ import annotations

import queue
import sys
import threading
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codex_host_ui


class AvatarSelectionTest(unittest.TestCase):
    def make_worker(self, host_avatar: str = "snoopy-woodstock") -> codex_host_ui.HostWorker:
        return codex_host_ui.HostWorker(
            {"avatar_id": host_avatar},
            queue.Queue(),
            queue.Queue(),
            threading.Event(),
        )

    def test_codex_client_selection_wins_over_saved_host_avatar(self) -> None:
        worker = self.make_worker()
        with (
            mock.patch.object(
                codex_host_ui.codex_tail,
                "selected_avatar_from_codex_config",
                return_value="azukisan",
            ),
            mock.patch.object(
                codex_host_ui.codex_tail,
                "available_avatar_or_codex",
                side_effect=lambda avatar: avatar,
            ),
        ):
            self.assertEqual(worker.desired_avatar_id(), "azukisan")

    def test_explicit_ui_selection_still_has_highest_priority(self) -> None:
        worker = self.make_worker()
        with mock.patch.object(
            codex_host_ui.codex_tail,
            "available_avatar_or_codex",
            side_effect=lambda avatar: avatar,
        ):
            self.assertEqual(worker.desired_avatar_id("lucky-cat"), "lucky-cat")

    def test_saved_host_avatar_is_only_fallback(self) -> None:
        worker = self.make_worker()
        with (
            mock.patch.object(
                codex_host_ui.codex_tail,
                "selected_avatar_from_codex_config",
                return_value=None,
            ),
            mock.patch.object(
                codex_host_ui.codex_tail,
                "available_avatar_or_codex",
                side_effect=lambda avatar: avatar,
            ),
        ):
            self.assertEqual(worker.desired_avatar_id(), "snoopy-woodstock")


if __name__ == "__main__":
    unittest.main()
