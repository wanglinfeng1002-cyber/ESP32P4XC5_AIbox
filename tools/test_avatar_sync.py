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
import codex_tail


class AvatarAcknowledgementTest(unittest.TestCase):
    def test_builtin_failure_is_not_success(self):
        ser = mock.Mock()
        with mock.patch.object(codex_tail, 'pet_package_info', return_value=None), \
             mock.patch.object(codex_tail, 'write_control_event') as write, \
             mock.patch.object(codex_tail, 'read_device_event', side_effect=[
                 {'type': 'avatar_status', 'apply_ack': True},
                 {'type': 'avatar_selected', 'ok': False, 'error': 'ESP_ERR_NO_MEM'}]):
            with self.assertRaisesRegex(codex_tail.serial.SerialException, 'ESP_ERR_NO_MEM'):
                codex_tail.sync_pet_avatar_asset(ser, 'codex')
            self.assertTrue(write.call_args.args[1]['ack'])

    def test_builtin_legacy_does_not_wait_for_unsupported_ack(self):
        with mock.patch.object(codex_tail, 'pet_package_info', return_value=None), \
             mock.patch.object(codex_tail, 'write_control_event') as write, \
             mock.patch.object(codex_tail, 'read_device_event', return_value={'type': 'avatar_status'}) as read:
            codex_tail.sync_pet_avatar_asset(mock.Mock(), 'codex')
            self.assertNotIn('ack', write.call_args.args[1])
            self.assertEqual(read.call_count, 1)

    def test_custom_commit_does_not_send_duplicate_selection(self):
        package = {'source': 'custom', 'sha256': 'abc', 'size': 3, 'data': b'abc', 'asset_key': ('test',)}
        for acknowledged in (False, True):
            with self.subTest(acknowledged=acknowledged), \
                 mock.patch.object(codex_tail, 'pet_package_info', return_value=package), \
                 mock.patch.object(codex_tail, 'write_serial_all'), \
                 mock.patch.object(codex_tail, 'write_control_event') as write, \
                 mock.patch.object(codex_tail, 'read_device_event', side_effect=[
                     {'type': 'avatar_status', 'apply_ack': acknowledged, 'slots': []},
                     {'type': 'avatar_ready', 'ok': True},
                     {'type': 'avatar_received', 'ok': True},
                     {'type': 'avatar_committed', 'ok': True}]):
                self.assertTrue(codex_tail.sync_pet_avatar_asset(mock.Mock(), 'codex')[2])
                selections = [c for c in write.call_args_list if c.args[1]['type'] == 'pet_avatar']
                self.assertEqual(len(selections), 0 if acknowledged else 1)

    def test_custom_activation_does_not_send_duplicate_selection(self):
        package = {'source': 'custom', 'sha256': 'abc', 'size': 3, 'asset_key': ('test',)}
        with mock.patch.object(codex_tail, 'pet_package_info', return_value=package), \
             mock.patch.object(codex_tail, 'write_control_event') as write, \
             mock.patch.object(codex_tail, 'read_device_event', side_effect=[
                 {'type': 'avatar_status', 'apply_ack': True, 'active': 0,
                  'slots': [None, {'s': 1, 'a': 'codex', 'h': 'abc', 'z': 3}]},
                 {'type': 'avatar_activated', 'ok': True}]):
            self.assertFalse(codex_tail.sync_pet_avatar_asset(mock.Mock(), 'codex')[2])
            self.assertEqual([c.args[1]['type'] for c in write.call_args_list],
                             ['avatar_status', 'avatar_activate'])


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

    def test_builtin_avatar_without_local_package_syncs_only_once(self) -> None:
        """Mac 源码安装没有 .cpet 包: 内置形象同步一次后不能每 0.5 秒重发。"""
        worker = self.make_worker("codex")
        with (
            mock.patch.object(codex_host_ui.codex_tail,
                              "selected_avatar_from_codex_config", return_value=None),
            mock.patch.object(codex_host_ui.codex_tail, "available_avatar_or_codex",
                              side_effect=lambda avatar: avatar),
            mock.patch.object(codex_host_ui.codex_tail, "pet_package_info",
                              return_value=None),
            mock.patch.object(codex_host_ui.codex_tail, "sync_pet_avatar_asset",
                              return_value=("codex", ("builtin", "codex"), False)) as sync,
            mock.patch.object(codex_host_ui, "save_config"),
        ):
            worker.sync_avatar(mock.Mock(), force=True)
            worker.sync_avatar(mock.Mock())
            worker.sync_avatar(mock.Mock())
        self.assertEqual(sync.call_count, 1)


if __name__ == "__main__":
    unittest.main()
