"""串口分段、乱序应答、超长输入及短写的回归验证。"""
import itertools
import unittest
import threading
from unittest import mock
import codex_tail


class FragmentSerial:
    timeout = 1
    write_timeout = 2

    def __init__(self, fragments=(), write_size=3):
        self.fragments = iter(fragments)
        self.output = bytearray()
        self.write_size = write_size

    def readline(self):
        return next(self.fragments, b"")

    def write(self, data):
        n = min(self.write_size, len(data))
        self.output.extend(data[:n])
        return n


class DeviceStreamTest(unittest.TestCase):
    def test_split_hello_survives_timeout(self):
        ser = FragmentSerial([b'{"type":"hel'])
        self.assertIsNone(codex_tail.read_device_event(ser, "hello", 0))
        ser.fragments = iter([b'lo","v":5}\n'])
        self.assertEqual(codex_tail.read_device_event(ser, "hello", 0)["v"], 5)
        self.assertEqual(ser.timeout, 1)

    def test_control_is_preserved_while_waiting_for_avatar(self):
        ser = FragmentSerial([b'{"type":"set_fast","on":true}\n',
                              b'{"type":"avatar_ready","ok":true}\n'])
        self.assertTrue(codex_tail.read_device_event(ser, "avatar_ready", .02)["ok"])
        self.assertEqual(codex_tail.read_device_event(ser, timeout_seconds=0)["type"], "set_fast")

    def test_utf8_split_and_multiple_lines(self):
        reader = codex_tail.DeviceEventReader()
        data = '{"type":"通知","text":"你好"}\r\n{"type":"hello"}\n'.encode()
        for b in data:
            reader.feed(bytes([b]))
        self.assertEqual(reader.pop()["text"], "你好")
        self.assertEqual(reader.pop()["type"], "hello")

    def test_oversized_and_nonobject_input_recover(self):
        reader = codex_tail.DeviceEventReader()
        reader.feed(b'x' * 10000 + b'\n[]\nnull\n{"type":"hello"}\n')
        self.assertEqual(reader.pop(), {"type": "hello"})
        self.assertFalse(reader.events)

    def test_reader_reset_discards_old_session(self):
        ser = FragmentSerial([b'{"type":"old"}\n{"type":'])
        codex_tail.read_device_event(ser, "missing", 0)
        codex_tail.reset_device_reader(ser)
        ser.fragments = iter([b'{"type":"hello"}\n'])
        self.assertEqual(codex_tail.read_device_event(ser, timeout_seconds=0)["type"], "hello")

    def test_partial_writes_preserve_all_bytes(self):
        ser = FragmentSerial(write_size=3)
        data = '{"text":"中文消息"}\n'.encode()
        codex_tail.write_serial_all(ser, data)
        self.assertEqual(ser.output, data)

    def test_zero_write_is_reported(self):
        with self.assertRaises(codex_tail.serial.SerialTimeoutException):
            codex_tail.write_serial_all(FragmentSerial(write_size=0), b'hello')

    def test_failed_handshake_closes_port(self):
        ser = mock.Mock()
        with mock.patch.object(codex_tail.serial, 'Serial', return_value=ser), \
             mock.patch.object(codex_tail, 'negotiate_hello', side_effect=codex_tail.serial.SerialException('超时')), \
             mock.patch.object(codex_tail.time, 'sleep'):
            with self.assertRaises(codex_tail.serial.SerialException):
                codex_tail.open_codex_serial('测试串口', 115200)
        ser.close.assert_called_once()

    def test_negotiate_hello_relinks_when_device_still_thinks_online(self):
        """板端没收到 DTR 下降沿时不发 hello 但会应答查询: 探测到在线后拉低再拉高应恢复。"""
        class RelinkSerial(FragmentSerial):
            def __init__(self):
                super().__init__(write_size=64)
                self.line_log = []
                self.pending = []
                self.dtr = True
                self.rts = True

            def __setattr__(self, name, value):
                if name in ('dtr', 'rts') and 'line_log' in self.__dict__:
                    self.line_log.append((name, value))
                    # 只有先看到 DTR 拉低、再拉高, 板端才重新握手
                    if name == 'dtr' and value and ('dtr', False) in self.line_log:
                        self.pending.append(b'{"type":"hello","v":5}\n')
                object.__setattr__(self, name, value)

            def write(self, data):
                if b'"avatar_status"' in data:
                    self.pending.append(b'{"type":"avatar_status","active":0}\n')
                return super().write(data)

            def flush(self):
                pass

            def readline(self):
                return self.pending.pop(0) if self.pending else b""

        ser = RelinkSerial()
        with mock.patch.object(codex_tail.time, 'sleep'):
            hello = codex_tail.negotiate_hello(ser)
        self.assertEqual(hello['v'], 5)
        self.assertIn(('dtr', False), ser.line_log)
        self.assertEqual(ser.line_log[-1], ('rts', True))
        # 探测用的 avatar_status 应答不能残留给后续素材同步
        self.assertIsNone(codex_tail.read_device_event(ser, 'avatar_status', 0))

    def test_negotiate_hello_gives_up_when_device_never_answers(self):
        """板端完全不应答 (离线卡住或未刷固件) 时不能盲目拉低 DTR, 到期后抛出原始超时。"""
        class SilentSerial(FragmentSerial):
            def __init__(self):
                super().__init__(write_size=64)
                self.line_log = []
                self.dtr = True
                self.rts = True

            def __setattr__(self, name, value):
                if name in ('dtr', 'rts') and 'line_log' in self.__dict__:
                    self.line_log.append((name, value))
                object.__setattr__(self, name, value)

            def flush(self):
                pass

        ser = SilentSerial()
        clock = itertools.count(0.0, 3.0)
        with mock.patch.object(codex_tail.time, 'sleep'), \
             mock.patch.object(codex_tail.time, 'monotonic', side_effect=lambda: next(clock)):
            with self.assertRaises(codex_tail.serial.SerialException) as ctx:
                codex_tail.negotiate_hello(ser)
        self.assertIn('hello', str(ctx.exception))
        self.assertNotIn(('dtr', False), ser.line_log)

    def test_open_does_not_discard_early_hello(self):
        class HandshakeSerial:
            def __init__(self, port, **kwargs):
                self.is_open = port is not None
                self.dtr = True
                self.rts = True
                self.early_hello_discarded = False

            def open(self):
                self.early_hello_discarded = self.dtr or self.rts
                self.is_open = True

            def reset_input_buffer(self):
                if self.early_hello_discarded:
                    raise AssertionError('打开端口时提前产生握手，清缓冲将丢弃应答')

            def reset_output_buffer(self):
                pass

            def close(self):
                self.is_open = False

        with mock.patch.object(codex_tail.serial, 'Serial', HandshakeSerial), \
             mock.patch.object(codex_tail, 'read_hello', return_value={'type': 'hello', 'v': 5}), \
             mock.patch.object(codex_tail.time, 'sleep'):
            ser = codex_tail.open_codex_serial('测试串口', 115200)
            self.assertTrue(ser.is_open and ser.dtr and ser.rts)

    def test_slow_quota_query_does_not_block_control_thread(self):
        release = threading.Event()
        started = threading.Event()
        def query():
            started.set()
            release.wait(2)
            return None
        with mock.patch.object(codex_tail, '_RATE_LIMIT_BACKGROUND', True), \
             mock.patch.object(codex_tail, '_ACCOUNT_RATE_LIMIT_CACHE', None), \
             mock.patch.object(codex_tail, '_app_server_request_rate_limits', side_effect=query):
            try:
                self.assertIsNone(codex_tail.account_weekly_token_event())
                self.assertTrue(started.wait(1))
                worker = codex_tail._RATE_LIMIT_THREAD
                self.assertTrue(worker.is_alive())
                self.assertIsNone(codex_tail.account_weekly_token_event())
                self.assertIs(codex_tail._RATE_LIMIT_THREAD, worker)
            finally:
                release.set()
                if codex_tail._RATE_LIMIT_THREAD:
                    codex_tail._RATE_LIMIT_THREAD.join(2)


if __name__ == '__main__':
    unittest.main()
