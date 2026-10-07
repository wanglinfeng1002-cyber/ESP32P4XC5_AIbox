"""审批会话不应占用用户任务的最近列表名额。"""
import json
import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import patch

import codex_tail as tail


class SessionSelectionTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.root_patch = patch.object(tail, 'SESS_ROOT', self.root)
        self.root_patch.start()
        # 不读本机真实的 state_5.sqlite, 否则线程活动时间会干扰排序
        self.db_patch = patch.object(tail, 'STATE_DB', self.root / 'state_5.sqlite')
        self.db_patch.start()
        tail._LATEST_SESSION_CACHE = None
        tail._SESSION_ACTIVITY_CACHE = None
        tail._RECENT_SESSIONS_CACHE.clear()
        tail._SESSION_META_CACHE.clear()

    def tearDown(self):
        self.db_patch.stop()
        self.root_patch.stop()
        tail._LATEST_SESSION_CACHE = None
        tail._SESSION_ACTIVITY_CACHE = None
        tail._RECENT_SESSIONS_CACHE.clear()
        tail._SESSION_META_CACHE.clear()
        self.directory.cleanup()

    def write_session(self, name, source, age=0):
        path = self.root / f'rollout-{name}.jsonl'
        path.write_text(json.dumps({'type': 'session_meta', 'payload': {
            'cwd': 'E:/项目', 'source': source}}, ensure_ascii=False) + '\n', encoding='utf-8')
        stamp = time.time() - age
        os.utime(path, (stamp, stamp))
        return path

    def test_guardian_does_not_displace_latest_or_consume_limit(self):
        user = self.write_session('用户', 'vscode', age=5)
        self.write_session('审批', {'subagent': {'other': 'guardian'}})
        self.assertEqual(tail.latest_session_file(), user)
        self.assertEqual(tail.recent_session_files(limit=1), [user])

    def test_only_guardian_returns_no_user_session(self):
        self.write_session('审批', {'subagent': {'other': 'guardian'}})
        self.assertIsNone(tail.latest_session_file())
        self.assertEqual(tail.recent_session_files(), [])

    def test_normal_subagent_remains_visible(self):
        agent = self.write_session('子任务', {'subagent': {'spawn': {'parent_thread_id': '任务'}}})
        self.assertEqual(tail.latest_session_file(), agent)

    def test_incomplete_metadata_rechecked_after_write(self):
        path = self.root / 'rollout-半行.jsonl'
        path.write_text('{', encoding='utf-8')
        self.assertFalse(tail.is_internal_review_session(path))
        self.write_session('半行', {'subagent': {'other': 'guardian'}})
        self.assertTrue(tail.is_internal_review_session(path))


if __name__ == '__main__':
    unittest.main()
