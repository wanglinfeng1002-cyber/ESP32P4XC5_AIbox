#!/usr/bin/env python3
"""Codex CLI 0.160 / Desktop 26.930 兼容回归。

testdata/codex_cli_0_160_rollout.jsonl 取自真实 rollout (每类记录一条, 已脱敏),
用来校验解析逻辑没有被新版格式悄悄绕过; 其余用例覆盖云端宠物 ID、六档强度
和会话活动时间。Codex 再升级时, 先用新版 rollout 按同样方式替换样本再跑本测试。
"""

from __future__ import annotations

import copy
import json
import os
import re
import sqlite3
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import codex_tail as tail

SAMPLE = HERE / "testdata" / "codex_cli_0_160_rollout.jsonl"
FIRMWARE_LINK = HERE.parent / "main" / "codex_link.c"
SAMPLE_USER_TEXT = "帮我检查固件编译错误"
SAMPLE_AGENT_TEXT = "已定位到问题，正在修改驱动初始化顺序。"


def load_sample() -> list[dict]:
    return [json.loads(line) for line in SAMPLE.read_text(encoding="utf-8").splitlines()
            if line.strip()]


def pick(lines: list[dict], kind: str, payload_type: str | None = None, *,
         item_type: str | None = None, role: str | None = None) -> dict:
    for raw in lines:
        payload = raw.get("payload") or {}
        if raw.get("type") != kind or payload.get("type") != payload_type:
            continue
        if item_type is not None and (payload.get("item") or {}).get("type") != item_type:
            continue
        if role is not None and payload.get("role") != role:
            continue
        return raw
    raise AssertionError(f"样本缺少 {kind}/{payload_type}/{item_type}/{role}")


class IsolatedCodexHome(unittest.TestCase):
    """所有用例都指向临时目录, 不读取本机真实的 config.toml / 数据库。"""

    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.home = Path(self.tmp.name)
        self.patches = [
            mock.patch.object(tail, "CODEX_CONFIG", self.home / "config.toml"),
            mock.patch.object(tail, "CODEX_GLOBAL_STATE", self.home / ".codex-global-state.json"),
            mock.patch.object(tail, "STATE_DB", self.home / "state_5.sqlite"),
            mock.patch.object(tail, "SESS_ROOT", self.home / "sessions"),
        ]
        for patcher in self.patches:
            patcher.start()
        self.reset_caches()

    def tearDown(self) -> None:
        for patcher in reversed(self.patches):
            patcher.stop()
        self.reset_caches()
        self.tmp.cleanup()

    @staticmethod
    def reset_caches() -> None:
        tail._CONFIG_TOP_CACHE = None
        tail._SELECTED_AVATAR_CACHE = None
        tail._CLOUD_PET_ALIAS_CACHE = None
        tail._CUMULATIVE_TOKENS_CACHE = None
        tail._LATEST_SESSION_CACHE = None
        tail._SESSION_ACTIVITY_CACHE = None
        tail._RECENT_SESSIONS_CACHE.clear()
        tail._SESSION_META_CACHE.clear()
        tail.SESSION_STATUS.reset()


class RolloutSampleTest(IsolatedCodexHome):
    def setUp(self) -> None:
        super().setUp()
        self.lines = load_sample()

    def parse_all(self) -> list[dict]:
        events = []
        for raw in self.lines:
            for parser in (tail.parse_event, tail.parse_response_item):
                event = parser(raw)
                if event:
                    events.append(event)
        return events

    def test_sample_is_cli_0160(self) -> None:
        meta = pick(self.lines, "session_meta")
        self.assertEqual(meta["payload"]["cli_version"], "0.160.1")

    def test_user_message_comes_from_item_completed(self) -> None:
        users = [e for e in self.parse_all() if e["type"] == "user_message"]
        self.assertEqual([e["text"] for e in users], [SAMPLE_USER_TEXT])

    def test_injected_user_context_is_not_shown(self) -> None:
        raw = pick(self.lines, "response_item", "message", role="user")
        self.assertIn("<environment_context>", raw["payload"]["content"][0]["text"])
        self.assertIsNone(tail.parse_response_item(raw))
        self.assertIsNone(tail.parse_response_item(
            pick(self.lines, "response_item", "message", role="developer")))

    def test_agent_message_is_emitted_once(self) -> None:
        agents = [e for e in self.parse_all() if e["type"] == "agent_message"]
        self.assertEqual([e["text"] for e in agents], [SAMPLE_AGENT_TEXT])
        self.assertIsNone(tail.parse_event(
            pick(self.lines, "event_msg", "item_completed", item_type="AgentMessage")))

    def test_new_record_types_are_ignored_quietly(self) -> None:
        for raw in (pick(self.lines, "token_usage_record"),
                    pick(self.lines, "world_state"),
                    pick(self.lines, "event_msg", "item_completed", item_type="Reasoning"),
                    pick(self.lines, "event_msg", "item_completed", item_type="CommandExecution"),
                    pick(self.lines, "event_msg", "thread_settings_applied")):
            with self.subTest(kind=raw["type"], payload=(raw.get("payload") or {}).get("type")):
                self.assertIsNone(tail.parse_event(raw))
                self.assertIsNone(tail.parse_response_item(raw))

    def test_tool_calls_still_parsed(self) -> None:
        for raw in (pick(self.lines, "response_item", "function_call"),
                    pick(self.lines, "response_item", "custom_tool_call")):
            with self.subTest(name=raw["payload"]["name"]):
                event = tail.parse_response_item(raw)
                self.assertEqual(event["type"], "function_call")
                self.assertTrue(event["text"])

    def test_token_count_weekly_only_plan(self) -> None:
        raw = pick(self.lines, "event_msg", "token_count")
        limits = raw["payload"]["rate_limits"]
        self.assertEqual(limits["limit_id"], "codex")
        self.assertIsNone(limits["secondary"])
        self.assertEqual(limits["primary"]["window_minutes"], tail.CODEX_WEEKLY_WINDOW_MINUTES)
        event = tail.parse_event(raw)
        used = limits["primary"]["used_percent"]
        self.assertEqual(event["primary_percent"], round(100 - used))
        self.assertEqual(event["secondary_percent"], tail.PERCENT_UNKNOWN)
        self.assertEqual(event["_limit_id"], "codex")
        self.assertGreater(event["total_tokens"], 0)

    def test_session_status_tracks_turn_context_and_thread_settings(self) -> None:
        tracker = tail.SessionStatusTracker()
        status = tracker.observe(pick(self.lines, "turn_context"))
        self.assertEqual((status["model"], status["effort"]), ("gpt-5.6-sol", "medium"))
        # Desktop 中途把强度切到 Max: 立即写 thread_settings_applied, 不等下一轮 turn_context
        raw = copy.deepcopy(pick(self.lines, "event_msg", "thread_settings_applied"))
        settings = raw["payload"]["thread_settings"]
        settings["reasoning_effort"] = "max"
        settings["collaboration_mode"]["settings"]["reasoning_effort"] = "max"
        status = tracker.observe(raw)
        self.assertEqual(status["effort"], "max")

    def test_legacy_user_message_still_supported(self) -> None:
        raw = {"timestamp": "2026-09-01T00:00:00Z", "type": "event_msg",
               "payload": {"type": "user_message", "message": "旧版提问\n第二行"}}
        self.assertEqual(tail.parse_event(raw)["text"], "旧版提问")


class CloudPetAliasTest(IsolatedCodexHome):
    CLOUD_ID = "pet_6abc5f262f8c81919e1680bc35fc7d8d"

    def write_config(self, avatar: str) -> None:
        tail.CODEX_CONFIG.write_text(
            f'model = "gpt-5.6-sol"\nselected-avatar-id = "{avatar}"\n'
            "[projects.'D:\\\\x']\ntrust_level = \"trusted\"\n", encoding="utf-8")

    def write_global_state(self, mapping: dict[str, str], stamp: float) -> None:
        # 与 Desktop 26.930 实际结构一致: 迁移表嵌在 electron-persisted-atom-state 下
        state = {"unrelated": {"k": 1},
                 "electron-persisted-atom-state": {
                     "first-awake-pet-notification-avatar-ids": ["codex"],
                     tail.CLOUD_PET_MIGRATION_KEY: {'["账号", "用户"]': mapping}}}
        tail.CODEX_GLOBAL_STATE.write_text(json.dumps(state, ensure_ascii=False), encoding="utf-8")
        os.utime(tail.CODEX_GLOBAL_STATE, (stamp, stamp))

    def test_migrated_cloud_pet_resolves_to_local_avatar(self) -> None:
        self.write_config(self.CLOUD_ID)
        self.write_global_state({"custom:doraemon": self.CLOUD_ID}, time.time())
        self.assertEqual(tail.selected_avatar_from_codex_config(), "doraemon")

    def test_unmigrated_cloud_pet_falls_back(self) -> None:
        self.write_config("pet_ffffffffffffffffffffffffffffffff")
        self.write_global_state({"custom:doraemon": self.CLOUD_ID}, time.time())
        avatar = tail.selected_avatar_from_codex_config()
        self.assertEqual(avatar, "pet-ffffffffffffffffffffffffffffffff")
        with mock.patch.object(tail, "available_pet_avatars", return_value={"codex": "Codex"}):
            self.assertEqual(tail.available_avatar_or_codex(avatar), "codex")

    def test_migration_written_after_config_is_picked_up(self) -> None:
        self.write_config(self.CLOUD_ID)
        self.assertEqual(tail.selected_avatar_from_codex_config(),
                         tail.normalize_avatar_id(self.CLOUD_ID))
        self.write_global_state({"custom:ikun": self.CLOUD_ID}, time.time() + 5)
        self.assertEqual(tail.selected_avatar_from_codex_config(), "ikun")

    def test_builtin_avatar_unchanged(self) -> None:
        self.write_config("rocky")
        self.assertEqual(tail.selected_avatar_from_codex_config(), "rocky")


class EffortLevelTest(IsolatedCodexHome):
    @staticmethod
    def firmware_table() -> dict[str, tuple[str, int]]:
        text = FIRMWARE_LINK.read_text(encoding="utf-8")
        body = text[text.index("EFFORT_TABLE[] = {"):]
        body = body[:body.index("};")]
        return {key: (label, int(level))
                for key, label, level in re.findall(r'\{"([^"]+)", "([^"]+)", (\d+)\}', body)}

    def test_all_levels_written_verbatim(self) -> None:
        config = self.home / "config.toml"
        config.write_text('model = "gpt-5.6-sol"\n', encoding="utf-8")
        for effort in tail.CODEX_EFFORT_LEVELS:
            with self.subTest(effort=effort):
                self.assertEqual(tail.set_codex_reasoning_effort(effort.upper(), config), effort)
        with self.assertRaises(ValueError):
            tail.set_codex_reasoning_effort("turbo", config)

    @unittest.skipUnless(FIRMWARE_LINK.is_file(), "上位机单独部署时没有 ESP32 固件源码")
    def test_firmware_covers_every_id_and_desktop_label(self) -> None:
        table = self.firmware_table()
        for key in set(tail.CODEX_EFFORT_LEVELS) | {"persistent"} | set(tail.CODEX_EFFORT_LABEL_IDS):
            with self.subTest(key=key):
                self.assertIn(key, table)
        # 同一档位的 id 与各种 Desktop 文案在屏幕上显示一致
        for label, effort_id in tail.CODEX_EFFORT_LABEL_IDS.items():
            with self.subTest(label=label):
                self.assertEqual(table[label], table[effort_id])

    @unittest.skipUnless(FIRMWARE_LINK.is_file(), "上位机单独部署时没有 ESP32 固件源码")
    def test_top_three_levels_stay_distinct(self) -> None:
        table = self.firmware_table()
        levels = [table[key][1] for key in ("high", "xhigh", "max", "ultra")]
        self.assertEqual(levels, sorted(set(levels)))
        self.assertEqual([table[key][0] for key in ("xhigh", "max", "ultra")],
                         ["极高", "Max", "Ultra"])


class SessionActivityTest(IsolatedCodexHome):
    def write_session(self, name: str, age: float) -> Path:
        tail.SESS_ROOT.mkdir(parents=True, exist_ok=True)
        path = tail.SESS_ROOT / f"rollout-2026-10-07T0{name}-00-00-{name}.jsonl"
        path.write_text(json.dumps({"type": "session_meta", "payload": {
            "cwd": "D:/Work/demo", "source": "vscode"}}) + "\n", encoding="utf-8")
        stamp = time.time() - age
        os.utime(path, (stamp, stamp))
        return path

    def write_state_db(self, rows: list[tuple[Path, float]]) -> None:
        con = sqlite3.connect(tail.STATE_DB)
        try:
            con.execute("CREATE TABLE threads (id TEXT, rollout_path TEXT, "
                        "created_at INTEGER, updated_at INTEGER, archived INTEGER)")
            con.executemany(
                "INSERT INTO threads VALUES (?, ?, 0, ?, 0)",
                [(str(index), str(path), int(updated)) for index, (path, updated) in enumerate(rows)])
            con.commit()
        finally:
            con.close()

    def test_database_activity_beats_stale_mtime(self) -> None:
        stale = self.write_session("1", age=3 * 3600)   # Codex 一直在写, 但 mtime 停在打开时
        other = self.write_session("2", age=60)
        self.write_state_db([(stale, time.time()), (other, time.time() - 600)])
        self.assertEqual(tail.latest_session_file(), stale)
        self.assertEqual(tail.recent_session_files(limit=1, max_age_seconds=3600), [stale])

    def test_without_database_falls_back_to_mtime(self) -> None:
        self.write_session("1", age=3 * 3600)
        newer = self.write_session("2", age=60)
        self.assertEqual(tail.latest_session_file(), newer)

    def test_new_thread_not_yet_in_database_is_not_missed(self) -> None:
        indexed = self.write_session("1", age=600)
        fresh = self.write_session("2", age=1)
        self.write_state_db([(indexed, time.time() - 300)])
        self.assertEqual(tail.latest_session_file(), fresh)

    def test_extended_length_paths_and_millisecond_stamps(self) -> None:
        stale = self.write_session("1", age=3 * 3600)
        self.write_session("2", age=60)
        self.write_state_db([(Path("\\\\?\\" + str(stale)), time.time() * 1000)])
        self.assertEqual(tail.latest_session_file(), stale)


if __name__ == "__main__":
    unittest.main()
