#!/usr/bin/env python3
"""Codex 宠物屏图形上位机.

目标:
- 自动识别 ESP32-P4 固件暴露的 USB CDC 设备 (VID:PID=303A:4001)
- 一键同步 Token 累计和剩余额度
- 持续跟踪 Codex 会话 jsonl, 把消息推送到屏幕
"""

from __future__ import annotations

import argparse
import json
import logging
import os
import queue
import shutil
import socket
import subprocess
import sys
import threading
import time
import tkinter as tk
import traceback
from pathlib import Path
from logging.handlers import RotatingFileHandler
from tkinter import messagebox, scrolledtext, ttk

import codex_tail

SERIAL_EXCEPTION = getattr(codex_tail.serial, "SerialException", OSError)

APP_NAME = "Codex 宠物屏上位机"
SERVICE_NAME = "CodexPetHost"
LAUNCH_AGENT_ID = "com.sila.codexpet.host"
CONFIG_PATH = Path.home() / ".codex_pet_host.json"
HOST_STATE_DIR = Path.home() / ".codex_pet_host"
HOST_BIN_DIR = HOST_STATE_DIR / "bin"
HOST_INSTALLED_EXE = HOST_BIN_DIR / (
    "CodexPetHost.exe" if sys.platform.startswith("win") else "CodexPetHost"
)
HOST_LOG_DIR = HOST_STATE_DIR / "logs"
HOST_LOG_PATH = HOST_LOG_DIR / "host.log"
HOST_LOG_MAX_BYTES = 8 * 1024 * 1024
HOST_LOG_BACKUP_COUNT = 3
# 最近一次见到的设备 boot_id 落盘: 上位机自身重启后再次收到同一 boot_id 的
# hello 时不能再补发, 否则设备端未清空的消息中心会追加重复卡片。
LAST_BOOT_ID_PATH = HOST_STATE_DIR / "last_boot_id"
PM2_ECOSYSTEM_PATH = HOST_STATE_DIR / "codex_pet_host.pm2.config.cjs"
PM2_WINDOWS_RESURRECT = HOST_STATE_DIR / "codex_pet_pm2_resurrect.cmd"
PM2_WINDOWS_RESURRECT_VBS = HOST_STATE_DIR / "codex_pet_pm2_resurrect.vbs"
PM2_MACOS_RESURRECT = HOST_STATE_DIR / "codex_pet_pm2_resurrect.sh"
HKCU_RUN_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"
HKCU_RUN_VALUE = "CodexPetHost"
INSTANCE_LOCK_PATH = HOST_STATE_DIR / "codex_host.lock"
INSTANCE_LOCK_HOST = "127.0.0.1"
INSTANCE_LOCK_PORT = 40321
AGENT_DEDUPE_SECONDS = 10 * 60
AGENT_DEDUPE_LIMIT = 128
AVATAR_CHECK_INTERVAL_SECONDS = 0.5
# 设备重启后补发的最近回复条数。是否"重启"由 hello 里的 boot_id 判断:
# 固件每次上电随机生成, 只在它变化时补发, 单纯重新打开串口不会重放。
DEFAULT_HELLO_REPLAY_COUNT = 3

DEFAULT_CONFIG = {
    "port": "",
    "baud": 115200,
    "avatar_id": "codex",
    "replay_last": 0,
    "token_refresh_seconds": 30,
    "sync_token_on_start": True,
    "replay_on_start": False,
    "replay_on_hello": True,
    "hello_replay_count": DEFAULT_HELLO_REPLAY_COUNT,
    "typewriter_enabled": False,
    "typewriter_step": 14,
    "typewriter_delay_ms": 45,
    "heartbeat_seconds": 5,
}


def load_last_boot_id() -> int | None:
    try:
        return int(LAST_BOOT_ID_PATH.read_text(encoding="utf-8").strip(), 0)
    except (OSError, ValueError):
        return None


def save_last_boot_id(boot_id: int) -> None:
    try:
        HOST_STATE_DIR.mkdir(parents=True, exist_ok=True)
        LAST_BOOT_ID_PATH.write_text(f"{boot_id:#010x}\n", encoding="utf-8")
    except OSError as exc:
        codex_tail.LOG.warning("boot_id 落盘失败: %s", exc)


def is_frozen() -> bool:
    """True 表示当前在 PyInstaller / cx_Freeze 打包后的 exe 里运行."""
    return bool(getattr(sys, "frozen", False))


def bundle_root() -> Path:
    """资源文件根目录:
       - 打包后: PyInstaller 临时解压目录 _MEIPASS (--add-data 投放点)
       - 源码运行: 仓库根目录
    """
    if is_frozen():
        meipass = getattr(sys, "_MEIPASS", None)
        if meipass:
            return Path(meipass)
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parents[1]


def tool_root() -> Path:
    """源码模式下的仓库根目录; 打包后退回 exe 所在目录 (config/log 仍走 home)."""
    if is_frozen():
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parents[1]


def host_script_path() -> Path:
    """源码模式下的脚本路径; 打包后无意义, 应改走 host_executable()."""
    return Path(__file__).resolve()


def host_python_path(windowed: bool = False) -> Path:
    # venv 的 Python 通常是符号链接，解析到系统解释器会丢失虚拟环境依赖。
    exe = Path(sys.executable).absolute()
    if windowed and sys.platform.startswith("win"):
        candidate = exe.with_name("pythonw.exe")
        if candidate.exists():
            return candidate
    return exe


def host_executable() -> tuple[Path, list[str]]:
    """返回拉起后台所需的 (可执行程序, 前置参数).
       打包后: (exe 自身, []), 直接拼 --headless 即可启动后台
       源码模式: (pythonw, [script_path])
    """
    if is_frozen():
        return Path(sys.executable).resolve(), []
    python = host_python_path(windowed=sys.platform.startswith("win"))
    return python, [str(host_script_path())]


def installable_host_executable() -> Path | None:
    """打包版安装时复制自身到用户目录，避免后台服务依赖下载目录里的安装包。"""
    if not is_frozen():
        return None
    source = Path(sys.executable).resolve()
    target = HOST_INSTALLED_EXE.resolve()
    if source == target:
        return target
    HOST_BIN_DIR.mkdir(parents=True, exist_ok=True)
    temp_target = target.with_name(f"{target.stem}.new{target.suffix}")
    try:
        temp_target.unlink()
    except FileNotFoundError:
        pass
    shutil.copy2(source, temp_target)
    os.replace(temp_target, target)
    return target


def independent_child_env(base: dict | None = None) -> dict:
    """拉起会独立存活的后台进程时使用的环境.

    PyInstaller 6.9+ 的 onefile 子进程默认会复用父进程的 _MEI 解压目录。
    安装器启动 PM2/后台服务后会立刻退出，因此必须显式要求新实例独立解压，
    否则安装器清理临时目录时可能弹出 Failed to remove temporary directory。
    """
    env = dict(os.environ if base is None else base)
    env.setdefault("PYTHONUTF8", "1")
    if is_frozen():
        env["PYINSTALLER_RESET_ENVIRONMENT"] = "1"
    return env


def format_cmd_for_log(args: list[str]) -> str:
    return " ".join(f'"{arg}"' if " " in arg else arg for arg in args)


def load_config() -> dict:
    if not CONFIG_PATH.exists():
        return dict(DEFAULT_CONFIG)
    try:
        data = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        return dict(DEFAULT_CONFIG)
    cfg = dict(DEFAULT_CONFIG)
    cfg.update({k: data[k] for k in DEFAULT_CONFIG if k in data})
    return cfg


def save_config(config: dict) -> None:
    try:
        CONFIG_PATH.write_text(
            json.dumps(config, ensure_ascii=False, indent=2),
            encoding="utf-8",
        )
    except OSError as exc:
        codex_tail.LOG.warning("保存上位机配置失败 %s: %s", CONFIG_PATH, exc)


def merge_ui_config(base: dict, overrides: dict) -> dict:
    """界面只覆盖它有控件的键; 其余 (replay_on_hello / heartbeat_seconds 等
    用户手改的项) 必须原样保留, 否则关窗口一次就被抹回默认值。"""
    merged = dict(DEFAULT_CONFIG)
    merged.update(base)
    merged.update(overrides)
    return merged


class SingleInstanceLock:
    """限制上位机只运行一个实例，避免重复抢占 USB CDC。"""

    def __init__(self) -> None:
        self.lock_file = None
        self.sock: socket.socket | None = None

    def acquire(self) -> bool:
        if not self.acquire_file_lock():
            return False
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        # SO_REUSEADDR: 上一个进程刚 taskkill 时, OS 还会让端口处于 TIME_WAIT 几秒;
        # 没有这一行, 新进程立刻 bind 会失败 → 进程退出 → PM2 重启 → 又失败, 死循环.
        try:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        except OSError:
            pass
        try:
            sock.bind((INSTANCE_LOCK_HOST, INSTANCE_LOCK_PORT))
            sock.listen(1)
        except OSError:
            sock.close()
            self.release_file_lock()
            return False
        self.sock = sock
        return True

    def release(self) -> None:
        if self.sock is not None:
            self.sock.close()
            self.sock = None
        self.release_file_lock()

    def acquire_file_lock(self) -> bool:
        HOST_STATE_DIR.mkdir(parents=True, exist_ok=True)
        lock_file = INSTANCE_LOCK_PATH.open("a+", encoding="utf-8")
        try:
            lock_file.seek(0)
            if sys.platform.startswith("win"):
                import msvcrt

                msvcrt.locking(lock_file.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            lock_file.close()
            return False

        lock_file.seek(0)
        lock_file.truncate()
        lock_file.write(str(os.getpid()))
        lock_file.flush()
        self.lock_file = lock_file
        return True

    def release_file_lock(self) -> None:
        if self.lock_file is None:
            return
        try:
            self.lock_file.seek(0)
            if sys.platform.startswith("win"):
                import msvcrt

                msvcrt.locking(self.lock_file.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                import fcntl

                fcntl.flock(self.lock_file.fileno(), fcntl.LOCK_UN)
        except OSError:
            pass
        self.lock_file.close()
        self.lock_file = None


def show_single_instance_notice() -> None:
    msg = "Codex 宠物屏上位机已经在运行，请先关闭旧窗口或后台进程后再启动。"
    try:
        root = tk.Tk()
        root.withdraw()
        messagebox.showinfo(APP_NAME, msg)
        root.destroy()
    except tk.TclError:
        print(msg, file=sys.stderr)


def acquire_single_instance(*, show_notice: bool) -> SingleInstanceLock | None:
    lock = SingleInstanceLock()
    if lock.acquire():
        return lock
    if show_notice:
        show_single_instance_notice()
    else:
        print("Codex 宠物屏上位机已经在运行，当前实例退出。", file=sys.stderr)
    return None


def all_serial_ports() -> list:
    if codex_tail.serial is None:
        return []
    from serial.tools import list_ports

    return list(list_ports.comports())


def is_codex_port(port) -> bool:
    return port.vid == codex_tail.CODEX_USB_VID and port.pid == codex_tail.CODEX_USB_PID


def port_label(port) -> str:
    vidpid = ""
    if port.vid is not None and port.pid is not None:
        vidpid = f" {port.vid:04X}:{port.pid:04X}"
    role = "Codex USB" if is_codex_port(port) else "串口"
    desc = port.description or role
    return f"{port.device} - {role} - {desc}{vidpid}"


def collect_latest_events(limit: int) -> list[dict]:
    latest = codex_tail.latest_session_file()
    if latest is None or limit <= 0:
        return []

    events: list[dict] = []
    project_meta = codex_tail.session_project_meta(latest)
    with latest.open("rb") as f:
        for line in f:
            if not line.strip():
                continue
            try:
                raw = json.loads(line.decode("utf-8", "replace"))
            except json.JSONDecodeError:
                continue
            ev = (codex_tail.parse_event(raw, project_meta) or
                  codex_tail.parse_response_item(raw, project_meta))
            if ev:
                events.append(ev)
    return events[-limit:]


def normalize_agent_text(event: dict) -> str:
    return " ".join(str(event.get("text") or "").split())


def agent_message_fingerprint(event: dict) -> tuple[str, str] | None:
    if event.get("type") != "agent_message":
        return None
    text = normalize_agent_text(event)
    if not text:
        return None
    project = str(event.get("project") or "")
    return project, f"{codex_tail.stable_hash(text):08x}"


def dedupe_agent_messages(events: list[dict]) -> list[dict]:
    """去掉 JSONL 双通道里项目和正文完全相同的助手消息."""
    seen: set[tuple[str, str]] = set()
    result: list[dict] = []
    for event in events:
        key = agent_message_fingerprint(event)
        if key is None:
            result.append(event)
            continue
        if key in seen:
            continue
        seen.add(key)
        result.append(event)
    return result


def collect_latest_agent_messages(limit: int) -> list[dict]:
    return [ev for ev in dedupe_agent_messages(collect_latest_events(500))
            if ev.get("type") == "agent_message"][-limit:]


class HostConnectionLost(RuntimeError):
    """串口短暂断开；worker 保持运行并等待设备重新枚举。"""


def desktop_backend():
    """按平台返回 Desktop 自动化模块: Windows=codex_desktop_ui (UI Automation),
    macOS=codex_desktop_mac (Accessibility API); 其它平台或缺依赖返回 None。
    两个模块对外接口一致 (available/DesktopPicker/apply_dictation/diagnose)。"""
    # 必须是静态 import 语句: PyInstaller 只收集静态分析到的模块, 动态
    # __import__ 会导致冻结包里没有该模块, 上位机静默退化成只写 config。
    try:
        if sys.platform.startswith("win"):
            import codex_desktop_ui as module
        elif sys.platform == "darwin":
            import codex_desktop_mac as module
        else:
            return None
    except ImportError:
        return None
    return module if module.available() else None


class HostWorker(threading.Thread):
    def __init__(
        self,
        config: dict,
        ui_events: queue.Queue,
        commands: queue.Queue,
        stop_event: threading.Event,
    ) -> None:
        super().__init__(daemon=True)
        self.config = config
        self.ui_events = ui_events
        self.commands = commands
        self.stop_event = stop_event
        self.current: Path | None = None
        self.current_project: str | None = None
        self.current_project_meta: dict | None = None
        self.pos = 0
        self.positions: dict[Path, int] = {}
        self.last_wait_log = 0.0
        self.last_token_sync = 0.0
        self.last_avatar_check = 0.0
        self.last_avatar_id: str | None = None
        self.last_avatar_asset_key: tuple | None = None
        self.ever_connected = False
        self.last_retry_port = ""
        self.recent_agent_keys: dict[tuple[str, str], float] = {}
        self.last_token_key: tuple | None = None
        self.last_session_scan = 0.0
        self.cached_sessions: list[Path] = []
        self.last_avatar_failure_key: tuple[str, tuple | None] | None = None
        self.last_avatar_retry_after = 0.0
        self.last_heartbeat = 0.0
        self.connected_at = 0.0
        self.last_hello_log = 0.0
        self.last_boot_id: int | None = load_last_boot_id()
        self.last_status_key: tuple[str, str, str] | None = None
        self.last_status_sent_at = 0.0
        self.last_access_hint_at = 0.0
        self.last_session_log_key: tuple | None = None

    def emit(self, kind: str, value: object = None) -> None:
        self.ui_events.put((kind, value))

    def log(self, text: str) -> None:
        self.emit("log", text)

    def agent_message_key(self, event: dict) -> tuple[str, str] | None:
        return agent_message_fingerprint(event)

    def prune_agent_keys(self) -> None:
        now = time.time()
        cutoff = now - AGENT_DEDUPE_SECONDS
        for key, seen_at in list(self.recent_agent_keys.items()):
            if seen_at < cutoff:
                self.recent_agent_keys.pop(key, None)
        overflow = len(self.recent_agent_keys) - AGENT_DEDUPE_LIMIT
        if overflow > 0:
            oldest = sorted(
                self.recent_agent_keys.items(),
                key=lambda item: item[1],
            )[:overflow]
            for key, _ in oldest:
                self.recent_agent_keys.pop(key, None)

    def should_skip_duplicate(self, event: dict) -> bool:
        key = self.agent_message_key(event)
        if key is None:
            return False
        self.prune_agent_keys()
        if key in self.recent_agent_keys:
            self.log(f"跳过重复回复: {event.get('project') or 'Codex'}")
            return True
        return False

    def remember_agent_message(self, event: dict) -> None:
        key = self.agent_message_key(event)
        if key is None:
            return
        self.recent_agent_keys[key] = time.time()
        self.prune_agent_keys()

    def token_event_key(self, event: dict) -> tuple:
        return codex_tail.token_event_key(event)

    def token_snapshot_from_event(self, event: dict) -> dict:
        snapshot = {
            "type": "token_count",
            **{key: event[key] for key in codex_tail.USAGE_FIELDS if key in event},
        }
        for key in ("time", "project", "project_icon", "project_color", "v"):
            if key in event:
                snapshot[key] = event[key]
        return snapshot

    def safe_send(self, ser, event: dict, *, dedupe: bool = True) -> bool:
        event = codex_tail.ensure_time(event)
        if dedupe and self.should_skip_duplicate(event):
            return True
        event_type = str(event.get("type") or "")
        # 每条协议 JSON 仍会携带用量快照，但普通消息使用 codex_tail 的 TTL 缓存。
        # 如果这里强制刷新，会在工具调用密集时反复扫 session 并读取 state_5.sqlite。
        force_usage = event_type == "token_count"
        try:
            sent_event = codex_tail.send(
                ser,
                event,
                echo=False,
                force_usage=force_usage,
            )
        except (SERIAL_EXCEPTION, OSError) as exc:
            raise HostConnectionLost(f"串口发送失败: {exc}") from exc
        except Exception:
            self.log("发送事件时发生程序异常:\n" + traceback.format_exc())
            raise
        if dedupe:
            self.remember_agent_message(sent_event)
        if codex_tail.event_has_usage_snapshot(sent_event):
            token_key = self.token_event_key(sent_event)
            if token_key != self.last_token_key:
                self.emit("token", self.token_snapshot_from_event(sent_event))
            self.last_token_key = token_key
            self.last_token_sync = time.time()
        kind = "消息" if sent_event.get("type") == "agent_message" else "状态"
        if sent_event.get("type") == "session_status":
            key = (str(sent_event.get("model") or ""), str(sent_event.get("effort") or ""),
                   str(sent_event.get("config_effort") or ""), sent_event.get("fast"))
            if key != self.last_session_log_key:
                self.last_session_log_key = key
                self.log("发送会话状态 model={} effort={} config_effort={} fast={}".format(*key))
            return True
        if sent_event.get("type") in {"ping", "reasoning", "function_call",
                                      "tool_result", "bubble"}:
            return True
        self.log(f"发送{kind} " + codex_tail.event_log_summary(sent_event))
        return True

    def heartbeat_interval(self) -> float:
        try:
            value = float(self.config.get("heartbeat_seconds") or 5)
        except (TypeError, ValueError):
            value = 5.0
        return max(2.0, value)

    def drain_device_events(self, ser) -> None:
        """读取板端主动上报的短事件, 特别是设备重启后的 hello."""
        while not self.stop_event.is_set():
            try:
                waiting = int(getattr(ser, "in_waiting", 0) or 0)
            except (SERIAL_EXCEPTION, OSError) as exc:
                raise HostConnectionLost(f"串口读取失败: {exc}") from exc
            if waiting <= 0:
                return
            try:
                raw = ser.readline()
            except (SERIAL_EXCEPTION, OSError) as exc:
                raise HostConnectionLost(f"串口读取失败: {exc}") from exc
            if not raw:
                return
            try:
                event = json.loads(raw.decode("utf-8", "replace").strip())
            except json.JSONDecodeError:
                continue

            event_type = str(event.get("type") or "")
            if event_type == "hello":
                self.handle_hello(ser, event)
            elif event_type == "set_effort":
                self.handle_set_effort(ser, event)
            elif event_type == "set_fast":
                self.handle_set_fast(ser, event)
            elif event_type == "set_dictation":
                self.handle_set_dictation(ser, event)
            elif event_type == "version_mismatch":
                self.log("收到设备事件 " + json.dumps(event, ensure_ascii=False))

    def handle_hello(self, ser, event: dict) -> None:
        """设备 hello: 打开串口时 open_codex_serial 已读走第一条, 运行中 DTR 翻转
        会再收到; 两条路径都走这里, 记录固件版本、推会话快照、按 boot_id 补发。"""
        now = time.time()
        if now - self.last_hello_log >= 30.0:
            self.log(f"收到设备 hello: v={event.get('v')} fw={event.get('fw_ver')} "
                     f"boot_id={int(event.get('boot_id') or 0):#010x}")
            self.last_hello_log = now
        if int(event.get("v") or 0) != codex_tail.PROTOCOL_VERSION:
            self.log(
                f"协议版本不匹配: PC={codex_tail.PROTOCOL_VERSION}, 设备={event.get('v')}"
            )
        self.push_session_snapshot(ser)
        boot_id = event.get("boot_id")
        if isinstance(boot_id, int) and boot_id != self.last_boot_id:
            rebooted = self.last_boot_id is not None
            self.last_boot_id = boot_id
            save_last_boot_id(boot_id)
            if rebooted:
                self.log(f"设备已重启 (boot_id={boot_id:#010x}), 补发最近回复")
            self.replay_after_hello(ser)

    def heartbeat(self, ser) -> None:
        self.drain_device_events(ser)
        now = time.time()
        if now - self.last_heartbeat < self.heartbeat_interval():
            return
        self.safe_send(ser, {"type": "ping"}, dedupe=False)
        self.last_heartbeat = now
        self.sync_config_mirror(ser)

    def push_session_snapshot(self, ser) -> None:
        """设备刚上电/重新枚举时它的会话状态行是空的; 把跟踪器当前状态(会话或
        config 兜底)立刻推一次, 不必等下一条 turn_context 或 config 变化。"""
        tracker = codex_tail.SESSION_STATUS
        tracker.refresh_from_config()
        if not tracker.has_display_state():
            return
        status = tracker.snapshot(
            self.current_project_meta,
            time_label=codex_tail.event_time_label(None),
            event_id=f"hello-snapshot-{int(time.time() * 1000):x}")
        self.dispatch_event(ser, status)

    def sync_config_mirror(self, ser) -> None:
        """Desktop 改倍速/默认强度会写 config.toml; 每次心跳镜像到屏幕。"""
        tracker = codex_tail.SESSION_STATUS
        if not tracker.refresh_from_config():
            return
        # 还没有任何可显示状态时不推, 否则这条会把屏幕上的模型标签刷成 "--"
        if not tracker.has_display_state():
            return
        status = tracker.snapshot(
            self.current_project_meta,
            time_label=codex_tail.event_time_label(None),
            event_id=f"config-mirror-{int(time.time() * 1000):x}")
        self.dispatch_event(ser, status)

    def handle_set_fast(self, ser, event: dict) -> None:
        """屏幕触摸切换倍速: 写 config.toml service_tier 后回 fast_set 应答。"""
        on = bool(event.get("on"))
        previous = codex_tail.read_codex_config_top().get("service_tier")
        try:
            codex_tail.set_codex_fast_mode(on)
        except OSError as exc:
            self.log(f"倍速切换失败: {exc}")
            reply = {"type": "fast_set", "ok": False, "on": on, "error": str(exc)}
        else:
            desktop = self.drive_desktop("fast", on)
            self.log(f"倍速已写入 config.toml: {'priority' if on else 'default'}，Desktop: {desktop}")
            ok = desktop not in {"failed", "unsupported"}
            if not ok:
                try:
                    codex_tail.restore_codex_config_value("service_tier", previous)
                    self.log("Desktop 未完成倍速切换，已恢复原配置")
                except OSError as exc:
                    self.log(f"倍速配置回滚失败: {exc}")
            reply = {"type": "fast_set", "ok": ok, "on": on,
                     "desktop": desktop == "synced",
                     "error": "" if ok else "Desktop 加速开关未能切换"}
        try:
            codex_tail.write_control_event(ser, reply)
        except (SERIAL_EXCEPTION, OSError) as exc:
            raise HostConnectionLost(f"串口发送失败: {exc}") from exc

    def sync_token(self, ser, *, force: bool = False) -> None:
        event = codex_tail.latest_token_event(project_meta=self.current_project_meta)
        token_key = self.token_event_key(event)
        if not force and token_key == self.last_token_key:
            self.last_token_sync = time.time()
            return
        if self.safe_send(ser, event):
            self.last_token_key = token_key
            self.last_token_sync = time.time()

    def sync_token_periodic(self, ser) -> None:
        interval = max(5, int(self.config.get("token_refresh_seconds") or 30))
        if time.time() - self.last_token_sync >= interval:
            # 周期同步用于校准屏幕上的累计值和剩余额度，即使数值看似相同也要重发。
            self.sync_token(ser, force=True)

    def desired_avatar_id(self, avatar_id: str | None = None) -> str:
        if avatar_id:
            return codex_tail.available_avatar_or_codex(avatar_id)
        codex_avatar = codex_tail.selected_avatar_from_codex_config()
        if codex_avatar:
            # Codex 客户端设置是自动同步的唯一信息源；上位机配置只用于
            # 客户端尚未写入选择时的兼容回退，避免旧的第三方形象锁死后续切换。
            return codex_tail.available_avatar_or_codex(codex_avatar)
        host_avatar = codex_tail.normalize_avatar_id(
            str(self.config.get("avatar_id") or "")
        )
        return codex_tail.available_avatar_or_codex(host_avatar or "codex")

    def sync_avatar(self, ser, avatar_id: str | None = None, *, force: bool = False) -> None:
        avatar = self.desired_avatar_id(avatar_id)
        try:
            package = codex_tail.pet_package_info(avatar)
        except (OSError, ValueError) as exc:
            asset_key = ("invalid", str(exc))
            failure_key = (avatar, asset_key)
            if failure_key != self.last_avatar_failure_key:
                self.log(f"宠物素材包无效: {exc}")
            self.last_avatar_failure_key = failure_key
            self.last_avatar_retry_after = time.time() + 30.0
            return
        # 必须与 sync_pet_avatar_asset 返回的键同源, 否则内置形象永远"未同步"
        asset_key = codex_tail.pet_asset_key(avatar, package)
        failure_key = (avatar, asset_key)
        if (not force and self.last_avatar_failure_key == failure_key and
                time.time() < self.last_avatar_retry_after):
            return
        if (not force and avatar == self.last_avatar_id and
                asset_key == self.last_avatar_asset_key):
            return
        if package and package.get("source") == "custom":
            self.log(
                f"检查设备素材: {codex_tail.pet_display_name(avatar)} "
                f"{package['size'] / 1024:.1f} KiB"
            )
        elif package:
            self.log(f"直接切换固件内置形象: {codex_tail.pet_display_name(avatar)}")
        try:
            avatar, synced_key, uploaded = codex_tail.sync_pet_avatar_asset(
                ser, avatar, force=force
            )
        except (SERIAL_EXCEPTION, OSError) as exc:
            raise HostConnectionLost(f"宠物素材同步失败: {exc}") from exc
        except (ValueError, RuntimeError) as exc:
            self.log(f"宠物素材同步失败: {exc}")
            self.last_avatar_failure_key = failure_key
            self.last_avatar_retry_after = time.time() + 30.0
            return
        self.last_avatar_failure_key = None
        self.last_avatar_retry_after = 0.0
        self.last_avatar_id = avatar
        self.last_avatar_asset_key = synced_key
        self.config["avatar_id"] = avatar
        save_config(self.config)
        action = "已上传并切换" if uploaded else "已确认并切换"
        self.log(f"宠物形象{action}: {codex_tail.pet_display_name(avatar)}")

    def sync_avatar_periodic(self, ser) -> None:
        if time.time() - self.last_avatar_check < AVATAR_CHECK_INTERVAL_SECONDS:
            return
        self.last_avatar_check = time.time()
        self.sync_avatar(ser)

    def recent_sessions_cached(self) -> list[Path]:
        """缓存递归 session 扫描；已监听文件仍会在 poll_session_once 中高频检查增量。"""
        now = time.time()
        if now - self.last_session_scan < 3.0:
            return self.cached_sessions
        self.cached_sessions = codex_tail.recent_session_files()
        self.last_session_scan = now
        return self.cached_sessions

    def replay_after_hello(self, ser) -> None:
        """设备 boot_id 变化(刚上电/重启, 消息中心已清空)时补发最近回复。

        重启后设备端消息中心是空的, 但上位机的去重缓存仍记着这些消息, 直接
        replay 会被 should_skip_duplicate 跳过; 因此先清空去重缓存再补发。"""
        if not self.config.get("replay_on_hello", True):
            return
        count = max(1, int(self.config.get("hello_replay_count")
                           or DEFAULT_HELLO_REPLAY_COUNT))
        # 设备端已清空, 解除去重以便这些消息重新入消息中心
        self.recent_agent_keys.clear()
        self.replay_events(ser, count)

    @staticmethod
    def backend_last_error(backend) -> str:
        fn = getattr(backend, "last_error", None)
        if fn is None:
            return ""
        try:
            return str(fn() or "")
        except Exception as exc:
            return f"读取后端错误失败: {type(exc).__name__}"

    def log_desktop_access_hint(self, backend) -> None:
        """后端说明自己为何连不上 Desktop (典型: macOS 未授予辅助功能)。
        原因每分钟最多提示一次, 避免每次触摸都刷屏。"""
        hint_fn = getattr(backend, "access_hint", None)
        if hint_fn is None:
            return
        try:
            hint = str(hint_fn() or "")
        except Exception as exc:
            hint = f"读取 Desktop 访问状态失败: {type(exc).__name__}: {exc}"
        if not hint:
            return
        now = time.time()
        if now - self.last_access_hint_at < 60.0:
            return
        self.last_access_hint_at = now
        self.log(hint)

    def drive_desktop(self, what: str, value) -> str:
        """用 UI 自动化把切换真正作用到 Codex Desktop 正在开的窗口 (仅 Windows)。

        Desktop 不监视 config.toml, 只有它自己的选择器变了下一条消息才会用新值。
        返回四态: "synced" 选择器已改; "failed" Desktop 在运行但没改成;
        "unsupported" 平台暂不支持实时控制; "absent" Desktop 没运行，此时只写
        config 是合理结果。"""
        backend = desktop_backend()
        if backend is None:
            self.log("当前平台没有可用的 Desktop 自动化后端, 只写 config")
            return "absent"
        started = time.time()
        try:
            picker = backend.DesktopPicker()
            if not picker.connect():
                if backend.desktop_process_running():
                    self.log("Desktop 正在运行但窗口不可访问: "
                             + (getattr(picker, "last_error", "") or "未知原因"))
                    self.log_desktop_access_hint(backend)
                    return "failed"
                self.log("Desktop 未运行, 只写 config")
                return "absent"
            if what == "effort":
                ok = picker.set_effort(str(value))
            else:
                ok = picker.set_fast(bool(value))
        except Exception as exc:  # pywinauto/COM 的异常种类很杂, 一律兜住
            self.log(f"Desktop 自动化异常 ({what}): {type(exc).__name__}: {str(exc)[:120]}")
            return "failed"
        reason = "" if ok else (getattr(picker, "last_error", "") or "")
        self.log(f"Desktop 自动化 {what}={value}: {'成功' if ok else '失败'} ({time.time() - started:.1f}s)"
                 + (f" 原因: {reason}" if reason else ""))
        return "synced" if ok else "failed"

    def handle_set_dictation(self, ser, event: dict) -> None:
        """屏幕点 logo: 让 Desktop 开始听写 / 转录并发送 (仅 UI 自动化, 无 config 兜底)。"""
        action = str(event.get("action") or "toggle")
        ok, on = False, None
        try:
            backend = desktop_backend()
            if backend is not None:
                started = time.time()
                ok, on = backend.apply_dictation(action)
                reason = "" if ok else str(self.backend_last_error(backend))
                self.log(f"Desktop 听写 {action}: {'成功' if ok else '失败'} on={on} ({time.time() - started:.1f}s)"
                         + (f" 原因: {reason}" if reason else ""))
                if not ok:
                    self.log_desktop_access_hint(backend)
            else:
                self.log("Desktop 听写: 当前系统不支持 UI 自动化")
        except Exception as exc:
            self.log(f"Desktop 听写异常: {type(exc).__name__}: {str(exc)[:120]}")
        reply = {"type": "dictation_set", "ok": bool(ok),
                 "on": bool(on) if on is not None else False,
                 "error": "" if ok else "Desktop 未响应"}
        try:
            codex_tail.write_control_event(ser, reply)
        except (SERIAL_EXCEPTION, OSError) as exc:
            raise HostConnectionLost(f"串口发送失败: {exc}") from exc

    def handle_set_effort(self, ser, event: dict) -> None:
        """屏幕触摸切换推理强度: 写 config.toml 后回 effort_set 应答。

        只改默认值, 对之后新开的会话/新一轮生效; 当前正在跑的 turn 不受影响。"""
        requested = str(event.get("effort") or "")
        previous = codex_tail.read_codex_config_top().get("model_reasoning_effort")
        try:
            effort = codex_tail.set_codex_reasoning_effort(requested)
        except (ValueError, OSError) as exc:
            self.log(f"推理强度切换失败 ({requested}): {exc}")
            reply = {"type": "effort_set", "ok": False,
                     "effort": requested, "error": str(exc)}
        else:
            desktop = self.drive_desktop("effort", effort)
            self.log(f"推理强度已写入 config.toml: {effort}，Desktop: {desktop}")
            ok = desktop not in {"failed", "unsupported"}
            if not ok:
                try:
                    codex_tail.restore_codex_config_value(
                        "model_reasoning_effort", previous)
                    self.log("Desktop 未完成强度切换，已恢复原配置")
                except OSError as exc:
                    self.log(f"强度配置回滚失败: {exc}")
            reply = {"type": "effort_set", "ok": ok, "effort": effort,
                     "desktop": desktop == "synced",
                     "error": "" if ok else "Desktop 选择器未能切换"}
        try:
            codex_tail.write_control_event(ser, reply)
        except (SERIAL_EXCEPTION, OSError) as exc:
            raise HostConnectionLost(f"串口发送失败: {exc}") from exc

    def replay_events(self, ser, count: int) -> None:
        events = collect_latest_agent_messages(count)
        if not events:
            self.log("没有可回放的 Codex 正文回复")
            return
        self.log(f"回放最新 {len(events)} 条 Codex 回复")
        for event in events:
            if self.stop_event.is_set():
                return
            # 回放也走打字机, 让历史消息有同样的视觉效果; safe_send 内部 dedupe 会跳过历史重复
            if not self.dispatch_event(ser, event):
                return
            time.sleep(0.25)

    def drain_commands(self, ser) -> None:
        while True:
            try:
                command, value = self.commands.get_nowait()
            except queue.Empty:
                return
            if command == "sync_token":
                self.sync_token(ser, force=True)
            elif command == "avatar":
                self.sync_avatar(ser, str(value or "codex"), force=True)
            elif command == "test":
                self.safe_send(
                    ser,
                    {"type": "agent_message", "text": "上位机测试消息已发送"},
                )
            elif command == "replay":
                self.replay_events(ser, int(value or 0))

    def poll_session_once(self, ser) -> None:
        sessions = self.recent_sessions_cached()
        if not sessions:
            now = time.time()
            if now - self.last_wait_log > 5:
                self.log("等待 Codex 会话文件...")
                self.last_wait_log = now
            return

        latest = sessions[0]
        if latest != self.current:
            self.current = latest
            self.emit("session", str(latest))
            meta = codex_tail.session_project_meta(latest)
            self.current_project = str(meta.get("project") or "")
            self.current_project_meta = meta
            self.log(f"当前活跃项目: {meta.get('project')} ({latest.name})")
            codex_tail.invalidate_usage_cache()
            if not self.sync_session_status(ser, latest):
                return
            self.last_token_key = None
            self.last_token_sync = 0.0

        active = set(sessions)
        for old in list(self.positions):
            if old not in active:
                self.positions.pop(old, None)

        for path in sorted(sessions, key=codex_tail.session_sort_key):
            try:
                size = path.stat().st_size
            except FileNotFoundError:
                self.positions.pop(path, None)
                continue

            if path not in self.positions:
                self.positions[path] = size
                meta = codex_tail.session_project_meta(path)
                self.log(f"监听项目: {meta.get('project')} ({path.name})")
                continue

            pos = self.positions[path]
            if size < pos:
                self.log(f"会话文件被截断，跳过历史: {path.name}")
                self.positions[path] = size
                continue
            if size == pos:
                continue

            with path.open("rb") as f:
                f.seek(pos)
                chunk = f.read()

            # 只消费到最后一个换行符: 写端可能正在写最后一行,
            # 半行留给下次轮询, 否则该事件会被永久跳过.
            nl = chunk.rfind(b"\n")
            if nl < 0:
                continue
            next_pos = pos + nl + 1
            chunk = chunk[:nl]

            project_meta = codex_tail.session_project_meta(path)
            for line in chunk.splitlines():
                if self.stop_event.is_set():
                    return
                if not line.strip():
                    continue
                try:
                    raw = json.loads(line.decode("utf-8", "replace"))
                except json.JSONDecodeError:
                    continue
                # 会话状态跟踪器只描述当前活跃会话; 其它监听文件的行不能喂进去,
                # 否则两个会话的 output_tokens 相减会算出假速度、模型标签来回跳。
                if path == self.current:
                    status = codex_tail.parse_session_status(raw, project_meta)
                    if status and not self.dispatch_event(ser, status):
                        return
                event = (codex_tail.parse_event(raw, project_meta) or
                         codex_tail.parse_response_item(raw, project_meta))
                if event:
                    if event.get("type") == "token_count":
                        event = codex_tail.normalize_token_event_for_send(event)
                        token_key = self.token_event_key(event)
                        if token_key == self.last_token_key:
                            self.last_token_sync = time.time()
                            continue
                    if not self.dispatch_event(ser, event):
                        return
                    if event.get("type") == "token_count":
                        self.last_token_key = self.token_event_key(event)
                        self.last_token_sync = time.time()
                        self.emit("token", event)
            self.positions[path] = next_pos

    def typewriter_enabled(self) -> bool:
        return bool(self.config.get("typewriter_enabled", False))

    def typewriter_step(self) -> int:
        try:
            return max(1, int(self.config.get("typewriter_step") or
                              codex_tail.TYPEWRITER_DEFAULT_STEP))
        except (TypeError, ValueError):
            return codex_tail.TYPEWRITER_DEFAULT_STEP

    def typewriter_delay(self) -> float:
        try:
            ms = int(self.config.get("typewriter_delay_ms") or
                     codex_tail.TYPEWRITER_DEFAULT_DELAY_MS)
        except (TypeError, ValueError):
            ms = codex_tail.TYPEWRITER_DEFAULT_DELAY_MS
        return max(5, ms) / 1000.0

    def sync_session_status(self, ser, path) -> bool:
        status = codex_tail.seed_session_status(
            path, self.current_project_meta)
        if not status:
            return True
        return self.dispatch_event(ser, status)

    def dispatch_event(self, ser, event: dict) -> bool:
        """常规事件直接发送；正式回复只进入消息中心，不再拆成状态气泡。"""
        if event.get("type") == "tool_result":
            return True
        if self.should_skip_repeated_status(event):
            return True
        if event.get("type") == "agent_message":
            return self.safe_send(ser, event)

        if not (self.typewriter_enabled() and
                event.get("type") in ("reasoning", "function_call") and
                str(event.get("text") or "")):
            return self.safe_send(ser, event)

        event = codex_tail.ensure_time(event)
        if self.should_skip_duplicate(event):
            return True

        step = self.typewriter_step()
        delay = self.typewriter_delay()
        for sub in codex_tail.typewriter_events(event, step=step):
            if self.stop_event.is_set():
                return True
            # 已在拆帧前确认不是重复消息, bubble 帧无需再次查重.
            if not self.safe_send(ser, sub, dedupe=False):
                return False
            if sub.get("type") == "bubble":
                time.sleep(delay)
        self.remember_agent_message(event)
        return True

    def should_skip_repeated_status(self, event: dict) -> bool:
        event_type = str(event.get("type") or "")
        if event_type not in ("reasoning", "function_call"):
            return False
        key = (
            event_type,
            str(event.get("project") or ""),
            str(event.get("text") or ""),
        )
        now = time.time()
        if key == self.last_status_key and now - self.last_status_sent_at < 2.0:
            return True
        self.last_status_key = key
        self.last_status_sent_at = now
        return False

    def run(self) -> None:
        if codex_tail.serial is None:
            self.emit("fatal", "缺少 pyserial，请先运行安装脚本")
            self.emit("disconnected", None)
            return

        baud = int(self.config.get("baud") or 115200)
        configured_port = str(self.config.get("port") or "").strip()
        ser = None

        while not self.stop_event.is_set():
            if ser is not None:
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None

            detected_port = codex_tail.detect_codex_port()
            port = configured_port or detected_port
            if configured_port and detected_port and detected_port != configured_port:
                port = detected_port
                if port != self.last_retry_port:
                    self.log(f"配置端口 {configured_port} 不再是当前 Codex 设备，自动切换到 {port}")
                    self.last_retry_port = port
            if not port:
                self.emit("retrying", "等待 Codex USB 设备重新连接...")
                time.sleep(1.0)
                continue

            try:
                self.log(f"打开串口 {port} @ {baud}")
                ser = codex_tail.open_codex_serial(port, baud, verbose=False)
                self.emit("connected", port)
                self.connected_at = time.time()
                hello = getattr(ser, "codex_hello", None)
                latest = codex_tail.latest_session_file()
                self.emit("session", str(latest or "未找到会话"))
                self.current_project_meta = (
                    codex_tail.session_project_meta(latest) if latest else None
                )
                self.current_project = str(
                    (self.current_project_meta or {}).get("project") or ""
                ) if self.current_project_meta else None

                first_connect = not self.ever_connected
                self.ever_connected = True
                self.last_token_sync = 0.0
                self.last_heartbeat = 0.0

                if self.config.get("sync_token_on_start", True):
                    self.sync_token(ser, force=True)
                self.sync_avatar(ser, force=True)
                # 打开串口时读走的那条 hello 在这里处理, 否则设备重启后既不补发也不推会话快照
                if isinstance(hello, dict):
                    self.handle_hello(ser, hello)
                # 置空让 poll_session_once 走一次会话切换分支: 重新插拔后
                # 补发会话状态, 且整轮只整扫一次 rollout。
                self.current = None
                if self.config.get("replay_on_start", False):
                    self.replay_events(ser, int(self.config.get("replay_last") or 0))

                if first_connect:
                    self.positions.clear()
                    for path in codex_tail.recent_session_files():
                        try:
                            self.positions[path] = path.stat().st_size
                        except FileNotFoundError:
                            pass
                else:
                    for path in codex_tail.recent_session_files():
                        if path not in self.positions:
                            try:
                                self.positions[path] = codex_tail.recent_start_offset(path)
                            except FileNotFoundError:
                                pass

                while not self.stop_event.is_set():
                    self.heartbeat(ser)
                    self.drain_commands(ser)
                    self.sync_avatar_periodic(ser)
                    self.poll_session_once(ser)
                    self.sync_token_periodic(ser)
                    time.sleep(0.5)
            except HostConnectionLost as exc:
                self.log(f"{exc}，等待设备重新连接")
                self.emit("retrying", "设备已断开，等待自动重连...")
            except Exception as exc:
                self.log(f"同步异常: {exc}")
                self.emit("retrying", "同步异常，等待自动重连...")
            finally:
                if ser is not None:
                    try:
                        ser.close()
                    except Exception:
                        pass
                    ser = None
            if not self.stop_event.is_set():
                time.sleep(1.0)

        self.emit("disconnected", None)


def extra_tool_paths() -> list[Path]:
    paths: list[Path] = []
    appdata = os.environ.get("APPDATA")
    local_appdata = os.environ.get("LOCALAPPDATA")
    program_files = os.environ.get("ProgramFiles")
    if appdata:
        paths.append(Path(appdata) / "npm")
    if local_appdata:
        paths.append(Path(local_appdata) / "Programs" / "nodejs")
    if program_files:
        paths.append(Path(program_files) / "nodejs")
    paths.extend([Path("/opt/homebrew/bin"), Path("/usr/local/bin")])
    return paths


def find_command(name: str) -> str | None:
    found = shutil.which(name)
    if found:
        return found
    suffixes = [""]
    if sys.platform.startswith("win"):
        suffixes = [".cmd", ".exe", ".bat", ""]
    for directory in extra_tool_paths():
        for suffix in suffixes:
            candidate = directory / f"{name}{suffix}"
            if candidate.exists():
                return str(candidate)
    return None


def merged_tool_env(*commands: str | None) -> dict:
    env = independent_child_env()
    path_parts: list[str] = []
    for command in commands:
        if command:
            path_parts.append(str(Path(command).resolve().parent))
    path_parts.extend(str(path) for path in extra_tool_paths() if path.exists())
    path_parts.extend(env.get("PATH", "").split(os.pathsep))
    unique: list[str] = []
    seen: set[str] = set()
    for part in path_parts:
        if not part:
            continue
        key = part.lower() if sys.platform.startswith("win") else part
        if key in seen:
            continue
        seen.add(key)
        unique.append(part)
    env["PATH"] = os.pathsep.join(unique)
    env.setdefault("PYTHONUTF8", "1")
    return env


def run_command(args: list[str], *, env: dict | None = None) -> subprocess.CompletedProcess:
    result = subprocess.run(
        args,
        check=False,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
    )
    if result.returncode != 0:
        detail = "\n".join(
            part.strip()
            for part in (result.stdout, result.stderr)
            if part and part.strip()
        )
        command = format_cmd_for_log(args)
        raise RuntimeError(f"命令执行失败: {command}\n{detail}")
    return result


def install_nodejs_if_needed() -> None:
    if find_command("node") and find_command("npm"):
        return
    if sys.platform.startswith("win"):
        winget = find_command("winget")
        if not winget:
            raise RuntimeError("未找到 Node.js/npm，也未找到 winget，无法自动安装 PM2 运行环境。")
        run_command([
            winget,
            "install",
            "--id",
            "OpenJS.NodeJS.LTS",
            "-e",
            "--source",
            "winget",
            "--scope",
            "user",
            "--accept-package-agreements",
            "--accept-source-agreements",
        ])
        return
    if sys.platform == "darwin":
        brew = find_command("brew")
        if not brew:
            raise RuntimeError("未找到 Node.js/npm，也未找到 Homebrew，无法自动安装 PM2 运行环境。")
        run_command([brew, "install", "node"])
        return
    raise RuntimeError("未找到 Node.js/npm，请先安装 Node.js LTS 后再执行部署。")


def npm_global_bin(npm: str, env: dict) -> Path | None:
    try:
        result = run_command([npm, "prefix", "-g"], env=env)
    except subprocess.CalledProcessError:
        return None
    prefix = result.stdout.strip()
    if not prefix:
        return None
    root = Path(prefix)
    if sys.platform.startswith("win"):
        return root
    return root / "bin"


def ensure_pm2() -> tuple[str, dict]:
    install_nodejs_if_needed()
    node = find_command("node")
    npm = find_command("npm")
    if not node or not npm:
        raise RuntimeError("Node.js/npm 安装后仍不可用，请重新打开终端后再部署。")
    env = merged_tool_env(node, npm)
    global_bin = npm_global_bin(npm, env)
    if global_bin:
        env["PATH"] = str(global_bin) + os.pathsep + env.get("PATH", "")
    pm2 = find_command("pm2")
    if not pm2 and global_bin:
        for suffix in (".cmd", ".exe", "") if sys.platform.startswith("win") else ("",):
            candidate = global_bin / f"pm2{suffix}"
            if candidate.exists():
                pm2 = str(candidate)
                break
    if not pm2:
        run_command([npm, "install", "-g", "pm2"], env=env)
        pm2 = find_command("pm2")
        if not pm2 and global_bin:
            for suffix in (".cmd", ".exe", "") if sys.platform.startswith("win") else ("",):
                candidate = global_bin / f"pm2{suffix}"
                if candidate.exists():
                    pm2 = str(candidate)
                    break
    if not pm2:
        raise RuntimeError("PM2 安装完成但未找到 pm2 命令，请检查 npm 全局 bin 目录。")
    env = merged_tool_env(node, npm, pm2)
    return pm2, env


def macos_codex_desktop_running() -> bool:
    """判断 macOS Codex/ChatGPT Desktop 是否正在运行。"""
    if sys.platform != "darwin":
        return False
    try:
        result = subprocess.run(
            ["pgrep", "-f", r"/(Codex|ChatGPT)\.app/Contents/MacOS/"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=3,
        )
    except (OSError, subprocess.SubprocessError):
        return False
    return result.returncode == 0 and bool(result.stdout.strip())


def _windows_process_property(pid: int, prop: str) -> str:
    """读取 Win32_Process 的一个属性。wmic 在 Windows 11 24H2 起已移除, 优先用
    PowerShell CIM; 旧系统没有 PowerShell 可用时再退回 wmic。"""
    creation_flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    command = (
        "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8;"
        f"(Get-CimInstance Win32_Process -Filter \"ProcessId={int(pid)}\").{prop}"
    )
    try:
        result = subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
            capture_output=True, text=True, encoding="utf-8", errors="replace",
            timeout=5, creationflags=creation_flags,
        )
        if result.returncode == 0:
            return (result.stdout or "").strip()
    except (OSError, subprocess.SubprocessError):
        pass
    try:
        result = subprocess.run(
            ["wmic", "process", "where", f"ProcessId={pid}", "get", prop, "/value"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=3,
        )
    except (OSError, subprocess.SubprocessError):
        return ""
    for line in (result.stdout or "").splitlines():
        line = line.strip()
        if line.startswith(f"{prop}="):
            return line.split("=", 1)[1].strip()
    return ""


def _pid_parent(pid: int) -> int | None:
    """返回 pid 的父进程 PID, 取不到返回 None. 用于判断当前 headless 是否是 pm2 子进程."""
    if pid <= 0:
        return None
    if sys.platform.startswith("win"):
        value = _windows_process_property(pid, "ParentProcessId")
        try:
            return int(value) if value else None
        except ValueError:
            return None
    if sys.platform == "darwin":
        try:
            result = subprocess.run(
                ["ps", "-o", "ppid=", "-p", str(pid)],
                capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=3,
            )
            if result.returncode == 0 and result.stdout.strip():
                return int(result.stdout.strip())
        except (OSError, ValueError, subprocess.SubprocessError):
            pass
        return None
    try:
        with open(f"/proc/{pid}/status", "r", encoding="utf-8") as f:
            for line in f:
                if line.startswith("PPid:"):
                    return int(line.split()[1])
    except (OSError, ValueError):
        pass
    return None


def _process_command(pid: int) -> str:
    """读取进程命令行；macOS 使用 ps，Linux 使用 /proc，Windows 使用 WMI。"""
    if pid <= 0:
        return ""
    if sys.platform.startswith("win"):
        return _windows_process_property(pid, "CommandLine")
    if sys.platform == "darwin":
        try:
            result = subprocess.run(
                ["ps", "-o", "command=", "-p", str(pid)],
                capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=3,
            )
        except (OSError, subprocess.SubprocessError):
            return ""
        return result.stdout.strip() if result.returncode == 0 else ""
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            return f.read().replace(b"\0", b" ").decode("utf-8", "replace").strip()
    except OSError:
        return ""


def _is_pm2_child(pid: int) -> bool:
    """粗略判 pid 是否在 pm2 daemon 的进程树里, 通过 cmdline 包含 pm2 / PM2GodDaemon."""
    parent = _pid_parent(pid)
    if not parent:
        return False
    cmdline = _process_command(parent).lower()
    return "pm2" in cmdline or "godd" in cmdline  # PM2 GodDaemon


def _is_codex_pet_host_process(pid: int) -> bool:
    """只允许终止明确属于本程序的进程，避免锁文件中的陈旧 PID 误伤其它程序。"""
    cmdline = _process_command(pid).lower()
    return bool(cmdline) and (
        "codexpethost" in cmdline or
        "codex_host_ui.py" in cmdline
    )


def stop_existing_background_host() -> None:
    if not INSTANCE_LOCK_PATH.exists():
        return
    try:
        pid = int(INSTANCE_LOCK_PATH.read_text(encoding="utf-8").strip() or "0")
    except (OSError, ValueError):
        return
    if pid <= 0 or pid == os.getpid():
        return
    # 如果这个 headless 是 PM2 当前正在托管的子进程, 不要 taskkill;
    # 让前一步的 `pm2 delete` 自然清理, 避免触发 PM2 autorestart 与后续 startOrReload 撞车.
    if _is_pm2_child(pid):
        return
    if (not sys.platform.startswith("win") and
            not _is_codex_pet_host_process(pid)):
        codex_tail.LOG.warning(
            "忽略陈旧进程锁: pid=%d 不是 Codex Pet 上位机", pid)
        return
    if sys.platform.startswith("win"):
        subprocess.run(["taskkill", "/PID", str(pid), "/T", "/F"], check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return
    try:
        os.kill(pid, 15)
        time.sleep(0.8)
    except OSError:
        return
    try:
        os.kill(pid, 0)
    except OSError:
        return
    try:
        os.kill(pid, 9)
    except OSError:
        pass


def write_pm2_ecosystem(exe_override: Path | None = None,
                        cwd_override: Path | None = None) -> None:
    HOST_STATE_DIR.mkdir(parents=True, exist_ok=True)
    HOST_LOG_DIR.mkdir(parents=True, exist_ok=True)
    # 打包后: script=exe 自身, args=[--headless], 无 console 窗口 (--windowed PyInstaller).
    # 源码: script=pythonw.exe, args=[script.py, --headless]; pythonw 是 Windows GUI 子系统, 同样无窗口.
    if exe_override is None:
        exe, extra_args = host_executable()
    else:
        exe, extra_args = exe_override, []
    args = extra_args + ["--headless"]
    args_json = ", ".join(json.dumps(a) for a in args)
    root = cwd_override or tool_root()
    null_log = "NUL" if sys.platform.startswith("win") else "/dev/null"
    # autorestart 保留为 true 让进程异常退出时自动拉起;
    # min_uptime=10000 + max_restarts=10: 10s 内连续退出超过 10 次就停止重启, 避免端口/锁冲突时的风暴;
    # exp_backoff_restart_delay: 失败时退避到 10s, 给 OS 释放端口/锁的时间.
    ecosystem = f"""module.exports = {{
  apps: [
    {{
      name: {json.dumps(SERVICE_NAME)},
      script: {json.dumps(str(exe))},
      args: [{args_json}],
      cwd: {json.dumps(str(root))},
      interpreter: "none",
      autorestart: true,
      watch: false,
      max_restarts: 10,
      min_uptime: 10000,
      restart_delay: 2000,
      exp_backoff_restart_delay: 200,
      kill_timeout: 4000,
      out_file: {json.dumps(null_log)},
      error_file: {json.dumps(null_log)},
      merge_logs: true,
      env: {{
        PYTHONUTF8: "1",
        PYINSTALLER_RESET_ENVIRONMENT: "1"
      }}
    }}
  ]
}};
"""
    PM2_ECOSYSTEM_PATH.write_text(ecosystem, encoding="utf-8")


def write_windows_pm2_resurrect(pm2: str, env: dict) -> None:
    paths = env.get("PATH", "")
    content = (
        "@echo off\r\n"
        "chcp 65001 >nul\r\n"
        f"set \"PATH={paths}\"\r\n"
        f"\"{pm2}\" resurrect\r\n"
    )
    PM2_WINDOWS_RESURRECT.write_text(content, encoding="utf-8")
    # VBS wrapper: 用 wscript 0 窗口模式调 .cmd, 登录时完全无可见窗口
    cmd_path = str(PM2_WINDOWS_RESURRECT).replace('"', '""')
    vbs_content = (
        'Set WshShell = CreateObject("WScript.Shell")\r\n'
        f'WshShell.Run """{cmd_path}""", 0, False\r\n'
    )
    PM2_WINDOWS_RESURRECT_VBS.write_text(vbs_content, encoding="utf-8")


def windows_resurrect_command() -> str:
    wscript = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "wscript.exe"
    if not wscript.exists():
        wscript = Path("wscript")
    return f'"{wscript}" //B "{PM2_WINDOWS_RESURRECT_VBS}"'


def register_windows_hkcu_run() -> str | None:
    """把 wscript+vbs 写到 HKCU\\...\\Run, 用户级自启动不需要管理员权限.
    成功返回 None, 失败返回错误说明 (调用方自行打印)."""
    try:
        import winreg
    except ImportError:
        return "winreg 不可用 (非 Windows?)"
    cmd = windows_resurrect_command()
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, HKCU_RUN_KEY, 0,
                            winreg.KEY_SET_VALUE) as key:
            winreg.SetValueEx(key, HKCU_RUN_VALUE, 0, winreg.REG_SZ, cmd)
    except OSError as exc:
        return f"写注册表失败: {exc}"
    return None


def write_macos_pm2_resurrect(pm2: str, env: dict) -> None:
    paths = env.get("PATH", "")
    content = (
        "#!/usr/bin/env bash\n"
        "set -euo pipefail\n"
        f"export PATH={json.dumps(paths)}\n"
        f"exec {json.dumps(pm2)} resurrect\n"
    )
    PM2_MACOS_RESURRECT.write_text(content, encoding="utf-8")
    PM2_MACOS_RESURRECT.chmod(0o755)


def install_windows_pm2_autostart(pm2: str, env: dict) -> str:
    write_windows_pm2_resurrect(pm2, env)
    resurrect_cmd = windows_resurrect_command()
    # 优先 schtasks (能在锁屏后也跑, 比 HKCU Run 强一点)
    result = subprocess.run(
        [
            "schtasks",
            "/Create",
            "/TN",
            SERVICE_NAME,
            "/SC",
            "ONLOGON",
            "/RL",
            "LIMITED",
            "/TR",
            resurrect_cmd,
            "/F",
        ],
        check=False,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if result.returncode == 0:
        # schtasks 成功后, 顺便清掉可能残留的 HKCU Run 项, 避免双重启动
        _remove_hkcu_run_value()
        return "已写入 PM2, 并通过 schtasks + VBS wrapper 注册 Windows 登录后静默 pm2 resurrect"

    # schtasks 失败 (一般是非管理员 Access denied), 退化到 HKCU Run 注册表 (用户级, 无需管理员)
    schtasks_err = (result.stderr or result.stdout or "").strip().splitlines()
    schtasks_err = schtasks_err[-1] if schtasks_err else f"exit={result.returncode}"
    reg_err = register_windows_hkcu_run()
    if reg_err is None:
        return (
            "已写入 PM2, 并通过 HKCU\\Run + VBS wrapper 注册当前用户登录自启动 "
            "(无管理员权限, 仅当前用户). schtasks 因权限不可用: " + schtasks_err
        )
    # 两条路都失败, 才降级为提示
    return (
        "已写入 PM2 并启动后台同步; ⚠️ 自启动注册全部失败. "
        f"schtasks: {schtasks_err}; 注册表: {reg_err}. "
        f"可手动跑: wscript //B \"{PM2_WINDOWS_RESURRECT_VBS}\" 测试登录脚本"
    )


def _remove_hkcu_run_value() -> None:
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, HKCU_RUN_KEY, 0,
                            winreg.KEY_SET_VALUE) as key:
            try:
                winreg.DeleteValue(key, HKCU_RUN_VALUE)
            except FileNotFoundError:
                pass
    except (ImportError, OSError):
        pass


def install_macos_pm2_autostart(pm2: str, env: dict) -> str:
    write_macos_pm2_resurrect(pm2, env)
    launch_agents = Path.home() / "Library" / "LaunchAgents"
    launch_agents.mkdir(parents=True, exist_ok=True)
    HOST_LOG_DIR.mkdir(parents=True, exist_ok=True)
    plist_path = launch_agents / f"{LAUNCH_AGENT_ID}.plist"
    plist = f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN"
 "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>{LAUNCH_AGENT_ID}</string>
    <key>ProgramArguments</key>
    <array>
        <string>{PM2_MACOS_RESURRECT}</string>
    </array>
    <key>RunAtLoad</key>
    <true/>
    <key>StandardOutPath</key>
    <string>{HOST_LOG_PATH}</string>
    <key>StandardErrorPath</key>
    <string>{HOST_LOG_PATH}</string>
</dict>
</plist>
"""
    plist_path.write_text(plist, encoding="utf-8")
    # 先 bootout (新 API) + unload (旧 API) 清掉残留, 失败都忽略
    uid = os.getuid() if hasattr(os, "getuid") else 501
    subprocess.run(["launchctl", "bootout", f"gui/{uid}", str(plist_path)],
                   check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["launchctl", "unload", str(plist_path)], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    # 优先 bootstrap (macOS 12+ 推荐), 失败再 fallback 到 load -w
    result = subprocess.run(
        ["launchctl", "bootstrap", f"gui/{uid}", str(plist_path)],
        check=False, capture_output=True, text=True, encoding="utf-8", errors="replace",
    )
    if result.returncode != 0:
        result = subprocess.run(
            ["launchctl", "load", "-w", str(plist_path)],
            check=False, capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
    if result.returncode == 0:
        return "已写入 PM2, 并通过 launchctl 注册 macOS 登录后自动 pm2 resurrect"

    # macOS 13+ 在某些情况下会拦截 launchctl 加载 (TCC / 登录项策略).
    # plist 已经放到 ~/Library/LaunchAgents, 用户重启后 launchd 会自动 pick up,
    # 或用户去 系统设置 → 通用 → 登录项 手动启用. 这里降级为提示, 不让整体部署 raise.
    detail = (result.stderr or result.stdout or "").strip().splitlines()
    detail = detail[-1] if detail else f"exit={result.returncode}"
    return (
        f"已写入 PM2 + LaunchAgent 到 {plist_path}; "
        f"⚠️ launchctl 加载失败 ({detail}). "
        "重启系统或登录后 launchd 通常会自动接管; "
        "若仍不生效, 去 系统设置 → 通用 → 登录项 启用 'codex_pet_pm2_resurrect.sh', "
        f"或手动执行: launchctl bootstrap gui/{uid} \"{plist_path}\""
    )


def start_plain_background() -> str:
    exe, extra_args = host_executable()
    subprocess.Popen(
        [str(exe), *extra_args, "--headless"],
        cwd=str(tool_root()),
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        stdin=subprocess.DEVNULL,
        env=independent_child_env(),
        close_fds=True,
    )
    return "当前系统未内置自启动注册逻辑，已直接启动后台进程"


def install_background_host() -> str:
    save_config(load_config())
    pm2, env = ensure_pm2()
    # ⚠️ 顺序敏感:
    # 1) 先让 pm2 主动停止托管 (这样 PM2 不会因为子进程"意外死亡"立刻 autorestart)
    # 2) 再清理任何残留的 headless (含上一次部署留下的孤儿进程)
    # 3) 打包版复制到用户目录, 让后台服务不依赖下载目录里的安装包
    # 4) 等一下让 OS 释放 socket 端口 (TIME_WAIT) 和文件锁
    # 5) 最后 startOrReload 让 PM2 干净重启
    subprocess.run([pm2, "delete", SERVICE_NAME], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    stop_existing_background_host()
    installed_exe = installable_host_executable()
    write_pm2_ecosystem(
        exe_override=installed_exe,
        cwd_override=installed_exe.parent if installed_exe else None,
    )
    time.sleep(1.5)  # 给 Windows 释放 TCP 端口的时间, 避免新进程 bind 撞车
    run_command([pm2, "startOrReload", str(PM2_ECOSYSTEM_PATH), "--only", SERVICE_NAME], env=env)
    run_command([pm2, "save"], env=env)
    if sys.platform.startswith("win"):
        autostart = install_windows_pm2_autostart(pm2, env)
    elif sys.platform == "darwin":
        autostart = install_macos_pm2_autostart(pm2, env)
    else:
        autostart = "已写入 PM2；当前系统暂未自动注册开机 resurrect"
    return f"{autostart}，后台同步已由 PM2 托管"


class _LineLogStream:
    """把 print/traceback 按行送入 RotatingFileHandler。"""

    def __init__(self, logger: logging.Logger, level: int) -> None:
        self.logger = logger
        self.level = level
        self.buffer = ""

    def write(self, value: str) -> int:
        text = str(value or "")
        self.buffer += text
        while "\n" in self.buffer:
            line, self.buffer = self.buffer.split("\n", 1)
            if line:
                self.logger.log(self.level, line)
        return len(text)

    def flush(self) -> None:
        if self.buffer:
            self.logger.log(self.level, self.buffer)
            self.buffer = ""


def compact_oversized_host_log() -> None:
    """首次启用轮转时只保留旧日志尾部，避免把历史超大文件整体留作备份。"""
    try:
        size = HOST_LOG_PATH.stat().st_size
    except OSError:
        return
    if size <= HOST_LOG_MAX_BYTES:
        return
    marker = "[日志轮转] 已丢弃过旧日志，仅保留最近内容。\n".encode("utf-8")
    keep_bytes = max(1, HOST_LOG_MAX_BYTES - len(marker))
    temp = HOST_LOG_PATH.with_suffix(".log.compact.tmp")
    try:
        with HOST_LOG_PATH.open("rb") as source:
            source.seek(-keep_bytes, os.SEEK_END)
            tail = source.read()
        newline = tail.find(b"\n")
        if newline >= 0:
            tail = tail[newline + 1:]
        with temp.open("wb") as output:
            output.write(marker)
            output.write(tail)
        os.replace(temp, HOST_LOG_PATH)
    except OSError:
        try:
            temp.unlink(missing_ok=True)
        except OSError:
            pass


def configure_headless_log() -> tuple[_LineLogStream, _LineLogStream, RotatingFileHandler]:
    """后台日志固定为 8 MiB × 4，避免常驻运行无限占用磁盘。"""
    HOST_LOG_DIR.mkdir(parents=True, exist_ok=True)
    compact_oversized_host_log()
    logger = logging.getLogger("codex_pet_host_file")
    logger.setLevel(logging.INFO)
    logger.propagate = False
    for old_handler in list(logger.handlers):
        old_handler.close()
        logger.removeHandler(old_handler)
    handler = RotatingFileHandler(
        HOST_LOG_PATH,
        maxBytes=HOST_LOG_MAX_BYTES,
        backupCount=HOST_LOG_BACKUP_COUNT,
        encoding="utf-8",
    )
    handler.setFormatter(logging.Formatter("%(message)s"))
    logger.addHandler(handler)
    return (_LineLogStream(logger, logging.INFO),
            _LineLogStream(logger, logging.ERROR), handler)


def run_headless() -> int:
    stdout_before, stderr_before = sys.stdout, sys.stderr
    stdout_log, stderr_log, handler = configure_headless_log()
    sys.stdout = stdout_log
    sys.stderr = stderr_log
    try:
        print(f"\n[{time.strftime('%Y-%m-%d %H:%M:%S')}] 静默后台启动")
        print(f"工作目录: {tool_root()}")
        print(f"命令: {format_cmd_for_log([str(host_python_path()), str(host_script_path()), '--headless'])}")

        ui_events: queue.Queue = queue.Queue()
        commands: queue.Queue = queue.Queue()
        stop_event = threading.Event()
        worker = HostWorker(load_config(), ui_events, commands, stop_event)
        worker.start()
        exit_code = 0

        try:
            while True:
                try:
                    kind, value = ui_events.get(timeout=0.5)
                except queue.Empty:
                    if not worker.is_alive():
                        break
                    continue
                timestamp = time.strftime("%H:%M:%S")
                print(f"[{timestamp}] {kind}: {value}")
                if kind == "fatal":
                    exit_code = 1
        except KeyboardInterrupt:
            print(f"[{time.strftime('%H:%M:%S')}] 收到退出信号")
        finally:
            stop_event.set()
            worker.join(timeout=2.0)
            print(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] 静默后台退出")
        return exit_code
    finally:
        stdout_log.flush()
        stderr_log.flush()
        handler.close()
        sys.stdout = stdout_before
        sys.stderr = stderr_before


class InstallerApp:
    def __init__(self, root: tk.Tk, auto_deploy: bool = False) -> None:
        self.root = root
        self.status_var = tk.StringVar(value="准备就绪")
        self.detail_var = tk.StringVar(value="点击按钮后会安装依赖、写入 PM2、注册开机恢复，并静默运行后台同步。")
        self.deploying = False

        root.title("Codex 宠物屏安装部署")
        root.geometry("520x260")
        root.resizable(False, False)

        frame = ttk.Frame(root, padding=24)
        frame.grid(row=0, column=0, sticky="nsew")
        root.columnconfigure(0, weight=1)
        root.rowconfigure(0, weight=1)
        frame.columnconfigure(0, weight=1)

        ttk.Label(frame, text="Codex 宠物屏", font=("", 18, "bold")).grid(
            row=0, column=0, sticky="w"
        )
        ttk.Label(frame, textvariable=self.detail_var, wraplength=460).grid(
            row=1, column=0, sticky="ew", pady=(12, 0)
        )
        ttk.Label(frame, textvariable=self.status_var).grid(
            row=2, column=0, sticky="w", pady=(18, 0)
        )

        actions = ttk.Frame(frame)
        actions.grid(row=3, column=0, sticky="ew", pady=(24, 0))
        self.deploy_btn = ttk.Button(actions, text="一键安装部署", command=self.deploy)
        self.deploy_btn.grid(row=0, column=0, sticky="w")
        ttk.Button(actions, text="打开调试界面", command=self.open_debug_ui).grid(
            row=0, column=1, sticky="w", padx=(10, 0)
        )
        ttk.Button(actions, text="退出", command=root.destroy).grid(
            row=0, column=2, sticky="w", padx=(10, 0)
        )
        if auto_deploy:
            self.detail_var.set("正在自动部署后台服务，部署完成后窗口会自动关闭。")
            self.root.after(300, self.deploy)

    def emit(self, text: str) -> None:
        self.root.after(0, self.status_var.set, text)

    def deploy(self) -> None:
        if self.deploying:
            return
        self.deploying = True
        self.deploy_btn.configure(state="disabled")
        self.status_var.set("正在部署后台服务...")
        threading.Thread(target=self.deploy_worker, daemon=True).start()

    def deploy_worker(self) -> None:
        try:
            result = install_background_host()
        except Exception as exc:
            self.root.after(0, self.deploy_failed, str(exc))
            return
        self.root.after(0, self.deploy_done, result)

    def deploy_done(self, result: str) -> None:
        self.status_var.set(result)
        self.detail_var.set("部署完成。后台已由 PM2 托管，会自动识别设备、自动重连并同步消息。窗口即将关闭。")
        self.root.after(1200, self.root.destroy)

    def deploy_failed(self, text: str) -> None:
        self.deploying = False
        self.deploy_btn.configure(state="normal")
        self.status_var.set("部署失败")
        messagebox.showerror("Codex 宠物屏安装部署", text)

    def open_debug_ui(self) -> None:
        exe, extra_args = host_executable()
        subprocess.Popen(
            [str(exe), *extra_args, "--auto-start"],
            cwd=str(tool_root()),
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            stdin=subprocess.DEVNULL,
            close_fds=True,
        )


class HostApp:
    def __init__(self, root: tk.Tk, auto_start: bool = False) -> None:
        self.root = root
        self.config = load_config()
        self.ui_events: queue.Queue = queue.Queue()
        self.commands: queue.Queue = queue.Queue()
        self.stop_event = threading.Event()
        self.worker: HostWorker | None = None
        self.port_map: dict[str, str] = {}

        self.root.title(APP_NAME)
        self.root.geometry("900x640")
        self.root.minsize(760, 560)
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)

        self.port_var = tk.StringVar()
        self.avatar_options = self.build_avatar_options()
        self.avatar_var = tk.StringVar()
        self.status_var = tk.StringVar(value="正在检测设备...")
        self.session_var = tk.StringVar(value=str(codex_tail.latest_session_file() or "未找到会话"))
        self.db_var = tk.StringVar(value=str(codex_tail.STATE_DB))
        self.token_var = tk.StringVar(value=f"{codex_tail.cumulative_tokens_from_state(0):,}")
        self.baud_var = tk.IntVar(value=int(self.config.get("baud") or 115200))
        self.replay_var = tk.IntVar(value=int(self.config.get("replay_last") or 0))
        self.token_refresh_var = tk.IntVar(value=int(self.config.get("token_refresh_seconds") or 30))
        self.sync_on_start_var = tk.BooleanVar(value=bool(self.config.get("sync_token_on_start", True)))
        self.replay_on_start_var = tk.BooleanVar(value=bool(self.config.get("replay_on_start", False)))
        self.typewriter_var = tk.BooleanVar(value=bool(self.config.get("typewriter_enabled", False)))
        self.typewriter_delay_var = tk.IntVar(value=int(
            self.config.get("typewriter_delay_ms") or codex_tail.TYPEWRITER_DEFAULT_DELAY_MS))
        selected_avatar = (
            codex_tail.selected_avatar_from_codex_config() or
            self.config.get("avatar_id") or
            "codex"
        )
        selected_avatar = codex_tail.available_avatar_or_codex(selected_avatar)
        self.avatar_var.set(self.avatar_label(selected_avatar))

        self.build_ui()
        self.refresh_ports(silent=True)
        self.root.after(100, self.process_ui_events)
        self.root.after(2000, self.refresh_ports_timer)
        if auto_start:
            self.root.after(400, self.start_worker)

    def build_ui(self) -> None:
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass

        main = ttk.Frame(self.root, padding=16)
        main.grid(row=0, column=0, sticky="nsew")
        self.root.columnconfigure(0, weight=1)
        self.root.rowconfigure(0, weight=1)
        main.columnconfigure(0, weight=1)

        title = ttk.Label(main, text=APP_NAME, font=("", 16, "bold"))
        title.grid(row=0, column=0, sticky="w", pady=(0, 12))

        device = ttk.LabelFrame(main, text="设备连接", padding=12)
        device.grid(row=1, column=0, sticky="ew", pady=(0, 10))
        device.columnconfigure(1, weight=1)

        ttk.Label(device, text="USB 设备").grid(row=0, column=0, sticky="w", padx=(0, 8))
        self.port_combo = ttk.Combobox(device, textvariable=self.port_var, state="readonly")
        self.port_combo.grid(row=0, column=1, sticky="ew")
        ttk.Button(device, text="刷新", command=self.refresh_ports).grid(row=0, column=2, padx=(8, 0))

        ttk.Label(device, text="波特率").grid(row=1, column=0, sticky="w", padx=(0, 8), pady=(10, 0))
        tk.Spinbox(device, textvariable=self.baud_var, from_=9600, to=2000000, increment=9600, width=12).grid(
            row=1,
            column=1,
            sticky="w",
            pady=(10, 0),
        )
        ttk.Label(device, textvariable=self.status_var).grid(row=1, column=2, sticky="e", pady=(10, 0))

        options = ttk.LabelFrame(main, text="同步设置", padding=12)
        options.grid(row=2, column=0, sticky="ew", pady=(0, 10))
        options.columnconfigure(4, weight=1)
        ttk.Checkbutton(
            options,
            text="启动时同步 Token",
            variable=self.sync_on_start_var,
        ).grid(row=0, column=0, sticky="w")
        ttk.Checkbutton(
            options,
            text="启动时回放回复",
            variable=self.replay_on_start_var,
        ).grid(row=0, column=1, sticky="w", padx=(18, 0))
        ttk.Label(options, text="回复条数").grid(row=0, column=2, sticky="w", padx=(18, 6))
        tk.Spinbox(options, textvariable=self.replay_var, from_=0, to=50, width=6).grid(row=0, column=3, sticky="w")
        ttk.Label(options, text="Token 兜底秒数").grid(row=0, column=4, sticky="w", padx=(18, 6))
        tk.Spinbox(options, textvariable=self.token_refresh_var, from_=5, to=3600, width=6).grid(row=0, column=5, sticky="w")

        typewriter = ttk.Frame(options)
        typewriter.grid(row=3, column=0, columnspan=6, sticky="ew", pady=(12, 0))
        ttk.Checkbutton(
            typewriter,
            text="状态气泡渐进显示 (仅用于思考和工具状态)",
            variable=self.typewriter_var,
        ).grid(row=0, column=0, sticky="w")
        ttk.Label(typewriter, text="帧间隔 ms").grid(row=0, column=1, sticky="w", padx=(18, 6))
        tk.Spinbox(typewriter, textvariable=self.typewriter_delay_var,
                   from_=5, to=500, width=6).grid(row=0, column=2, sticky="w")

        avatar = ttk.Frame(options)
        avatar.grid(row=1, column=0, columnspan=5, sticky="ew", pady=(12, 0))
        avatar.columnconfigure(1, weight=1)
        ttk.Label(avatar, text="宠物形象").grid(row=0, column=0, sticky="w", padx=(0, 8))
        self.avatar_combo = ttk.Combobox(
            avatar,
            textvariable=self.avatar_var,
            values=list(self.avatar_options.keys()),
            state="readonly",
            width=28,
        )
        self.avatar_combo.grid(row=0, column=1, sticky="w")
        self.avatar_sync_btn = ttk.Button(
            avatar,
            text="同步形象",
            command=self.sync_avatar,
            state="disabled",
        )
        self.avatar_sync_btn.grid(row=0, column=2, sticky="w", padx=(8, 0))

        info = ttk.Frame(options)
        info.grid(row=2, column=0, columnspan=5, sticky="ew", pady=(12, 0))
        info.columnconfigure(1, weight=1)
        ttk.Label(info, text="当前会话").grid(row=0, column=0, sticky="w", padx=(0, 8))
        ttk.Label(info, textvariable=self.session_var).grid(row=0, column=1, sticky="ew")
        ttk.Label(info, text="Token 累计").grid(row=1, column=0, sticky="w", padx=(0, 8), pady=(6, 0))
        ttk.Label(info, textvariable=self.token_var).grid(row=1, column=1, sticky="ew", pady=(6, 0))
        ttk.Label(info, text="数据库").grid(row=2, column=0, sticky="w", padx=(0, 8), pady=(6, 0))
        ttk.Label(info, textvariable=self.db_var).grid(row=2, column=1, sticky="ew", pady=(6, 0))

        actions = ttk.Frame(main)
        actions.grid(row=3, column=0, sticky="ew", pady=(0, 10))
        self.start_btn = ttk.Button(actions, text="启动同步", command=self.start_worker)
        self.start_btn.grid(row=0, column=0, sticky="w")
        self.stop_btn = ttk.Button(actions, text="停止", command=self.stop_worker, state="disabled")
        self.stop_btn.grid(row=0, column=1, sticky="w", padx=(8, 0))
        self.sync_btn = ttk.Button(
            actions,
            text="同步 Token",
            command=lambda: self.commands.put(("sync_token", None)),
            state="disabled",
        )
        self.sync_btn.grid(
            row=0,
            column=2,
            sticky="w",
            padx=(20, 0),
        )
        self.test_btn = ttk.Button(
            actions,
            text="发送测试",
            command=lambda: self.commands.put(("test", None)),
            state="disabled",
        )
        self.test_btn.grid(
            row=0,
            column=3,
            sticky="w",
            padx=(8, 0),
        )
        self.replay_btn = ttk.Button(
            actions,
            text="回放回复",
            command=lambda: self.commands.put(("replay", self.replay_var.get())),
            state="disabled",
        )
        self.replay_btn.grid(
            row=0,
            column=4,
            sticky="w",
            padx=(8, 0),
        )
        ttk.Button(actions, text="打开会话目录", command=self.open_sessions_dir).grid(
            row=0,
            column=5,
            sticky="w",
            padx=(20, 0),
        )

        logs = ttk.LabelFrame(main, text="运行日志", padding=8)
        logs.grid(row=4, column=0, sticky="nsew")
        main.rowconfigure(4, weight=1)
        logs.columnconfigure(0, weight=1)
        logs.rowconfigure(0, weight=1)
        self.log_text = scrolledtext.ScrolledText(logs, height=14, wrap="word")
        self.log_text.grid(row=0, column=0, sticky="nsew")
        self.log_text.configure(state="disabled")

    def append_log(self, text: str) -> None:
        timestamp = time.strftime("%H:%M:%S")
        self.log_text.configure(state="normal")
        self.log_text.insert("end", f"[{timestamp}] {text}\n")
        self.log_text.see("end")
        self.log_text.configure(state="disabled")

    def refresh_ports(self, silent: bool = False) -> None:
        previous_device = self.current_port()
        ports = all_serial_ports()
        ports.sort(key=lambda p: (not is_codex_port(p), p.device))

        self.port_map = {"自动识别 Codex USB": ""}
        labels = list(self.port_map.keys())
        for port in ports:
            label = port_label(port)
            self.port_map[label] = port.device
            labels.append(label)

        self.port_combo["values"] = labels

        selected = None
        configured_port = previous_device or self.config.get("port") or ""
        for label, device in self.port_map.items():
            if device and device == configured_port:
                selected = label
                break
        if selected is None:
            selected = labels[0]
        self.port_var.set(selected)

        codex_ports = [p for p in ports if is_codex_port(p)]
        if codex_tail.serial is None:
            self.status_var.set("缺少 pyserial")
        elif codex_ports:
            self.status_var.set(f"已发现 {codex_ports[0].device}")
        else:
            self.status_var.set("未发现 Codex USB")
        if not silent:
            self.append_log(self.status_var.get())

    def refresh_ports_timer(self) -> None:
        if self.worker is None:
            self.refresh_ports(silent=True)
        self.root.after(2000, self.refresh_ports_timer)

    def current_port(self) -> str:
        return self.port_map.get(self.port_var.get(), "")

    def avatar_label(self, avatar_id: str) -> str:
        avatar_id = codex_tail.normalize_avatar_id(avatar_id)
        name = codex_tail.pet_display_name(avatar_id)
        return f"{name} ({avatar_id})"

    def build_avatar_options(self) -> dict[str, str]:
        return {
            self.avatar_label(avatar_id): avatar_id
            for avatar_id in codex_tail.available_pet_avatars()
        }

    def current_avatar_id(self) -> str:
        return codex_tail.available_avatar_or_codex(
            self.avatar_options.get(self.avatar_var.get(), "codex")
        )

    def current_config(self) -> dict:
        try:
            token_refresh = int(self.token_refresh_var.get())
        except (tk.TclError, ValueError):
            token_refresh = int(self.config.get("token_refresh_seconds") or 30)
        try:
            typewriter_delay = int(self.typewriter_delay_var.get())
        except (tk.TclError, ValueError):
            typewriter_delay = codex_tail.TYPEWRITER_DEFAULT_DELAY_MS
        return merge_ui_config(self.config, {
            "port": self.current_port(),
            "baud": int(self.baud_var.get() or 115200),
            "avatar_id": self.current_avatar_id(),
            "replay_last": int(self.replay_var.get() or 0),
            "token_refresh_seconds": max(5, token_refresh),
            "sync_token_on_start": bool(self.sync_on_start_var.get()),
            "replay_on_start": bool(self.replay_on_start_var.get()),
            "typewriter_enabled": bool(self.typewriter_var.get()),
            "typewriter_delay_ms": max(5, typewriter_delay),
            "typewriter_step": int(self.config.get("typewriter_step") or
                                   codex_tail.TYPEWRITER_DEFAULT_STEP),
        })

    def sync_avatar(self) -> None:
        avatar_id = self.current_avatar_id()
        self.config["avatar_id"] = avatar_id
        save_config(self.current_config())
        if self.worker is not None:
            self.commands.put(("avatar", avatar_id))
            self.append_log(f"请求同步形象: {codex_tail.pet_display_name(avatar_id)}")

    def start_worker(self) -> None:
        if self.worker is not None:
            return
        self.config = self.current_config()
        save_config(self.config)
        self.stop_event = threading.Event()
        self.commands = queue.Queue()
        self.worker = HostWorker(self.config, self.ui_events, self.commands, self.stop_event)
        self.worker.start()
        self.start_btn.configure(state="disabled")
        self.stop_btn.configure(state="normal")
        self.sync_btn.configure(state="disabled")
        self.test_btn.configure(state="disabled")
        self.replay_btn.configure(state="disabled")
        self.avatar_sync_btn.configure(state="disabled")
        self.append_log("同步线程已启动")

    def stop_worker(self) -> None:
        if self.worker is None:
            return
        self.stop_event.set()
        self.append_log("正在停止同步线程...")

    def process_ui_events(self) -> None:
        while True:
            try:
                kind, value = self.ui_events.get_nowait()
            except queue.Empty:
                break
            if kind == "log":
                self.append_log(str(value))
            elif kind == "fatal":
                self.append_log("错误: " + str(value))
                messagebox.showerror(APP_NAME, str(value))
            elif kind == "error":
                self.append_log("错误: " + str(value))
            elif kind == "retrying":
                self.status_var.set(str(value))
                self.sync_btn.configure(state="disabled")
                self.test_btn.configure(state="disabled")
                self.replay_btn.configure(state="disabled")
                self.avatar_sync_btn.configure(state="disabled")
            elif kind == "connected":
                self.status_var.set(f"已连接 {value}")
                self.sync_btn.configure(state="normal")
                self.test_btn.configure(state="normal")
                self.replay_btn.configure(state="normal")
                self.avatar_sync_btn.configure(state="normal")
            elif kind == "session":
                self.session_var.set(str(value))
                self.token_var.set(f"{codex_tail.cumulative_tokens_from_state(0):,}")
            elif kind == "token":
                event = value if isinstance(value, dict) else {}
                total = int(event.get("total_tokens") or codex_tail.cumulative_tokens_from_state(0))
                self.token_var.set(f"{total:,}")
            elif kind == "disconnected":
                self.status_var.set("未连接")
                self.start_btn.configure(state="normal")
                self.stop_btn.configure(state="disabled")
                self.sync_btn.configure(state="disabled")
                self.test_btn.configure(state="disabled")
                self.replay_btn.configure(state="disabled")
                self.avatar_sync_btn.configure(state="disabled")
                self.worker = None
        self.root.after(100, self.process_ui_events)

    def open_sessions_dir(self) -> None:
        path = codex_tail.SESS_ROOT
        if not path.exists():
            messagebox.showinfo(APP_NAME, f"会话目录不存在:\n{path}")
            return
        try:
            if sys.platform.startswith("win"):
                os.startfile(path)  # type: ignore[attr-defined]
            elif sys.platform == "darwin":
                subprocess.Popen(["open", str(path)])
            else:
                subprocess.Popen(["xdg-open", str(path)])
        except OSError as exc:
            messagebox.showerror(APP_NAME, str(exc))

    def on_close(self) -> None:
        save_config(self.current_config())
        if self.worker is not None:
            self.stop_event.set()
            self.worker.join(timeout=1.0)
        self.root.destroy()


SELF_TEST_REPORT_PATH = HOST_STATE_DIR / "self_test.txt"


def run_self_test() -> int:
    """打包成 --windowed 的 exe 没有控制台, 自检结果同时写到 ~/.codex_pet_host/self_test.txt。"""
    import io as _io
    buffer = _io.StringIO()
    real_stdout = sys.stdout

    class _Tee:
        def write(self, data):
            buffer.write(data)
            try:
                real_stdout.write(data)
            except Exception:
                pass
        def flush(self):
            try:
                real_stdout.flush()
            except Exception:
                pass
    sys.stdout = _Tee()
    try:
        return _run_self_test_body()
    finally:
        sys.stdout = real_stdout
        try:
            HOST_STATE_DIR.mkdir(parents=True, exist_ok=True)
            SELF_TEST_REPORT_PATH.write_text(buffer.getvalue(), encoding="utf-8")
        except OSError:
            pass


def _run_self_test_body() -> int:
    print(f"应用: {APP_NAME}")
    print(f"配置: {CONFIG_PATH}")
    print(f"pyserial: {'OK' if codex_tail.serial is not None else '缺失'}")
    ports = all_serial_ports()
    print(f"串口数量: {len(ports)}")
    for port in ports:
        marker = "Codex" if is_codex_port(port) else "Other"
        print(f"- {marker}: {port_label(port)}")
    print(f"自动识别: {codex_tail.detect_codex_port() or '未找到'}")
    latest = codex_tail.latest_session_file()
    print(f"最新会话: {latest or '未找到'}")
    print(f"数据库: {codex_tail.STATE_DB}")
    print(f"Token 累计: {codex_tail.cumulative_tokens_from_state(0):,}")
    print("可用形象:", ", ".join(codex_tail.available_pet_avatars()))
    print(f"Codex 当前形象: {codex_tail.selected_avatar_from_codex_config() or '未设置'}")
    token_event = codex_tail.latest_token_event()
    print("最新 token_count:", json.dumps(token_event, ensure_ascii=False))
    # Desktop 选择器自动化 (Windows): 打包后的 exe 也要能加载 pywinauto/comtypes
    try:
        backend = desktop_backend()
        if backend is None:
            print("Desktop 自动化: 当前平台不可用 (Windows 需 pywinauto, macOS 需 pyobjc)")
        else:
            print(f"Desktop 自动化 ({backend.__name__}):", json.dumps(backend.diagnose(), ensure_ascii=False))
    except Exception as exc:
        print(f"Desktop 自动化: 异常 {type(exc).__name__}: {exc}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=APP_NAME)
    parser.add_argument("--self-test", action="store_true", help="只检查环境和设备，不打开 UI")
    parser.add_argument("--auto-start", action="store_true", help="打开 UI 后自动启动同步")
    parser.add_argument("--headless", action="store_true", help="静默后台运行，不显示 UI")
    parser.add_argument("--installer", action="store_true", help="打开一键安装部署窗口")
    parser.add_argument("--auto-deploy", action="store_true", help="打开安装部署窗口后自动开始部署")
    parser.add_argument("--install-pm2", action="store_true", help="直接写入 PM2 并注册开机恢复")
    args = parser.parse_args()

    if is_frozen() and not any(vars(args).values()):
        args.install_pm2 = True
    if args.auto_deploy:
        args.installer = True

    if args.self_test:
        return run_self_test()
    if args.install_pm2:
        try:
            print(install_background_host())
            if is_frozen():
                os._exit(0)
            return 0
        except Exception as exc:
            print(f"部署失败: {exc}", file=sys.stderr)
            if is_frozen():
                os._exit(1)
            return 1
    if args.headless:
        lock = acquire_single_instance(show_notice=False)
        if lock is None:
            # 另一个实例(GUI 模式 / 旧 headless / pm2 重启残留)正在抢锁.
            # ⚠️ 不能立即 exit, 否则 PM2 会反复重启形成风暴 (用户感知"重复重启").
            # 进入 watch 模式: 周期性 poll 直到锁可用或被外部 stop 信号终止.
            HOST_LOG_DIR.mkdir(parents=True, exist_ok=True)
            with HOST_LOG_PATH.open("a", encoding="utf-8", buffering=1) as log:
                log.write(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] 检测到已有实例占用锁, 进入 watch 模式 (每 10s 轮询)\n")
            # Windows 下 SIGTERM 不可靠, 用 KeyboardInterrupt 兜底响应 pm2 stop
            try:
                while True:
                    time.sleep(10)
                    lock = acquire_single_instance(show_notice=False)
                    if lock is not None:
                        with HOST_LOG_PATH.open("a", encoding="utf-8", buffering=1) as log:
                            log.write(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] 已抢到锁, 转入正常 headless 服务\n")
                        try:
                            return run_headless()
                        finally:
                            lock.release()
            except KeyboardInterrupt:
                with HOST_LOG_PATH.open("a", encoding="utf-8", buffering=1) as log:
                    log.write(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] watch 模式收到退出信号\n")
                return 0
        try:
            return run_headless()
        finally:
            lock.release()
    if args.installer:
        root = tk.Tk()
        InstallerApp(root, auto_deploy=args.auto_deploy)
        root.mainloop()
        return 0

    lock = acquire_single_instance(show_notice=True)
    if lock is None:
        return 2
    root = tk.Tk()
    try:
        HostApp(root, auto_start=args.auto_start)
        root.mainloop()
    finally:
        lock.release()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
