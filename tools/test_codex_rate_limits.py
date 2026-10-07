#!/usr/bin/env python3
"""Codex 自动升级后的额度读取与程序发现回归测试。"""

from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codex_tail


class CodexRateLimitTest(unittest.TestCase):
    def test_current_appx_precedes_stale_path_and_cache(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            current = root / "WindowsApps" / "OpenAI.Codex_current" / "codex.exe"
            stale = root / "WindowsApps" / "OpenAI.Codex_old" / "codex.exe"
            cache = root / ".codex_pet_host" / "runtime" / "codex-app-server-old.exe"
            for path in (current, stale, cache):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"codex")

            with (
                mock.patch.object(codex_tail.sys, "platform", "win32"),
                mock.patch.object(
                    codex_tail,
                    "_windows_appx_codex_candidates",
                    return_value=[current],
                ),
                mock.patch.object(
                    codex_tail,
                    "_windows_running_codex_candidates",
                    return_value=[],
                ),
                mock.patch.object(
                    codex_tail,
                    "_vscode_codex_candidates",
                    return_value=[],
                ),
                mock.patch.object(codex_tail.shutil, "which", return_value=str(stale)),
                mock.patch.object(codex_tail.Path, "home", return_value=root),
                mock.patch.dict(os.environ, {}, clear=False),
            ):
                os.environ.pop("CODEX_APP_SERVER_BIN", None)
                candidates = codex_tail._codex_app_server_candidates()

            self.assertEqual(candidates[0], current.absolute())
            self.assertIn(stale.absolute(), candidates)
            self.assertIn(cache.absolute(), candidates)

    def test_prepare_continues_after_one_source_fails(self) -> None:
        first = Path("first.exe")
        second = Path("second.exe")
        prepared = Path("prepared-second.exe")
        with (
            mock.patch.object(
                codex_tail,
                "_codex_app_server_candidates",
                return_value=[first, second],
            ),
            mock.patch.object(
                codex_tail,
                "_prepare_codex_app_server_binary",
                side_effect=[None, prepared],
            ),
        ):
            self.assertEqual(
                codex_tail._prepared_codex_app_server_candidates(),
                [prepared],
            )

    def test_cache_identity_changes_when_codex_is_upgraded(self) -> None:
        source = Path(r"C:\Program Files\WindowsApps\OpenAI.Codex\codex.exe")
        old_stat = SimpleNamespace(st_size=100, st_mtime_ns=1)
        new_stat = SimpleNamespace(st_size=100, st_mtime_ns=2)
        with mock.patch.object(codex_tail.Path, "home", return_value=Path("cache-root")):
            old_path = codex_tail._cached_app_server_path(source, old_stat)
            new_path = codex_tail._cached_app_server_path(source, new_stat)
        self.assertNotEqual(old_path, new_path)

    def test_failed_old_version_triggers_rediscovery_and_retry(self) -> None:
        old = Path("old.exe")
        current = Path("current.exe")
        expected = {"rateLimitsByLimitId": {"codex": {"limitId": "codex"}}}
        with (
            mock.patch.object(
                codex_tail,
                "_prepared_codex_app_server_candidates",
                side_effect=[[old], [current]],
            ),
            mock.patch.object(
                codex_tail,
                "_request_rate_limits_once",
                side_effect=[None, expected],
            ) as request,
            mock.patch.object(codex_tail, "_prune_codex_app_server_cache") as prune,
            mock.patch.object(codex_tail.time, "sleep"),
        ):
            actual = codex_tail._app_server_request_rate_limits(timeout_seconds=1)

        self.assertEqual(actual, expected)
        self.assertEqual(request.call_count, 2)
        prune.assert_called_once_with(current)

    def test_official_weekly_bucket_is_converted_to_remaining_percent(self) -> None:
        result = {
            "rateLimitsByLimitId": {
                "codex": {
                    "limitId": "codex",
                    "limitName": "Codex Weekly",
                    "primary": {
                        "usedPercent": 3,
                        "windowDurationMins": 15,
                        "resetsAt": 1787016549,
                    },
                    "secondary": {
                        "usedPercent": 11,
                        "windowDurationMins": codex_tail.CODEX_WEEKLY_WINDOW_MINUTES,
                        "resetsAt": 1787016549,
                    },
                }
            }
        }
        event = codex_tail._account_weekly_event_from_result(result)
        self.assertIsNotNone(event)
        assert event is not None
        # 新约定: 周额度固定在 secondary, 短窗口(此处 15 分钟)在 primary
        self.assertEqual(event["secondary_percent"], 89)
        self.assertEqual(event["primary_percent"], 97)
        self.assertEqual(event["primary_window_minutes"], 15)
        self.assertEqual(event["_limit_id"], "codex")

    def test_weekly_only_account_hides_short_window(self) -> None:
        result = {
            "rateLimitsByLimitId": {
                "codex": {
                    "limitId": "codex",
                    "planType": "prolite",
                    "primary": {
                        "usedPercent": 23,
                        "windowDurationMins": codex_tail.CODEX_WEEKLY_WINDOW_MINUTES,
                        "resetsAt": 1787016549,
                    },
                    "secondary": None,
                }
            }
        }
        event = codex_tail._account_weekly_event_from_result(result)
        self.assertIsNotNone(event)
        assert event is not None
        self.assertEqual(event["secondary_percent"], 77)
        self.assertEqual(event["primary_percent"], codex_tail.PERCENT_UNKNOWN)
        self.assertEqual(event["primary_window_minutes"], 0)
        self.assertEqual(event["plan"], "prolite")

    def test_write_reasoning_effort_replaces_top_level_key_only(self) -> None:
        import tempfile
        from pathlib import Path
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "config.toml"
            cfg.write_text(
                'model = "gpt-5.6-sol"\n'
                'model_reasoning_effort = "high"\n'
                'service_tier = "default"\n'
                '\n'
                "[projects.'D:\\x']\n"
                'trust_level = "trusted"\n'
                '# model_reasoning_effort = "low"  (section 内, 不能被改)\n',
                encoding="utf-8",
            )
            self.assertEqual(
                codex_tail.set_codex_reasoning_effort("Medium", cfg), "medium")
            text = cfg.read_text(encoding="utf-8")
            self.assertIn('model_reasoning_effort = "medium"\n', text)
            self.assertEqual(text.count("model_reasoning_effort"), 2)
            self.assertIn('trust_level = "trusted"', text)
            self.assertIn('service_tier = "default"', text)
            with self.assertRaises(ValueError):
                codex_tail.set_codex_reasoning_effort("turbo", cfg)

    def test_write_reasoning_effort_inserts_after_model_when_missing(self) -> None:
        import tempfile
        from pathlib import Path
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "config.toml"
            cfg.write_text('model = "gpt-5.6-sol"\n[features]\nmemories = true\n',
                           encoding="utf-8")
            # CLI 0.160 起 xhigh / max / ultra 是三个独立档位, 原样写入, 不再合并成 ultra
            self.assertEqual(codex_tail.set_codex_reasoning_effort("xhigh", cfg), "xhigh")
            lines = cfg.read_text(encoding="utf-8").splitlines()
            self.assertEqual(lines[0], 'model = "gpt-5.6-sol"')
            self.assertEqual(lines[1], 'model_reasoning_effort = "xhigh"')
            self.assertEqual(lines[2], "[features]")
            self.assertEqual(codex_tail.set_codex_reasoning_effort("Max", cfg), "max")
            self.assertEqual(codex_tail.set_codex_reasoning_effort("ultra", cfg), "ultra")

    def test_restore_missing_top_level_key_removes_only_top_level_value(self) -> None:
        import tempfile
        from pathlib import Path
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "config.toml"
            cfg.write_text(
                'service_tier = "priority"\n'
                '[project]\n'
                'service_tier = "project-only"\n',
                encoding="utf-8",
            )
            codex_tail.restore_codex_config_value("service_tier", None, cfg)
            text = cfg.read_text(encoding="utf-8")
            self.assertNotIn('service_tier = "priority"', text)
            self.assertIn('service_tier = "project-only"', text)


if __name__ == "__main__":
    unittest.main()
