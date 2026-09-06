"""回归真实上下文、迟到/重复请求、菜单重建及模型档位数量差异。"""
import queue
import threading
import unittest
from unittest import mock

import codex_desktop_ui as desktop
import codex_host_ui as host
from codex_control import ControlCoordinator


class CoordinatorTests(unittest.TestCase):
    def setUp(self):
        self.now = 100.0
        self.state = {'identity': '任务A模型X', 'title': '项目A / 任务A',
                      'model': '模型X', 'effort_label': '高', 'fast': None}
        self.picker = mock.Mock()
        self.picker.control_snapshot.side_effect = lambda: dict(self.state)
        self.coordinator = ControlCoordinator(lambda: None, clock=lambda: self.now)
        self.coordinator._picker = mock.Mock(return_value=self.picker)

    def request(self, action='cycle_effort'):
        snapshot = self.coordinator.poll()
        return {'request_id': 7, 'context': snapshot['context'], 'action': action}

    def test_actual_label_is_preserved_without_index_mapping(self):
        snapshot = self.coordinator.poll()
        self.assertEqual(snapshot['effort_label'], '高')
        self.assertIsNone(snapshot['fast'])

    def test_changed_task_or_model_is_rejected_before_action(self):
        event = self.request()
        self.state['identity'] = '另一个任务'
        self.assertFalse(self.coordinator.execute(event)['ok'])
        self.picker.control_action.assert_not_called()

    def test_expired_request_never_executes(self):
        event = self.request()
        self.now += 11
        self.assertFalse(self.coordinator.execute(event)['ok'])
        self.picker.control_action.assert_not_called()

    def test_duplicate_toggle_executes_only_once(self):
        event = self.request('toggle_fast')
        self.picker.control_action.return_value = {**self.state, 'fast': True}
        first = self.coordinator.execute(event)
        self.assertTrue(first['ok'])
        self.assertEqual(first, self.coordinator.execute(event))
        self.picker.control_action.assert_called_once()

    def test_failure_reports_actual_state_not_requested_value(self):
        event = self.request()
        def fail(*args):
            self.state['effort_label'] = '极高'
            raise RuntimeError('回读未能确认')
        self.picker.control_action.side_effect = fail
        result = self.coordinator.execute(event)
        self.assertFalse(result['ok'])
        self.assertEqual(result['effort_label'], '极高')

    def test_control_session_reset_invalidates_old_requests(self):
        event = self.request()
        self.coordinator.reset()
        self.assertFalse(self.coordinator.execute(event)['ok'])
        self.picker.control_action.assert_not_called()

    def test_unknown_backend_is_unavailable(self):
        coordinator = ControlCoordinator(lambda: None)
        self.assertFalse(coordinator.poll()['available'])

    def test_external_effort_change_is_not_overwritten(self):
        event = self.request()
        self.state['effort_label'] = '低'
        self.assertFalse(self.coordinator.execute(event)['ok'])
        self.picker.control_action.assert_not_called()

    def test_unknown_fast_is_not_fabricated_as_off(self):
        event = self.request('toggle_fast')
        self.picker.control_action.return_value = {**self.state, 'fast': True}
        self.coordinator.execute(event)
        self.assertTrue(self.coordinator.poll()['fast'])
        self.now += 11
        self.assertIsNone(self.coordinator.poll()['fast'])

    def test_old_protocol_never_writes_global_config(self):
        worker = host.HostWorker({}, queue.Queue(), queue.Queue(), threading.Event())
        with mock.patch.object(host.codex_tail, 'write_control_event') as write, \
             mock.patch.object(host.codex_tail, 'set_codex_fast_mode') as fast, \
             mock.patch.object(host.codex_tail, 'set_codex_reasoning_effort') as effort:
            worker.handle_set_fast(mock.Mock(), {'on': True})
            worker.handle_set_effort(mock.Mock(), {'effort': 'high'})
        fast.assert_not_called()
        effort.assert_not_called()
        self.assertTrue(all(call.args[1]['ok'] is False for call in write.call_args_list))


class MenuPicker(desktop.DesktopPicker):
    def __init__(self, index=1, total=5):
        self.index, self.total = index, total
        self.opened = False
        self.fast = False
        self.identity = '同一任务和模型'

    def control_snapshot(self):
        return {'identity': self.identity, 'model': '测试模型',
                'effort_label': f'档位{self.index}', 'fast': self.fast, 'title': '测试任务'}

    def _menu(self):
        return self.opened

    def _cancel_ultra_confirmation(self):
        return False

    def open_menu(self):
        self.opened = True
        return True

    def close_menu(self):
        self.opened = False

    def _read_position(self):
        return ('菜单文字', self.index, self.total) if self.opened else None

    def _find(self, *args):
        return mock.Mock()

    def _send_key(self, key):
        self.index += 1 if key == '{RIGHT}' else -1

    def _fast_checkbox(self):
        return mock.Mock(get_toggle_state=lambda: int(self.fast)) if self.opened else None

    def _click_button(self, box):
        self.fast = not self.fast
        self.opened = False
        return True


class MenuActionTests(unittest.TestCase):
    @mock.patch.object(desktop.time, 'sleep')
    def test_cycles_follow_each_models_actual_range(self, _):
        for total in (3, 5, 7):
            picker = MenuPicker(total=total)
            result = picker.control_action('cycle_effort', picker.identity)
            self.assertEqual(result['effort_label'], '档位2')
            picker.index = total
            result = picker.control_action('cycle_effort', picker.identity)
            self.assertEqual(result['effort_label'], '档位1')

    @mock.patch.object(desktop.time, 'sleep')
    def test_fast_is_read_back_after_menu_closes(self, _):
        picker = MenuPicker()
        self.assertTrue(picker.control_action('toggle_fast', picker.identity)['fast'])
        self.assertFalse(picker.control_action('toggle_fast', picker.identity)['fast'])

    def test_in_use_menu_is_not_interrupted(self):
        picker = MenuPicker()
        picker.opened = True
        with self.assertRaisesRegex(RuntimeError, '正在使用'):
            picker.control_action('cycle_effort', picker.identity)

    @mock.patch.object(desktop.time, 'sleep')
    def test_navigation_during_action_is_not_acknowledged(self, _):
        picker = MenuPicker()
        picker._send_key = lambda key: setattr(picker, 'identity', '新任务')
        with self.assertRaisesRegex(RuntimeError, '切换'):
            picker.control_action('cycle_effort', '同一任务和模型')

    @mock.patch.object(desktop.time, 'sleep')
    def test_permission_prompt_is_cancelled_not_approved(self, _):
        picker = MenuPicker()
        picker._send_key = mock.Mock(side_effect=RuntimeError('确认框'))
        picker._cancel_ultra_confirmation = mock.Mock(return_value=True)
        with self.assertRaisesRegex(RuntimeError, '电脑端确认权限'):
            picker.control_action('cycle_effort', picker.identity)
        picker._cancel_ultra_confirmation.assert_called_once()


if __name__ == '__main__':
    unittest.main()
