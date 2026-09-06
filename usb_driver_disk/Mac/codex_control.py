"""底部控制：短期快照绑定窗口上下文，操作后回读，不写全局默认配置。"""
from collections import OrderedDict
import time
import uuid


class ControlCoordinator:
    def __init__(self, backend_provider, clock=time.monotonic):
        self.backend_provider = backend_provider
        self.clock = clock
        self.snapshots = OrderedDict()
        self.results = OrderedDict()
        self.fast_cache = None

    def reset(self):
        self.snapshots.clear()
        self.results.clear()
        self.fast_cache = None

    def _picker(self):
        backend = self.backend_provider()
        if backend is None or not hasattr(backend.DesktopPicker, 'control_snapshot'):
            raise RuntimeError('当前平台尚不支持已确认的任务控制')
        picker = backend.DesktopPicker()
        if not picker.connect(allow_restore=False):
            raise RuntimeError('请在电脑上打开要控制的 Codex 任务')
        return picker

    def _publish(self, state):
        token = uuid.uuid4().hex
        self.snapshots[token] = (self.clock(), dict(state))
        while len(self.snapshots) > 4:
            self.snapshots.popitem(last=False)
        fast = state.get('fast')
        if fast is None and self.fast_cache:
            identity, value, observed_at = self.fast_cache
            # 只短暂保留刚回读的结果，过期显示未知，避免冒充实时状态。
            if identity == state['identity'] and self.clock() - observed_at < 10:
                fast = value
        return {'available': True, 'context': token, 'model': state['model'],
                'effort_label': state['effort_label'], 'fast': fast,
                'target': state['title'], 'error': ''}

    def poll(self):
        try:
            state = self._picker().control_snapshot()
            if isinstance(state.get('fast'), bool):
                self.fast_cache = (state['identity'], state['fast'], self.clock())
            if state.get('menu_open'):
                raise RuntimeError('Desktop 菜单正在使用，稍后自动恢复控制')
            return {'type': 'control_status', **self._publish(state)}
        except Exception as exc:
            self.snapshots.clear()
            return {'type': 'control_status', 'available': False, 'context': '',
                    'model': '--', 'effort_label': '--', 'fast': None, 'error': str(exc)}

    def execute(self, event):
        request_id = event.get('request_id')
        token = str(event.get('context') or '')
        action = event.get('action')
        key = (token, request_id, action)
        if isinstance(request_id, int) and not isinstance(request_id, bool) and isinstance(action, str):
            if key in self.results:
                return self.results[key]
        reply = {'type': 'control_result', 'request_id': request_id,
                 'request_context': token, 'ok': False, 'available': False,
                 'context': '', 'model': '--', 'effort_label': '--', 'fast': None}
        picker = None
        try:
            if type(request_id) is not int or not 0 < request_id <= 0xffffffff:
                raise ValueError('控制请求编号无效')
            if action not in ('cycle_effort', 'toggle_fast'):
                raise ValueError('不支持的控制动作')
            observed_at, before = self.snapshots.get(token, (0, None))
            if before is None or self.clock() - observed_at > 10:
                raise RuntimeError('屏幕状态已过期，请等待刷新后再点按')
            picker = self._picker()
            current = picker.control_snapshot()
            if current['identity'] != before['identity']:
                raise RuntimeError('Desktop 任务或模型已变化，请重新确认')
            if current['effort_label'] != before['effort_label']:
                raise RuntimeError('Desktop 强度已变化，请等待状态刷新')
            after = picker.control_action(action, current['identity'])
            if after['identity'] != current['identity']:
                raise RuntimeError('操作期间任务已变化，不能确认结果')
            if isinstance(after.get('fast'), bool):
                self.fast_cache = (after['identity'], after['fast'], self.clock())
            reply.update(self._publish(after), ok=True)
        except Exception as exc:
            reply['error'] = str(exc)
            # 失败也回读真实状态；不把旧缓存或请求目标冒充操作结果。
            if picker is not None:
                try:
                    reply.update(self._publish(picker.control_snapshot()))
                    reply['error'] = str(exc)
                except Exception:
                    pass
        if type(request_id) is int and isinstance(action, str):
            self.results[key] = reply
            while len(self.results) > 16:
                self.results.popitem(last=False)
        return reply
