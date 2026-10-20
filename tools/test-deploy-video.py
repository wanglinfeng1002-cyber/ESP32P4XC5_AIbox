# -*- coding: utf-8 -*-
"""部署预检、恢复和播放验收的离线回归测试，不访问串口。"""
import contextlib
import hashlib
import importlib.util
import io
import itertools
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('deploy_video', ROOT/'tools/deploy-video.py')
deploy = importlib.util.module_from_spec(spec)
spec.loader.exec_module(deploy)
VIDEO = 'ysjf_480x480_30fps.avi'
FOUND = f'找到 MJPEG 视频：/sdcard/videos/{VIDEO}，480x480，300 帧，30.00 FPS'
ENTERED = '进入 MJPEG 硬件解码视频模式，跳过 LVGL'


def loop(number, frames=300):
    return f'MJPEG 视频循环 #{number}：显示={frames} 帧，耗时=10.00 秒，实际=30.00 FPS'


class SerialLog:
    def __init__(self, lines):
        self.lines = iter(lines)

    def __enter__(self):
        return self

    def __exit__(self, *args):
        pass

    def readline(self):
        return next(self.lines, '').encode('utf-8')

    def write(self, data):
        return len(data)

    def flush(self):
        pass

    def reset_input_buffer(self):
        pass


class PlaybackTests(unittest.TestCase):
    def verify(self, lines, expected=VIDEO):
        clock = itertools.count(0, 0.25)
        with patch.object(deploy.time, 'monotonic', side_effect=lambda: next(clock)), \
             contextlib.redirect_stdout(io.StringIO()):
            deploy.verify_playback(SerialLog(lines), expected, 10, io.StringIO())

    def test_complete_three_loops(self):
        self.verify([FOUND, ENTERED, loop(1), loop(2), loop(3)])

    def test_initial_boot_banner_is_allowed(self):
        self.verify(['ESP-ROM:esp32p4', 'rst:0x1', FOUND, ENTERED, loop(1), loop(2), loop(3)])

    def test_restart_does_not_accumulate_loops(self):
        with self.assertRaisesRegex(RuntimeError, '重启'):
            self.verify([FOUND, ENTERED, loop(1), 'ESP-ROM:esp32p4', FOUND, ENTERED, loop(1)])

    def test_duplicate_and_skipped_loop_numbers(self):
        for numbers in [(1, 1, 1), (1, 3, 4), (2, 3, 4)]:
            with self.subTest(numbers=numbers), self.assertRaisesRegex(RuntimeError, '不连续'):
                self.verify([FOUND, ENTERED, *(loop(n) for n in numbers)])

    def test_incomplete_frame_count(self):
        with self.assertRaisesRegex(RuntimeError, '帧数不完整'):
            self.verify([FOUND, ENTERED, loop(1, 299)])

    def test_wrong_selected_video(self):
        with self.assertRaisesRegex(RuntimeError, '指定视频'):
            self.verify([FOUND.replace(VIDEO, 'other.avi'), ENTERED, loop(1)])

    def test_missing_start_evidence(self):
        for lines in [[ENTERED, loop(1)], [FOUND, loop(1)]]:
            with self.subTest(lines=lines), self.assertRaises(RuntimeError):
                self.verify(lines)

    def test_restart_without_rom_banner(self):
        with self.assertRaisesRegex(RuntimeError, '重新启动'):
            self.verify([FOUND, ENTERED, loop(1), ENTERED])

    def test_fatal_messages(self):
        for message in ['回退 LVGL', 'Guru Meditation', 'panic', 'Brownout detector was triggered']:
            with self.subTest(message=message), self.assertRaises(RuntimeError):
                self.verify([FOUND, ENTERED, message])

    def test_monitor_timeout(self):
        with self.assertRaises(TimeoutError):
            self.verify([FOUND, ENTERED, loop(1)])

    def test_without_expected_name_still_requires_full_loops(self):
        self.verify([FOUND, ENTERED, loop(1), loop(2), loop(3)], expected=None)


class DeploymentTests(unittest.TestCase):
    def setUp(self):
        cache = ROOT/'.cache'
        cache.mkdir(exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(prefix='deploy-regression-', dir=cache)
        self.work = Path(self.temporary.name).resolve()
        self.addCleanup(self.cleanup_temporary)
        self.player = self.make_build('player')
        self.bridge = self.make_build('bridge')
        self.video = self.work/VIDEO
        self.video.write_bytes(b'video')

    def cleanup_temporary(self):
        assert self.work.is_relative_to((ROOT/'.cache').resolve())
        assert self.work.name.startswith('deploy-regression-')
        self.temporary.cleanup()

    def make_build(self, name):
        build = self.work/name
        build.mkdir()
        for binary in ['boot.bin', 'app.bin', 'partition.bin']:
            (build/binary).write_bytes(b'firmware')
        plan = {
            'write_flash_args': ['--flash-size', '16MB'],
            'flash_settings': {'flash_size': '16MB'},
            'extra_esptool_args': {'chip': 'esp32p4'},
            'flash_files': {'0x2000': 'boot.bin', '0x8000': 'partition.bin', '0x10000': 'app.bin'},
            'bootloader': {'offset': '0x2000', 'file': 'boot.bin'},
            'app': {'offset': '0x10000', 'file': 'app.bin'},
        }
        (build/'flasher_args.json').write_text(json.dumps(plan), encoding='utf-8')
        return build

    def argv(self, *extra):
        return ['deploy-video.py', str(self.video), '--player-build', str(self.player),
                '--bridge-build', str(self.bridge), *extra]

    def image(self, chip, filename):
        return SimpleNamespace(min_rev_full=300, max_rev_full=399)

    def test_valid_preflight(self):
        with patch.object(deploy, 'LoadFirmwareImage', side_effect=self.image):
            player, bridge = deploy.validate_builds(self.player, self.bridge)
        self.assertEqual(player['flash_files'], bridge['flash_files'])

    def test_missing_player_binary_stops_before_hardware_access(self):
        # 仅移走本测试刚创建的文件，验证首次烧录前已完整预检恢复固件。
        (self.player/'app.bin').rename(self.player/'missing.bin')
        with patch.object(sys, 'argv', self.argv()), \
             patch.object(deploy, 'flash') as flash, patch.object(deploy, 'open_port') as serial:
            with self.assertRaisesRegex(ValueError, '不存在'):
                deploy.main()
        flash.assert_not_called()
        serial.assert_not_called()

    def test_incompatible_revisions(self):
        def image(chip, filename):
            old = Path(filename).parent == self.player
            return SimpleNamespace(min_rev_full=100 if old else 300, max_rev_full=199 if old else 399)
        with patch.object(deploy, 'LoadFirmwareImage', side_effect=image), \
             self.assertRaisesRegex(ValueError, '芯片版本不兼容'):
            deploy.validate_builds(self.player, self.bridge)

    def test_incompatible_bootloader_and_app(self):
        def image(chip, filename):
            old = Path(filename).name == 'boot.bin'
            return SimpleNamespace(min_rev_full=100 if old else 300, max_rev_full=199 if old else 399)
        with patch.object(deploy, 'LoadFirmwareImage', side_effect=image), \
             self.assertRaisesRegex(ValueError, 'Bootloader'):
            deploy.load_flash_plan(self.player)

    def test_streaming_digest(self):
        self.video.write_bytes(b'data'*300000)
        with patch.object(Path, 'read_bytes', side_effect=AssertionError('禁止整文件读取')):
            self.assertEqual(deploy.file_sha256(self.video), hashlib.sha256(b'data'*300000).hexdigest())

    def run_upload_failure(self, flash_error=None):
        with patch.object(sys, 'argv', self.argv('--bridge-running')), \
             patch.object(deploy, 'LoadFirmwareImage', side_effect=self.image), \
             patch.object(deploy, 'open_port', return_value=SerialLog(['BRIDGE_READY'])), \
             patch.object(deploy.time, 'sleep'), \
             patch.object(deploy, 'upload', side_effect=RuntimeError('上传中断')), \
             patch.object(deploy, 'flash', side_effect=flash_error) as flash:
            with self.assertRaises(RuntimeError) as error:
                deploy.main()
            flash.assert_called_once()
            self.assertEqual(flash.call_args.args[0], self.player)
            return str(error.exception)

    def test_upload_failure_restores_player(self):
        self.assertIn('上传中断', self.run_upload_failure())

    def test_restore_failure_preserves_both_errors(self):
        message = self.run_upload_failure(RuntimeError('恢复失败'))
        self.assertIn('上传中断', message)
        self.assertIn('恢复失败', message)


if __name__ == '__main__':
    unittest.main()
