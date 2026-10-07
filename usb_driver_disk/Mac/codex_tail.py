#!/usr/bin/env python3
"""Tail 当前 Codex 会话 jsonl, 把对话事件推到 ESP32-P4 USB CDC.

用法:
    python tools/codex_tail.py --port COM7

会话路径: %USERPROFILE%\\.codex\\sessions\\YYYY\\MM\\DD\\rollout-*.jsonl
当前会话优先按 state_5.sqlite 的 threads.updated_at 选择 (Windows 上 Codex 持续写入时
rollout 的 mtime 不刷新), 读不到数据库时退回文件 mtime + 文件名时间.

支持的事件 → P4 端协议:
    user_message    → {type: user_message, text} 只更新宠物任务卡
                      (CLI 0.160 起来自 event_msg.item_completed / UserMessage)
    reasoning       → {type: reasoning, text}      只更新宠物任务卡
    function_call   → {type: function_call, text}  只更新宠物任务卡
    tool_result     → {type: tool_result, text}    只更新宠物任务卡
    agent_message   → {type: agent_message, text, time, project, project_icon, project_color}
    token_count     → {type: token_count, total_tokens, primary_percent, secondary_percent,
                       primary_reset, secondary_reset, primary_window_minutes, plan}
    pet_avatar      → {type: pet_avatar, avatar}
                      消息中心只显示 agent_message 正文；其余过程事件不推送
                      total_tokens 来自 state_5.sqlite 历史累计,
                      secondary_percent 为官方账号周(10080 分钟)剩余额度百分比,
                      primary_percent 为账号级短窗口(Plus 的 5 小时)剩余, 无则 -1,
                      primary_window_minutes 为短窗口时长(分钟), 板端据此命名该行,
                      plan 为订阅类型 planType (plus/pro/prolite/...), 未知为空串
    turn_context / thread_settings_applied
                    → {type: session_status, model, effort, tps_tenths, fast, config_effort}
                      effort 为档位 id: none/minimal/low/medium/high/xhigh/max/ultra
                      tps_tenths = 输出 token/秒 ×10 取整, 负值 = 未知
                      fast = config.toml service_tier == "priority" (Desktop 倍速开关)
                      config_effort = config.toml model_reasoning_effort (Desktop 选择器默认值)
    板 → PC: set_effort {effort} / set_fast {on} 由屏幕触摸发出, 上位机写 config.toml
             后回 effort_set {ok, effort, error} / fast_set {ok, on, error}
"""

from __future__ import annotations

import argparse
import hashlib
import json
import logging
import os
import queue
import re
import shutil
import sqlite3
import struct
import subprocess
import sys
import threading
import time
import zlib
from datetime import datetime
from pathlib import Path, PureWindowsPath
from typing import Any

try:
    import tomllib
except ImportError:
    tomllib = None

try:
    import serial  # pyserial
except ImportError:
    serial = None

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")


CODEX_HOME = Path(
    os.environ.get(
        "CODEX_HOME",
        str(Path(os.environ.get("USERPROFILE", str(Path.home()))) / ".codex"),
    )
)


def _resource_root() -> Path:
    """资源文件根目录: PyInstaller 打包后是 _MEIPASS; 源码运行时是仓库根."""
    if getattr(sys, "frozen", False):
        meipass = getattr(sys, "_MEIPASS", None)
        if meipass:
            return Path(meipass)
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parent.parent


ROOT = _resource_root()
SESS_ROOT = CODEX_HOME / "sessions"
STATE_DB = CODEX_HOME / "state_5.sqlite"
CODEX_CONFIG = CODEX_HOME / "config.toml"
CODEX_GLOBAL_STATE = CODEX_HOME / ".codex-global-state.json"
# Desktop 26.9x 起把本地自定义宠物迁到云端, config 只留 pet_<hex>; 迁移表记在全局状态里
CLOUD_PET_MIGRATION_KEY = "migrated-cloud-pet-ids-v1"
CODEX_USB_VID = 0x303A
CODEX_USB_PID = 0x4001
PROTOCOL_VERSION = 5
AVATAR_PROTOCOL_VERSION = 2
PET_PACKAGE_MAGIC = b"CPET"
PET_PACKAGE_VERSION = 2
PET_PACKAGE_HEADER_SIZE = 256
PET_PACKAGE_HEADER_FORMAT = "<4sHHIIHHHHHHIIIIII64s32s108s"
PET_PACKAGE_HEADER_CRC_OFFSET = 48
PET_PACKAGE_CHUNK_SIZE = 8192
SESSION_NAME_RE = re.compile(r"^rollout-(\d{4}-\d{2}-\d{2}T\d{2}-\d{2}-\d{2})")
SESSION_BACKFILL_BYTES = 64 * 1024
TOKEN_EVENT_SCAN_BYTES = 512 * 1024
MODEL_DECL_RE = re.compile(
    r"^\s*(?:[-*]\s*)?(?:\*\*)?(模型名称|核心架构|最新修订)(?:\*\*)?\s*[:：].*$"
)
AVATAR_NAMES = {
    "codex": "Codex",
    "dewey": "Dewey",
    "fireball": "Fireball",
    "rocky": "Rocky",
    "seedy": "Seedy",
    "stacky": "Stacky",
    "bsod": "BSOD",
    "null-signal": "Null Signal",
}
AVATAR_ID_RE = re.compile(r"^[a-z0-9][a-z0-9._-]{0,62}$")
PROJECT_COLORS = [
    0x2563EB,  # blue
    0x059669,  # emerald
    0xD97706,  # amber
    0xDC2626,  # red
    0x7C3AED,  # violet
    0x0891B2,  # cyan
    0xDB2777,  # pink
    0x65A30D,  # lime
]

_SESSION_META_CACHE: dict[str, dict] = {}
_RECENT_SESSIONS_CACHE: dict[tuple[int, int], tuple[float, list[Path]]] = {}
_LATEST_SESSION_CACHE: tuple[float, Path | None] | None = None
_SESSION_ACTIVITY_CACHE: tuple[float, dict[str, float]] | None = None
_SELECTED_AVATAR_CACHE: tuple[tuple | None, str | None] | None = None
_CLOUD_PET_ALIAS_CACHE: tuple[int, dict[str, str]] | None = None
_CUMULATIVE_TOKENS_CACHE: tuple[float, int] | None = None
_ACCOUNT_RATE_LIMIT_CACHE: tuple[float, dict | None] | None = None
_RATE_LIMIT_BACKGROUND = False
_RATE_LIMIT_THREAD: threading.Thread | None = None
_RATE_LIMIT_LOCK = threading.Lock()
_ACCOUNT_RATE_LIMIT_WARNED = False
_UNAVAILABLE_AVATAR_WARNED: set[str] = set()
SESSION_META_SCAN_LINES = 200
SESSION_META_CACHE_LIMIT = 128
SESSION_SCAN_CACHE_SECONDS = 3.0
SESSION_ACTIVITY_ROW_LIMIT = 256
CUMULATIVE_TOKENS_CACHE_SECONDS = 10.0
ACCOUNT_RATE_LIMIT_CACHE_SECONDS = 60.0
CODEX_WEEKLY_WINDOW_MINUTES = 7 * 24 * 60
CODEX_APP_SERVER_DISCOVERY_RETRIES = 2
CODEX_APP_SERVER_MAX_CANDIDATES = 4
CODEX_APP_SERVER_CACHE_KEEP = 2
LOG = logging.getLogger("codex_pet_host")
USAGE_FIELDS = (
    "total_tokens",
    "primary_percent",
    "secondary_percent",
    "primary_reset",
    "secondary_reset",
    "plan",
    "primary_window_minutes",
)

# 状态气泡渐进参数: 只用于 reasoning/function_call 等短状态文本。
# 正式 agent_message 只进入消息中心，避免长回复挤进宠物上方气泡。
TYPEWRITER_DEFAULT_STEP = 14         # 每帧累加多少字符 (字符数, 不区分 ASCII/中文)
TYPEWRITER_DEFAULT_DELAY_MS = 45     # 帧间隔毫秒
TYPEWRITER_DEFAULT_TAIL = 100        # 气泡只显示一行, 取累积文本的尾部这么多字符
TYPEWRITER_MAX_FRAMES = 80           # 过长的 message 截短帧数, 避免推几十秒
USAGE_CACHE_TTL_SECONDS = 5.0  # attach_usage_snapshot 的 TTL, 避免每条事件都扫盘 + 读 sqlite
# rate limit / 累计 token 都是账号级数据, 全局只有一份, 不按项目隔离;
# 项目名称/图标/颜色是展示标签, 由各事件自身携带, 与额度数据无关.
_USAGE_CACHE: tuple[float, dict] | None = None

# 百分比协议 (与固件 codex_link.c 的 PERCENT_UNKNOWN 一致):
# 0-100 为真实剩余比例 (0 = 已耗尽), 负值 = 未知, 设备端保留上次显示且不告警.
PERCENT_UNKNOWN = -1


def detect_codex_port() -> str | None:
    """自动查找固件暴露的 Codex USB CDC 串口."""
    ports = list_codex_ports()
    if not ports:
        return None
    return ports[0].device


def list_codex_ports() -> list:
    """返回所有匹配 Codex USB VID/PID 的串口对象."""
    if serial is None:
        return []
    from serial.tools import list_ports

    matches = []
    for port in list_ports.comports():
        if port.vid == CODEX_USB_VID and port.pid == CODEX_USB_PID:
            matches.append(port)
    return matches


def shorten(text: str, limit: int) -> str:
    text = text.strip()
    if len(text) <= limit:
        return text
    return text[:limit - 3] + "..."


def clean_agent_message(text: str) -> str:
    """去掉项目 Agent 声明头，只保留真正要显示到屏幕的回复内容."""
    lines = text.strip().splitlines()
    while lines and (not lines[0].strip() or MODEL_DECL_RE.match(lines[0])):
        lines.pop(0)
    return "\n".join(lines).strip()


def task_title(text: str) -> str:
    for line in text.splitlines():
        line = line.strip()
        if line:
            return shorten(line, 42)
    return "Codex 任务"


def normalize_avatar_id(avatar_id: str | None) -> str:
    if not avatar_id:
        return "codex"
    avatar_id = avatar_id.strip().lower()
    if avatar_id.startswith("custom:"):
        avatar_id = avatar_id.removeprefix("custom:")
    avatar_id = avatar_id.replace("_", "-")
    return avatar_id if AVATAR_ID_RE.match(avatar_id) else "codex"


def pet_avatar_event(avatar_id: str | None, *, source: str | None = None) -> dict:
    event = {"type": "pet_avatar", "avatar": normalize_avatar_id(avatar_id)}
    if source:
        event["source"] = source
    return event


def pet_display_name(avatar_id: str | None) -> str:
    avatar_id = normalize_avatar_id(avatar_id)
    if avatar_id in AVATAR_NAMES:
        return AVATAR_NAMES[avatar_id]
    return avatar_id.replace("-", " ").replace("_", " ").title()


def available_pet_avatars() -> dict[str, str]:
    """返回内置素材包和用户自定义素材包中可同步的形象。"""
    avatars = dict(AVATAR_NAMES)
    for directory in pet_package_dirs():
        if not directory.is_dir():
            continue
        for path in directory.glob("*.cpet"):
            avatar_id = normalize_avatar_id(path.stem)
            avatars.setdefault(avatar_id, pet_display_name(avatar_id))
    return avatars


def pet_package_dirs() -> tuple[Path, ...]:
    """用户包优先于程序内置包，便于替换同 ID 的形象。"""
    return (
        CODEX_HOME / "avatar_assets",
        ROOT / "assets" / "codex_pets" / "packages",
    )


def pet_package_path(avatar_id: str | None) -> Path | None:
    avatar_id = normalize_avatar_id(avatar_id)
    for directory in pet_package_dirs():
        path = directory / f"{avatar_id}.cpet"
        if path.is_file():
            return path
    return None


_PET_PACKAGE_CACHE: dict[str, tuple[tuple[int, int], dict]] = {}
_PET_PACKAGE_CACHE_LIMIT = 8


def _read_package_bytes(path: Path) -> bytes:
    return path.read_bytes()


def pet_package_info(avatar_id: str | None) -> dict | None:
    """读取并完整验证 CPET 包，返回同步所需元数据。

    上位机每 0.5 秒轮询一次形象, 包有 600 KiB 且要算 CRC32 + SHA-256;
    按 (大小, mtime) 签名缓存, 文件没变就直接复用, 不再每轮重读重算。"""
    path = pet_package_path(avatar_id)
    if path is None:
        return None
    stat = path.stat()
    signature = (stat.st_size, stat.st_mtime_ns)
    cached = _PET_PACKAGE_CACHE.get(str(path))
    if cached and cached[0] == signature:
        return dict(cached[1])
    info = _parse_pet_package(path, avatar_id, stat)
    _PET_PACKAGE_CACHE[str(path)] = (signature, info)
    while len(_PET_PACKAGE_CACHE) > _PET_PACKAGE_CACHE_LIMIT:
        _PET_PACKAGE_CACHE.pop(next(iter(_PET_PACKAGE_CACHE)))
    return dict(info)


def _parse_pet_package(path: Path, avatar_id: str | None, stat: os.stat_result) -> dict:
    data = _read_package_bytes(path)
    if len(data) < PET_PACKAGE_HEADER_SIZE:
        raise ValueError(f"宠物素材包过短: {path}")
    header = data[:PET_PACKAGE_HEADER_SIZE]
    values = struct.unpack(PET_PACKAGE_HEADER_FORMAT, header)
    package_avatar = values[17].split(b"\0", 1)[0].decode("ascii", "strict")
    total_size = int(values[3])
    payload_crc = int(values[15])
    header_crc = int(values[16])
    content_sha = bytes(values[18])
    if (values[0] != PET_PACKAGE_MAGIC or values[1] != PET_PACKAGE_VERSION or
            values[2] != PET_PACKAGE_HEADER_SIZE or total_size != len(data)):
        raise ValueError(f"宠物素材包头无效: {path}")
    header_for_crc = bytearray(header)
    struct.pack_into("<I", header_for_crc, PET_PACKAGE_HEADER_CRC_OFFSET, 0)
    if zlib.crc32(header_for_crc) & 0xFFFFFFFF != header_crc:
        raise ValueError(f"宠物素材包头 CRC 错误: {path}")
    payload = data[PET_PACKAGE_HEADER_SIZE:]
    if zlib.crc32(payload) & 0xFFFFFFFF != payload_crc:
        raise ValueError(f"宠物素材包载荷 CRC 错误: {path}")
    if hashlib.sha256(payload).digest() != content_sha:
        raise ValueError(f"宠物素材包 SHA-256 错误: {path}")
    if normalize_avatar_id(package_avatar) != normalize_avatar_id(avatar_id):
        raise ValueError(f"宠物素材包 ID 不匹配: {path}")
    return {
        "path": path,
        "source": "custom" if path.parent == pet_package_dirs()[0] else "builtin",
        "avatar": package_avatar,
        "size": total_size,
        "sha256": content_sha.hex(),
        "asset_key": (str(path), stat.st_mtime_ns, total_size, content_sha.hex()),
        "data": data,
    }


def pet_asset_key(avatar_id: str | None, package: dict | None) -> tuple:
    """同步后记录的素材键。没有本地 .cpet 包时按固件内置形象记键,
    上位机据此判断"已同步过", 避免每个轮询周期都重发 pet_avatar。"""
    if package:
        return tuple(package["asset_key"])
    return ("builtin", normalize_avatar_id(avatar_id))


def available_avatar_or_codex(avatar_id: str | None) -> str:
    avatar_id = normalize_avatar_id(avatar_id)
    if avatar_id in available_pet_avatars():
        return avatar_id
    if avatar_id not in _UNAVAILABLE_AVATAR_WARNED:
        LOG.warning("宠物形象不可用，回退到 Codex: %s", avatar_id)
        _UNAVAILABLE_AVATAR_WARNED.add(avatar_id)
    return "codex"


def find_nested_key(data: Any, key: str) -> Any:
    if isinstance(data, dict):
        if key in data:
            return data[key]
        for value in data.values():
            found = find_nested_key(value, key)
            if found is not None:
                return found
    return None


# Codex Desktop 26.930 / CLI 0.160 的 models_cache.json: 主力模型支持
# low/medium/high/xhigh/max/ultra 六档, xhigh、max、ultra 是三个不同档位, 不能合并。
# none/minimal 仍是合法 id (Desktop 文案 "无"/"极低"), 当前模型列表里未出现。
CODEX_EFFORT_LEVELS = ("none", "minimal", "low", "medium", "high", "xhigh", "max", "ultra")
CODEX_EFFORT_ALIASES: dict[str, str] = {}
# Desktop zh-CN 文案 (app.asar 中 composer.mode.local.reasoning.*.label) -> 档位 id;
# 同时收录 26.8 时代的旧文案 (最低/标准/深度/超高), 便于新旧版本 Desktop 共存。
CODEX_EFFORT_LABEL_IDS = {
    "无": "none",
    "极低": "minimal", "最低": "minimal",
    "轻度": "low", "低": "low",
    "中": "medium", "标准": "medium",
    "高": "high", "深度": "high",
    "极高": "xhigh",
    "Max": "max",
    "Ultra": "ultra", "超高": "ultra",
    "持续": "persistent",
}
# Desktop 的"倍速"开关写入 config.toml 的值; 关闭时写回 default。
CODEX_FAST_SERVICE_TIER = "priority"
CODEX_DEFAULT_SERVICE_TIER = "default"

_CONFIG_TOP_CACHE: tuple[int, dict] | None = None


def read_codex_config_top() -> dict:
    """config.toml 第一个 [section] 之前的顶层字符串键 (model/effort/service_tier)。

    Desktop 改选择器或倍速开关时会写这里, 按 mtime 缓存, 每次心跳 stat 一下即可。"""
    global _CONFIG_TOP_CACHE
    try:
        stat = CODEX_CONFIG.stat()
    except OSError:
        return {}
    if _CONFIG_TOP_CACHE and _CONFIG_TOP_CACHE[0] == stat.st_mtime_ns:
        return _CONFIG_TOP_CACHE[1]
    values: dict = {}
    try:
        text = CODEX_CONFIG.read_text(encoding="utf-8-sig")
    except OSError:
        return {}
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("["):
            break
        match = re.match(r'^([A-Za-z_][\w.-]*)\s*=\s*"([^"]*)"', stripped)
        if match:
            values[match.group(1)] = match.group(2)
    _CONFIG_TOP_CACHE = (stat.st_mtime_ns, values)
    return values


def codex_fast_mode_enabled() -> bool | None:
    tier = read_codex_config_top().get("service_tier")
    if tier is None:
        return None
    return tier == CODEX_FAST_SERVICE_TIER


def set_codex_fast_mode(on: bool, path: Path | None = None) -> bool:
    write_codex_config_value(
        "service_tier",
        CODEX_FAST_SERVICE_TIER if on else CODEX_DEFAULT_SERVICE_TIER, path)
    return bool(on)


def write_codex_config_value(key: str, value: str,
                             path: Path | None = None) -> Path:
    """改写 config.toml 顶层的一个字符串键, 其余内容原样保留。

    只在第一个 [section] 之前的顶层区域查找; 没有就插到 model = 行后面,
    再没有就插到文件开头。临时文件 + os.replace 原子写入, 避免 Codex 读到半截。"""
    target = path or CODEX_CONFIG
    try:
        text = target.read_text(encoding="utf-8-sig")
    except FileNotFoundError:
        text = ""
    lines = text.splitlines()
    top_end = len(lines)
    for index, line in enumerate(lines):
        if line.lstrip().startswith("["):
            top_end = index
            break
    new_line = f'{key} = "{value}"'
    replaced = False
    for index in range(top_end):
        stripped = lines[index].lstrip()
        if stripped.startswith(f"{key} ") or stripped.startswith(f"{key}="):
            lines[index] = new_line
            replaced = True
            break
    if not replaced:
        insert_at = 0
        for index in range(top_end):
            stripped = lines[index].lstrip()
            if stripped.startswith("model ") or stripped.startswith("model="):
                insert_at = index + 1
                break
        lines.insert(insert_at, new_line)
    output = "\n".join(lines)
    if text.endswith("\n") or not text:
        output += "\n"
    target.parent.mkdir(parents=True, exist_ok=True)
    temp = target.with_name(f"{target.name}.{os.getpid()}.tmp")
    temp.write_text(output, encoding="utf-8")
    os.replace(temp, target)
    if target == CODEX_CONFIG:
        global _CONFIG_TOP_CACHE
        _CONFIG_TOP_CACHE = None
    return target


def remove_codex_config_value(key: str, path: Path | None = None) -> Path:
    """删除 config.toml 顶层的一个键，section 内同名键保持不变。"""
    target = path or CODEX_CONFIG
    try:
        text = target.read_text(encoding="utf-8-sig")
    except FileNotFoundError:
        return target
    lines = text.splitlines()
    top_end = len(lines)
    for index, line in enumerate(lines):
        if line.lstrip().startswith("["):
            top_end = index
            break
    key_re = re.compile(rf"^\s*{re.escape(key)}\s*=")
    output_lines = [
        line for index, line in enumerate(lines)
        if index >= top_end or not key_re.match(line)
    ]
    if len(output_lines) == len(lines):
        return target
    output = "\n".join(output_lines)
    if text.endswith("\n"):
        output += "\n"
    temp = target.with_name(f"{target.name}.{os.getpid()}.tmp")
    temp.write_text(output, encoding="utf-8")
    os.replace(temp, target)
    if target == CODEX_CONFIG:
        global _CONFIG_TOP_CACHE
        _CONFIG_TOP_CACHE = None
    return target


def restore_codex_config_value(key: str, previous: str | None,
                               path: Path | None = None) -> Path:
    """恢复切换前的顶层配置；原先不存在时删除刚插入的键。"""
    if previous is None:
        return remove_codex_config_value(key, path)
    return write_codex_config_value(key, previous, path)


def set_codex_reasoning_effort(effort: str, path: Path | None = None) -> str:
    """校验并写入 model_reasoning_effort; 返回规范化后的值, 非法值抛 ValueError。"""
    normalized = str(effort or "").strip().lower()
    normalized = CODEX_EFFORT_ALIASES.get(normalized, normalized)
    if normalized not in CODEX_EFFORT_LEVELS:
        raise ValueError(f"不支持的推理强度: {effort!r}")
    write_codex_config_value("model_reasoning_effort", normalized, path)
    return normalized


def cloud_pet_aliases() -> dict[str, str]:
    """云端宠物 ID -> 迁移前的本地形象 ID, 例如 pet_6abc… -> custom:doraemon。

    迁移表位于 electron-persisted-atom-state 之下 (26.930 实测), 按账号分组:
    {"[账号ID, 用户ID]": {"custom:doraemon": "pet_6abc…"}}。按键名递归查找,
    不依赖嵌套层级。全局状态文件约 1 MiB, 只在 mtime 变化时重新解析。"""
    global _CLOUD_PET_ALIAS_CACHE
    try:
        signature = CODEX_GLOBAL_STATE.stat().st_mtime_ns
    except OSError:
        return {}
    if _CLOUD_PET_ALIAS_CACHE and _CLOUD_PET_ALIAS_CACHE[0] == signature:
        return _CLOUD_PET_ALIAS_CACHE[1]
    aliases: dict[str, str] = {}
    try:
        data = json.loads(CODEX_GLOBAL_STATE.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError):
        data = None
    migrated = find_nested_key(data, CLOUD_PET_MIGRATION_KEY)
    if isinstance(migrated, dict):
        for per_account in migrated.values():
            if not isinstance(per_account, dict):
                continue
            for local_id, cloud_id in per_account.items():
                if isinstance(local_id, str) and isinstance(cloud_id, str) and cloud_id.strip():
                    aliases[cloud_id.strip().lower()] = local_id
    _CLOUD_PET_ALIAS_CACHE = (signature, aliases)
    return aliases


def resolve_codex_avatar_id(avatar_id: str | None) -> str | None:
    """把 config 里的云端宠物 ID 还原成本地形象 ID; 必须在 normalize 之前调用,
    normalize 会把 pet_ 改写成 pet-。没有迁移记录的云端宠物原样返回。"""
    if not avatar_id:
        return avatar_id
    return cloud_pet_aliases().get(avatar_id.strip().lower(), avatar_id)


def _file_signature(path: Path) -> int | None:
    try:
        return path.stat().st_mtime_ns
    except OSError:
        return None


def selected_avatar_from_codex_config() -> str | None:
    """读取 Codex 客户端当前选择的宠物形象."""
    global _SELECTED_AVATAR_CACHE
    config_signature = _file_signature(CODEX_CONFIG)
    if config_signature is None:
        _SELECTED_AVATAR_CACHE = (None, None)
        return None
    # 迁移表可能晚于 config 写入, 两个文件任一变化都要重新解析
    signature = (config_signature, _file_signature(CODEX_GLOBAL_STATE))
    if _SELECTED_AVATAR_CACHE and _SELECTED_AVATAR_CACHE[0] == signature:
        return _SELECTED_AVATAR_CACHE[1]

    try:
        if tomllib is not None:
            try:
                text_for_toml = CODEX_CONFIG.read_text(encoding="utf-8-sig")
                value = find_nested_key(tomllib.loads(text_for_toml), "selected-avatar-id")
                if isinstance(value, str):
                    avatar = normalize_avatar_id(resolve_codex_avatar_id(value))
                    _SELECTED_AVATAR_CACHE = (signature, avatar)
                    return avatar
            except tomllib.TOMLDecodeError:
                pass

        text = CODEX_CONFIG.read_text(encoding="utf-8-sig")
    except OSError:
        return None

    match = re.search(r'(?m)^\s*selected-avatar-id\s*=\s*["\']([^"\']+)["\']', text)
    if not match:
        _SELECTED_AVATAR_CACHE = (signature, None)
        return None
    avatar = normalize_avatar_id(resolve_codex_avatar_id(match.group(1)))
    _SELECTED_AVATAR_CACHE = (signature, avatar)
    return avatar


def stable_hash(text: str) -> int:
    value = 2166136261
    for byte in text.encode("utf-8", "ignore"):
        value ^= byte
        value = (value * 16777619) & 0xFFFFFFFF
    return value


def project_name_from_cwd(cwd: str | None) -> str:
    if not cwd:
        return "Codex"
    cwd = cwd.strip()
    if "\\" in cwd or re.match(r"^[A-Za-z]:", cwd):
        name = PureWindowsPath(cwd).name
    else:
        name = Path(cwd).name
    return name or "Codex"


def project_icon_for(name: str) -> str:
    for ch in name:
        if ch.isalnum():
            return ch.upper()
    return "C"


def project_key_from_cwd(cwd: str | None) -> str:
    return (cwd or project_name_from_cwd(cwd)).strip() or "Codex"


def project_color_for_key(key: str, used_indexes: set[int] | None = None) -> int:
    preferred = stable_hash(key) % len(PROJECT_COLORS)
    if used_indexes is None or preferred not in used_indexes:
        return PROJECT_COLORS[preferred]
    for offset in range(1, len(PROJECT_COLORS)):
        index = (preferred + offset) % len(PROJECT_COLORS)
        if index not in used_indexes:
            return PROJECT_COLORS[index]
    return PROJECT_COLORS[preferred]


def project_meta_from_cwd(cwd: str | None, project_color: int | None = None) -> dict:
    name = project_name_from_cwd(cwd)
    color_key = cwd or name
    return {
        "project": name,
        "project_icon": project_icon_for(name),
        "project_color": project_color if project_color is not None else project_color_for_key(color_key),
    }


def session_cwd(path: Path | None) -> str | None:
    if path is None:
        return None
    key = str(path)
    cached = _SESSION_META_CACHE.get(key)
    try:
        stat = path.stat()
        signature = (stat.st_size, stat.st_mtime_ns)
    except FileNotFoundError:
        return None
    if cached and cached.get("signature") == signature:
        return cached.get("cwd")
    if cached and cached.get("has_cwd"):
        return cached.get("cwd")

    cwd = None
    internal_review = False
    try:
        with path.open("rb") as f:
            for _, line in zip(range(SESSION_META_SCAN_LINES), f):
                if not line.strip():
                    continue
                raw = json.loads(line.decode("utf-8", "replace"))
                if raw.get("type") == "session_meta":
                    payload = raw.get("payload") or {}
                    cwd = payload.get("cwd")
                    source = payload.get("source")
                    subagent = source.get("subagent") if isinstance(source, dict) else None
                    internal_review = isinstance(subagent, dict) and subagent.get("other") == "guardian"
                    break
    except (OSError, json.JSONDecodeError):
        cwd = None

    _SESSION_META_CACHE[key] = {
        "cwd": cwd,
        "signature": signature,
        "has_cwd": bool(cwd),
        "internal_review": internal_review,
    }
    while len(_SESSION_META_CACHE) > SESSION_META_CACHE_LIMIT:
        _SESSION_META_CACHE.pop(next(iter(_SESSION_META_CACHE)))
    return cwd


def is_internal_review_session(path: Path) -> bool:
    """审批器会写独立会话；它不属于用户任务，不能抢占屏幕消息与模型状态。"""
    session_cwd(path)
    return bool(_SESSION_META_CACHE.get(str(path), {}).get("internal_review"))


def active_project_color_for(cwd: str | None, path: Path | None = None) -> int:
    target_key = project_key_from_cwd(cwd)
    active_keys = {target_key}
    for active_path in recent_session_files(limit=len(PROJECT_COLORS)):
        active_cwd = session_cwd(active_path)
        active_keys.add(project_key_from_cwd(active_cwd))

    mapping: dict[str, int] = {}
    used_indexes: set[int] = set()
    for key in sorted(active_keys, key=lambda item: (stable_hash(item) % len(PROJECT_COLORS), item)):
        preferred = stable_hash(key) % len(PROJECT_COLORS)
        color = project_color_for_key(key, used_indexes)
        mapping[key] = color
        used_indexes.add(PROJECT_COLORS.index(color))
        if preferred in used_indexes and len(used_indexes) >= len(PROJECT_COLORS):
            break

    return mapping.get(target_key, project_color_for_key(target_key))


def session_project_meta(path: Path | None) -> dict:
    if path is None:
        return project_meta_from_cwd(None)
    cwd = session_cwd(path)
    color = active_project_color_for(cwd, path)
    return project_meta_from_cwd(cwd, color)


def with_project(event: dict, project_meta: dict | None = None) -> dict:
    meta = project_meta or project_meta_from_cwd(None)
    out = dict(event)
    for key, value in meta.items():
        out.setdefault(key, value)
    return out


def latest_session_file() -> Path | None:
    """选择当前正在写入的 Codex 会话文件，优先看修改时间."""
    global _LATEST_SESSION_CACHE
    now = time.monotonic()
    if (_LATEST_SESSION_CACHE and
            now - _LATEST_SESSION_CACHE[0] < SESSION_SCAN_CACHE_SECONDS):
        return _LATEST_SESSION_CACHE[1]
    if not SESS_ROOT.exists():
        _LATEST_SESSION_CACHE = (now, None)
        return None
    cands = list(SESS_ROOT.glob("**/rollout-*.jsonl"))
    if not cands:
        _LATEST_SESSION_CACHE = (now, None)
        return None
    latest = next((path for path in sorted(cands, key=session_sort_key, reverse=True)
                   if not is_internal_review_session(path)), None)
    _LATEST_SESSION_CACHE = (now, latest)
    return latest


def recent_session_files(limit: int = 6, max_age_seconds: int = 12 * 60 * 60) -> list[Path]:
    """返回最近活跃的会话文件, 用于同时监听多个项目."""
    now_mono = time.monotonic()
    key = (int(limit), int(max_age_seconds))
    cached = _RECENT_SESSIONS_CACHE.get(key)
    if cached and now_mono - cached[0] < SESSION_SCAN_CACHE_SECONDS:
        return list(cached[1])
    if not SESS_ROOT.exists():
        _RECENT_SESSIONS_CACHE[key] = (now_mono, [])
        return []
    now = time.time()
    cands = []
    for path in SESS_ROOT.glob("**/rollout-*.jsonl"):
        if now - session_last_activity(path) <= max_age_seconds:
            cands.append(path)
    cands.sort(key=session_sort_key, reverse=True)
    result = []
    for path in cands:
        if len(result) >= limit:
            break
        if not is_internal_review_session(path):
            result.append(path)
    _RECENT_SESSIONS_CACHE[key] = (now_mono, result)
    return list(result)


def _session_path_key(path: str | Path) -> str:
    text = str(path)
    if text.startswith("\\\\?\\"):
        text = text[4:]
    return os.path.normcase(os.path.abspath(text))


def _epoch_seconds(value: Any) -> float:
    try:
        number = float(value)
    except (TypeError, ValueError):
        return 0.0
    # 兼容毫秒时间戳: 2001 年以后的秒级时间戳不会超过 1e11
    return number / 1000.0 if number > 1e11 else number


def session_activity_times() -> dict[str, float]:
    """state_5.sqlite 中各线程 rollout 的最后活动时间 (秒), 键为规范化后的文件路径。

    Windows 上 Codex 一直持有 rollout 句柄追加写入, 文件 mtime 可能停留在打开时刻
    (实测线程 10:52 仍在写, mtime 停在 07:44), 只按 mtime 会选错当前会话。
    数据库不可用时返回空表, 调用方退回 mtime。"""
    global _SESSION_ACTIVITY_CACHE
    now = time.monotonic()
    if (_SESSION_ACTIVITY_CACHE and
            now - _SESSION_ACTIVITY_CACHE[0] < SESSION_SCAN_CACHE_SECONDS):
        return _SESSION_ACTIVITY_CACHE[1]
    times: dict[str, float] = {}
    if STATE_DB.exists():
        try:
            con = sqlite3.connect(f"file:{STATE_DB.as_posix()}?mode=ro", uri=True, timeout=0.2)
            try:
                columns = {row[1] for row in con.execute("PRAGMA table_info(threads)")}
                if {"rollout_path", "updated_at"} <= columns:
                    rows = con.execute(
                        "SELECT rollout_path, updated_at FROM threads "
                        "WHERE rollout_path IS NOT NULL AND rollout_path != '' "
                        "ORDER BY updated_at DESC LIMIT ?",
                        (SESSION_ACTIVITY_ROW_LIMIT,)).fetchall()
                    for rollout_path, updated_at in rows:
                        stamp = _epoch_seconds(updated_at)
                        if stamp > 0:
                            times[_session_path_key(rollout_path)] = stamp
            finally:
                con.close()
        except sqlite3.Error as exc:
            LOG.debug("读取会话活动时间失败, 退回文件 mtime: %s", exc)
    _SESSION_ACTIVITY_CACHE = (now, times)
    return times


def session_last_activity(path: Path) -> float:
    """会话最后活动时间: 文件 mtime 与数据库 updated_at 取较新者, 新建线程尚未入库也不会漏掉。"""
    try:
        mtime = path.stat().st_mtime
    except FileNotFoundError:
        mtime = 0.0
    return max(mtime, session_activity_times().get(_session_path_key(path), 0.0))


def session_sort_key(path: Path) -> tuple[float, str]:
    activity = session_last_activity(path)
    match = SESSION_NAME_RE.match(path.name)
    if match:
        return activity, match.group(1)
    return activity, ""


def recent_start_offset(path: Path, max_bytes: int = SESSION_BACKFILL_BYTES) -> int:
    """返回靠近文件尾部的安全行起点，用于切会话时补读最近事件."""
    size = path.stat().st_size
    if size <= max_bytes:
        return 0
    start = size - max_bytes
    with path.open("rb") as f:
        f.seek(start)
        f.readline()
        return f.tell()


def remaining_percent(limit: dict) -> int | None:
    """把 Codex rate limit 转成剩余额度百分比.

    当前 Codex 事件提供 used_percent；这里兼容 remaining_percent/remaining_pct，
    避免上游字段口径调整后屏幕直接掉到 0% 或 100%。
    缺少额度字段时返回 None，不能按 0% 已用处理，否则会误显示 100%。
    """
    for key in ("remaining_percent", "remaining_pct"):
        value = limit.get(key)
        if value is not None:
            try:
                return max(0, min(100, int(round(float(value)))))
            except (TypeError, ValueError):
                break
    if limit.get("used_percent") is None:
        return None
    try:
        used = float(limit.get("used_percent"))
    except (TypeError, ValueError):
        return None
    remaining = round(100 - used)
    return max(0, min(100, int(remaining)))


def reset_label(limit: dict) -> str:
    resets_at = limit.get("resets_at")
    if not resets_at:
        return "--"
    try:
        dt = datetime.fromtimestamp(int(resets_at))
    except (OSError, OverflowError, TypeError, ValueError):
        return "--"

    window_minutes = int(limit.get("window_minutes") or 0)
    if window_minutes <= 24 * 60:
        return dt.strftime("%H:%M")
    return f"{dt.month}月{dt.day}日"


def _windows_appx_codex_candidates() -> list[Path]:
    """从当前用户 AppX 仓库读取 Codex 安装目录，不依赖 PM2 启动时的 PATH。"""
    if not sys.platform.startswith("win"):
        return []
    try:
        import winreg
    except ImportError:
        return []

    repository = (
        r"Software\Classes\Local Settings\Software\Microsoft\Windows"
        r"\CurrentVersion\AppModel\Repository\Packages"
    )
    candidates: list[Path] = []
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, repository) as packages:
            index = 0
            while True:
                try:
                    package_name = winreg.EnumKey(packages, index)
                except OSError:
                    break
                index += 1
                if not package_name.startswith("OpenAI.Codex_"):
                    continue
                try:
                    with winreg.OpenKey(packages, package_name) as package:
                        root, _ = winreg.QueryValueEx(package, "PackageRootFolder")
                except OSError:
                    continue
                candidates.append(
                    Path(str(root)) / "app" / "resources" / "codex.exe"
                )
    except OSError:
        return []
    return candidates


def _windows_running_codex_candidates() -> list[Path]:
    """AppX 仓库不可访问时，从正在运行的 Codex 进程取得当前镜像路径。"""
    if not sys.platform.startswith("win"):
        return []
    creation_flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    command = (
        "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8;"
        "Get-CimInstance Win32_Process -Filter \"Name='codex.exe'\" | "
        "ForEach-Object { $_.ExecutablePath }"
    )
    try:
        completed = subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=4,
            creationflags=creation_flags,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return []
    return [Path(line.strip()) for line in completed.stdout.splitlines() if line.strip()]


# VS Code Codex 扩展按平台分目录发布，扩展名和内层三元组都不一样。
_VSCODE_CODEX_GLOBS: dict[str, tuple[str, ...]] = {
    "win32": ("openai.chatgpt-*-win32-x64/bin/windows-x86_64/codex.exe",),
    "darwin": (
        "openai.chatgpt-*-darwin-arm64/bin/aarch64-apple-darwin/codex",
        "openai.chatgpt-*-darwin-x64/bin/x86_64-apple-darwin/codex",
    ),
    "linux": (
        "openai.chatgpt-*-linux-x64/bin/x86_64-unknown-linux-musl/codex",
        "openai.chatgpt-*-linux-arm64/bin/aarch64-unknown-linux-musl/codex",
    ),
}


def _vscode_codex_globs() -> tuple[str, ...]:
    if sys.platform.startswith("win"):
        return _VSCODE_CODEX_GLOBS["win32"]
    if sys.platform == "darwin":
        return _VSCODE_CODEX_GLOBS["darwin"]
    return _VSCODE_CODEX_GLOBS["linux"]


def _vscode_codex_candidates() -> list[Path]:
    """查找 VS Code Codex 扩展自带的 app-server，作为桌面版之外的后备。"""
    extension_root = Path.home() / ".vscode" / "extensions"
    candidates: list[Path] = []
    for pattern in _vscode_codex_globs():
        try:
            candidates.extend(extension_root.glob(pattern))
        except OSError:
            continue
    return candidates


def _macos_codex_app_candidates() -> list[Path]:
    """macOS 上 Codex Desktop 装成 .app，可执行文件不在 PATH 里。"""
    if sys.platform != "darwin":
        return []
    roots = (
        Path("/Applications"),
        Path.home() / "Applications",
    )
    candidates: list[Path] = []
    for root in roots:
        for app in ("Codex.app", "ChatGPT.app"):
            bundle = root / app / "Contents" / "Resources"
            candidates.append(bundle / "codex")
            candidates.append(bundle / "app" / "resources" / "codex")
    return candidates


def _path_sort_mtime(path: Path) -> int:
    try:
        return path.stat().st_mtime_ns
    except OSError:
        return 0


def _codex_app_server_candidates() -> list[Path]:
    """按可靠性顺序查找可提供 account/rateLimits/read 的 Codex 程序。"""
    candidates: list[Path] = []
    override = os.environ.get("CODEX_APP_SERVER_BIN")
    if override:
        candidates.append(Path(override))

    if sys.platform.startswith("win"):
        appx = _windows_appx_codex_candidates()
        appx.sort(key=_path_sort_mtime, reverse=True)
        candidates.extend(appx)
        if not any(path.is_file() for path in appx):
            candidates.extend(_windows_running_codex_candidates())

    mac_app = _macos_codex_app_candidates()
    mac_app.sort(key=_path_sort_mtime, reverse=True)
    candidates.extend(mac_app)

    vscode = _vscode_codex_candidates()
    vscode.sort(key=_path_sort_mtime, reverse=True)
    candidates.extend(vscode)

    for name in ("codex.exe", "codex"):
        found = shutil.which(name)
        if found:
            path = Path(found)
            # Codex Desktop 同时带有无扩展文件和 codex.exe，Windows 使用后者。
            sibling_exe = path.with_name("codex.exe")
            candidates.append(sibling_exe if sibling_exe.exists() else path)

    cache_dir = Path.home() / ".codex_pet_host" / "runtime"
    try:
        cached = [path for path in cache_dir.glob("codex-app-server*")
                  if path.is_file()]
    except OSError:
        cached = []
    cached.sort(key=_path_sort_mtime, reverse=True)
    candidates.extend(cached)

    result: list[Path] = []
    seen: set[str] = set()
    for path in candidates:
        try:
            absolute = path.expanduser().absolute()
            is_file = absolute.is_file()
        except OSError:
            continue
        key = os.path.normcase(str(absolute))
        if key not in seen and is_file:
            seen.add(key)
            result.append(absolute)
    return result


def _cached_app_server_path(source: Path, source_stat: os.stat_result) -> Path:
    """按来源版本生成稳定缓存名，升级时不覆盖可能正在运行的旧文件。"""
    identity = (
        f"{os.path.normcase(str(source.absolute()))}|"
        f"{source_stat.st_size}|{source_stat.st_mtime_ns}"
    )
    digest = hashlib.sha256(identity.encode("utf-8")).hexdigest()[:16]
    return Path.home() / ".codex_pet_host" / "runtime" / f"codex-app-server-{digest}.exe"


def _prepare_codex_app_server_binary(source: Path) -> Path | None:
    """WindowsApps 程序复制到版本化缓存；其他来源直接使用。"""
    if not sys.platform.startswith("win") or "windowsapps" not in str(source).lower():
        return source

    try:
        source_stat = source.stat()
        cache_path = _cached_app_server_path(source, source_stat)
        if cache_path.exists() and cache_path.stat().st_size == source_stat.st_size:
            return cache_path
        cache_path.parent.mkdir(parents=True, exist_ok=True)
        temp_path = cache_path.with_name(f"{cache_path.name}.{os.getpid()}.new")
        try:
            temp_path.unlink()
        except FileNotFoundError:
            pass
        shutil.copy2(source, temp_path)
        os.replace(temp_path, cache_path)
        return cache_path
    except OSError as exc:
        LOG.warning("复制 Codex app-server 到版本缓存失败，来源=%s，原因=%s", source, exc)
        return None


def _prepared_codex_app_server_candidates() -> list[Path]:
    """准备所有可执行候选；单个来源失败时继续尝试下一来源。"""
    prepared: list[Path] = []
    seen: set[str] = set()
    for source in _codex_app_server_candidates():
        executable = _prepare_codex_app_server_binary(source)
        if executable is None:
            continue
        key = os.path.normcase(str(executable.absolute()))
        if key in seen:
            continue
        seen.add(key)
        prepared.append(executable)
        if len(prepared) >= CODEX_APP_SERVER_MAX_CANDIDATES:
            break
    return prepared


def _request_rate_limits_once(executable: Path,
                              timeout_seconds: float) -> dict | None:
    """通过一个确定的 app-server 程序读取账号额度。"""
    creation_flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    process = None
    stderr_tail: list[str] = []
    try:
        process = subprocess.Popen(
            [str(executable), "app-server"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            creationflags=creation_flags,
        )
        assert process.stdin is not None
        assert process.stdout is not None
        assert process.stderr is not None

        output: queue.Queue[str | None] = queue.Queue()

        def read_output() -> None:
            try:
                for line in process.stdout:
                    output.put(line)
            finally:
                output.put(None)

        threading.Thread(target=read_output, daemon=True).start()

        def read_error() -> None:
            for line in process.stderr:
                stderr_tail.append(line.strip())
                if len(stderr_tail) > 8:
                    del stderr_tail[0]

        threading.Thread(target=read_error, daemon=True).start()

        def send_message(message: dict) -> None:
            process.stdin.write(json.dumps(message, separators=(",", ":")) + "\n")
            process.stdin.flush()

        def wait_response(request_id: int, deadline: float) -> dict | None:
            while time.monotonic() < deadline:
                remaining = max(0.05, deadline - time.monotonic())
                try:
                    line = output.get(timeout=remaining)
                except queue.Empty:
                    return None
                if line is None:
                    return None
                try:
                    message = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if message.get("id") == request_id:
                    return message
            return None

        deadline = time.monotonic() + timeout_seconds
        send_message({
            "method": "initialize",
            "id": 0,
            "params": {
                "clientInfo": {
                    "name": "codex_pet_host",
                    "title": "Codex Pet Host",
                    "version": "1.0.0",
                },
            },
        })
        initialized = wait_response(0, deadline)
        if not initialized or initialized.get("error"):
            LOG.debug("Codex app-server 初始化失败，程序=%s，响应=%s",
                      executable, initialized)
            return None
        send_message({"method": "initialized", "params": {}})
        send_message({"method": "account/rateLimits/read", "id": 7})
        response = wait_response(7, deadline)
        if not response or response.get("error"):
            LOG.debug("Codex 账号额度请求失败，程序=%s，响应=%s",
                      executable, response)
            return None
        return response.get("result") or None
    except (OSError, subprocess.SubprocessError, ValueError) as exc:
        LOG.debug("Codex app-server 执行失败，程序=%s，原因=%s", executable, exc)
        return None
    finally:
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
        if stderr_tail:
            LOG.debug("Codex app-server 错误输出，程序=%s，内容=%s",
                      executable, " | ".join(stderr_tail))


def _prune_codex_app_server_cache(active: Path) -> None:
    """新版本验证成功后只保留当前与一个后备版本，避免升级缓存持续膨胀。"""
    cache_dir = Path.home() / ".codex_pet_host" / "runtime"
    try:
        cached = [path for path in cache_dir.glob("codex-app-server*")
                  if path.is_file()]
    except OSError:
        return
    cached.sort(key=_path_sort_mtime, reverse=True)
    keep = {os.path.normcase(str(active.absolute()))}
    for path in cached:
        key = os.path.normcase(str(path.absolute()))
        if key in keep:
            continue
        if len(keep) < CODEX_APP_SERVER_CACHE_KEEP:
            keep.add(key)
            continue
        try:
            path.unlink()
        except OSError:
            # 另一个查询仍在使用旧程序时 Windows 会拒绝删除，下次再清理。
            continue


def _app_server_request_rate_limits(timeout_seconds: float = 12.0) -> dict | None:
    """读取官方账号额度；升级或候选失败后重新发现并自动重试。"""
    tried: set[str] = set()
    for discovery_round in range(CODEX_APP_SERVER_DISCOVERY_RETRIES):
        candidates = _prepared_codex_app_server_candidates()
        for executable in candidates:
            key = os.path.normcase(str(executable.absolute()))
            if key in tried:
                continue
            tried.add(key)
            result = _request_rate_limits_once(executable, timeout_seconds)
            if result:
                _prune_codex_app_server_cache(executable)
                return result
        if discovery_round + 1 < CODEX_APP_SERVER_DISCOVERY_RETRIES:
            # 商店更新期间旧包会先消失、新包稍后注册，短暂等待后重新发现。
            time.sleep(0.25)
    if tried:
        LOG.warning("读取 Codex 账号额度失败，已尝试 %d 个程序版本", len(tried))
    else:
        LOG.warning("读取 Codex 账号额度失败，未发现可用的 Codex app-server")
    return None


def _remaining_and_reset(window: dict | None) -> tuple[int, str] | None:
    """把官方窗口对象转成 (剩余百分比, 重置时间标签); 换算复用 remaining_percent。"""
    if not isinstance(window, dict):
        return None
    remaining = remaining_percent({"used_percent": window.get("usedPercent")})
    if remaining is None:
        return None
    reset = reset_label({
        "resets_at": window.get("resetsAt"),
        "window_minutes": window.get("windowDurationMins"),
    })
    return remaining, reset


def _account_weekly_event_from_result(result: dict) -> dict | None:
    """只接收 limitId=codex 的账号额度。

    周窗口(10080 分钟)放 secondary(固件优先取 secondary 当周额度);
    Plus 等套餐的账号级限额还有一个 5 小时(300 分钟)短窗口, 放 primary。
    prolite/pro 只有周窗口, primary 保持未知, 固件自动隐藏 5 小时格。"""
    by_limit_id = result.get("rateLimitsByLimitId") or {}
    limits = by_limit_id.get("codex")
    if not isinstance(limits, dict):
        fallback = result.get("rateLimits")
        if isinstance(fallback, dict) and fallback.get("limitId") == "codex":
            limits = fallback
    if not isinstance(limits, dict) or limits.get("limitId") != "codex":
        return None

    weekly = None
    short = None
    for name in ("primary", "secondary"):
        candidate = limits.get(name)
        if not isinstance(candidate, dict):
            continue
        try:
            window_minutes = int(candidate.get("windowDurationMins") or 0)
        except (TypeError, ValueError):
            continue
        if window_minutes == CODEX_WEEKLY_WINDOW_MINUTES:
            weekly = candidate
        elif 0 < window_minutes < CODEX_WEEKLY_WINDOW_MINUTES:
            short = candidate
    weekly_parsed = _remaining_and_reset(weekly)
    if weekly_parsed is None:
        return None
    short_parsed = _remaining_and_reset(short)
    try:
        short_minutes = int((short or {}).get("windowDurationMins") or 0)
    except (TypeError, ValueError):
        short_minutes = 0
    return {
        "type": "token_count",
        "total_tokens": 0,
        "primary_percent": short_parsed[0] if short_parsed else PERCENT_UNKNOWN,
        "secondary_percent": weekly_parsed[0],
        "primary_reset": short_parsed[1] if short_parsed else "--",
        "secondary_reset": weekly_parsed[1],
        "primary_window_minutes": short_minutes if short_parsed else 0,
        "plan": str(limits.get("planType") or ""),
        "_limit_id": "codex",
        "_limit_name": str(limits.get("limitName") or "Codex Weekly"),
    }


def account_weekly_token_event(*, force_refresh: bool = False) -> dict | None:
    """返回账号周额度快照；失败时返回 None，绝不回退到模型专属额度。"""
    global _ACCOUNT_RATE_LIMIT_CACHE, _ACCOUNT_RATE_LIMIT_WARNED, _RATE_LIMIT_THREAD
    now = time.monotonic()
    if (not force_refresh and _ACCOUNT_RATE_LIMIT_CACHE and
            now - _ACCOUNT_RATE_LIMIT_CACHE[0] < ACCOUNT_RATE_LIMIT_CACHE_SECONDS):
        cached = _ACCOUNT_RATE_LIMIT_CACHE[1]
        return dict(cached) if cached else None

    if _RATE_LIMIT_BACKGROUND:
        # GUI 工作线程只取最近快照；账号查询不占用串口命令处理线程。
        with _RATE_LIMIT_LOCK:
            if _RATE_LIMIT_THREAD is None:
                _RATE_LIMIT_THREAD = threading.Thread(target=_refresh_rate_limits_background, daemon=True)
                _RATE_LIMIT_THREAD.start()
            cached = _ACCOUNT_RATE_LIMIT_CACHE[1] if _ACCOUNT_RATE_LIMIT_CACHE else None
        return dict(cached) if cached else None

    return _refresh_account_rate_limits()


def _refresh_account_rate_limits() -> dict | None:
    global _ACCOUNT_RATE_LIMIT_CACHE, _ACCOUNT_RATE_LIMIT_WARNED

    result = _app_server_request_rate_limits()
    event = _account_weekly_event_from_result(result) if result else None
    _ACCOUNT_RATE_LIMIT_CACHE = (time.monotonic(), dict(event) if event else None)
    if event is None:
        if not _ACCOUNT_RATE_LIMIT_WARNED:
            LOG.warning("未取得 Codex 账号周额度，屏幕将显示未知值")
            _ACCOUNT_RATE_LIMIT_WARNED = True
        return None
    _ACCOUNT_RATE_LIMIT_WARNED = False
    return event


def _refresh_rate_limits_background() -> None:
    global _RATE_LIMIT_THREAD, _ACCOUNT_RATE_LIMIT_CACHE
    try:
        _refresh_account_rate_limits()
    except Exception:
        LOG.exception("后台账号额度查询失败")
        _ACCOUNT_RATE_LIMIT_CACHE = (time.monotonic(), None)
    finally:
        with _RATE_LIMIT_LOCK:
            _RATE_LIMIT_THREAD = None


def event_time_label(raw: dict | None = None) -> str:
    """返回给固件消息卡片显示的本地系统时间 HH:MM."""
    timestamp = (raw or {}).get("timestamp")
    if isinstance(timestamp, str) and timestamp:
        try:
            dt = datetime.fromisoformat(timestamp.replace("Z", "+00:00")).astimezone()
            return dt.strftime("%H:%M")
        except ValueError:
            pass
    return datetime.now().strftime("%H:%M")


def event_sort_time(raw: dict | None, fallback: float = 0.0) -> float:
    timestamp = (raw or {}).get("timestamp")
    if isinstance(timestamp, str) and timestamp:
        try:
            return datetime.fromisoformat(timestamp.replace("Z", "+00:00")).timestamp()
        except ValueError:
            pass
    return fallback


def event_id_label(raw: dict | None) -> str:
    if not raw:
        return f"manual-{int(time.time() * 1000):x}"
    timestamp = str(raw.get("timestamp") or "")
    try:
        encoded = json.dumps(raw, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
    except (TypeError, ValueError):
        encoded = repr(raw)
    return f"{timestamp}-{stable_hash(encoded):08x}"


def ensure_time(event: dict) -> dict:
    """旧路径或手工事件没带 time 时，用电脑当前系统时间补齐."""
    out = dict(event)
    out.setdefault("v", PROTOCOL_VERSION)
    if not out.get("time"):
        out["time"] = event_time_label()
    return with_project(out)


def strip_internal_event_fields(event: dict) -> dict:
    """剥离仅供上位机内部排序/调试使用的字段, 避免扩散到设备协议."""
    return {key: value for key, value in event.items()
            if not str(key).startswith("_")}


def event_has_usage_snapshot(event: dict) -> bool:
    return all(key in event for key in USAGE_FIELDS)


def invalidate_usage_cache() -> None:
    """显式刷新缓存. 已知用量发生变化(例如刚发送了 token_count)时调用."""
    global _USAGE_CACHE
    _USAGE_CACHE = None


def attach_usage_snapshot(event: dict, usage_event: dict | None = None,
                          *, force_refresh: bool = False) -> dict:
    """每条发给设备的事件都携带最新用量快照, 让 UI 随任意消息刷新.
    额度是账号级数据, 用单一全局缓存 (5s TTL) 避免每次都扫 jsonl + 读 sqlite."""
    global _USAGE_CACHE
    out = dict(event)
    if out.get("type") in ("ping", "session_status"):
        return out
    if event_has_usage_snapshot(out):
        # 事件自带用量, 顺便刷新缓存
        _USAGE_CACHE = (
            time.monotonic(),
            {k: out[k] for k in USAGE_FIELDS if k in out},
        )
        return out
    if usage_event is not None:
        usage = usage_event
    else:
        now = time.monotonic()
        if (not force_refresh and _USAGE_CACHE and
                now - _USAGE_CACHE[0] < USAGE_CACHE_TTL_SECONDS):
            usage = _USAGE_CACHE[1]
        else:
            try:
                usage = latest_token_event()
                _USAGE_CACHE = (
                    now,
                    {k: usage[k] for k in USAGE_FIELDS if k in usage},
                )
            except Exception as exc:
                LOG.warning("读取用量快照失败: %s", exc)
                return out
    for key in USAGE_FIELDS:
        if key in usage:
            out[key] = usage[key]
    return out


def typewriter_chunks(text: str, *, step: int = TYPEWRITER_DEFAULT_STEP,
                      tail: int = TYPEWRITER_DEFAULT_TAIL,
                      max_frames: int = TYPEWRITER_MAX_FRAMES) -> list[str]:
    """生成累积截尾文本序列, 用于伪打字机.

    text 长 800 字符、step=14、max_frames=80 时, 实际步长会被放大到约 10,
    把推送总帧数控制在 max_frames 以内, 不会让长回复拖几十秒.
    """
    if not text:
        return []
    n = len(text)
    estimated = max(1, (n + step - 1) // step)
    if estimated > max_frames:
        step = max(1, (n + max_frames - 1) // max_frames)

    frames: list[str] = []
    i = step
    while i < n:
        frames.append(text[max(0, i - tail):i])
        i += step
    frames.append(text[max(0, n - tail):n])  # 最后一帧, 尾部对齐文本末尾
    return frames


def typewriter_events(event: dict, *, role: str | None = None,
                      step: int = TYPEWRITER_DEFAULT_STEP,
                      tail: int = TYPEWRITER_DEFAULT_TAIL):
    """把短状态文本事件拆成 (N 个 bubble 帧, 最终原始事件) 生成器.

    使用方按需要在每个 bubble 帧之间 sleep，最终事件照常进入状态处理。
    正式回复不应调用这条路径，避免完整正文进入宠物气泡。
    """
    text = str(event.get("text") or "")
    event_type = str(event.get("type") or "")
    if not text:
        yield event
        return

    if role is None:
        if event_type == "user_message":
            role = "user"
        elif event_type == "agent_message":
            role = "agent"
        else:
            role = "thinking"

    bubble_meta = {
        key: event[key]
        for key in ("time", "project", "project_icon", "project_color")
        if key in event
    }
    for chunk in typewriter_chunks(text, step=step, tail=tail):
        yield {
            "type": "bubble",
            "role": role,
            "text": chunk,
            "v": PROTOCOL_VERSION,
            **bubble_meta,
        }
    yield event  # 最后推完整原始事件，板端切换对应宠物状态


def token_event_key(event: dict) -> tuple:
    return (
        str(event.get("project") or ""),
        str(event.get("project_icon") or ""),
        int(event.get("project_color") or 0),
        int(event.get("total_tokens") or 0),
        int(event.get("primary_percent") or 0),
        int(event.get("secondary_percent") or 0),
        str(event.get("primary_reset") or ""),
        str(event.get("secondary_reset") or ""),
        str(event.get("plan") or ""),
    )


def token_event_has_known_quota(event: dict | None) -> bool:
    """至少一个限额有效才可作为最新额度快照."""
    if not event:
        return False
    for key in ("primary_percent", "secondary_percent"):
        value = event.get(key)
        if value is None:
            continue
        try:
            if int(value) >= 0:
                return True
        except (TypeError, ValueError):
            continue
    return False


def token_event_preference(event: dict | None) -> int:
    """额度来源优先级: 全局 Codex 限额优先, 模型专属限额只作兜底."""
    if not event:
        return 0
    limit_id = str(event.get("_limit_id") or event.get("limit_id") or "")
    if limit_id == "codex":
        return 2
    if not limit_id:
        return 1
    return 0


def project_meta_from_event(event: dict | None) -> dict:
    if not event:
        return {}
    return {key: event[key] for key in ("project", "project_icon", "project_color")
            if key in event}


def normalize_token_event_for_send(event: dict) -> dict:
    """发送前统一成账号级额度, 防止模型专属 token_count 闪回 100%."""
    if str(event.get("type") or "") != "token_count":
        return event
    try:
        return latest_token_event(project_meta=project_meta_from_event(event))
    except Exception as exc:
        LOG.warning("归一化额度事件失败: %s", exc)
        return event


def cumulative_tokens_from_state(fallback: int = 0) -> int:
    """读取本机 Codex 历史累计 token；不可用时回退到当前事件值."""
    global _CUMULATIVE_TOKENS_CACHE
    now = time.monotonic()
    if (_CUMULATIVE_TOKENS_CACHE and
            now - _CUMULATIVE_TOKENS_CACHE[0] < CUMULATIVE_TOKENS_CACHE_SECONDS):
        return max(int(_CUMULATIVE_TOKENS_CACHE[1]), int(fallback or 0))
    if not STATE_DB.exists():
        return fallback
    try:
        con = sqlite3.connect(STATE_DB, timeout=0.2)
        try:
            row = con.execute("SELECT COALESCE(SUM(tokens_used), 0) FROM threads").fetchone()
        finally:
            con.close()
    except sqlite3.Error:
        return fallback
    value = int(row[0] or fallback)
    _CUMULATIVE_TOKENS_CACHE = (now, value)
    return value


# 会话状态: 模型 / 推理强度来自 turn_context, 输出速度由 token_count 增量推算.
# 空闲超过这个秒数就认为不是同一次连续输出, 重新取基准而不是算出一个虚低的均速.
SESSION_SPEED_IDLE_GAP_SECONDS = 300.0
# tok/s 变化小于这个幅度不重发, 避免把 CDC 和屏幕刷成抖动的数字.
SESSION_SPEED_MIN_DELTA_TENTHS = 5
# 工具调用期间不产出 token 但时间在走, 单次采样会被拉到个位数.
# 用指数平滑压掉这种毛刺, 新样本权重 0.4 大约相当于 4 次采样的窗口.
SESSION_SPEED_SMOOTHING = 0.4


class SessionStatusTracker:
    """跟踪当前会话的模型、推理强度和输出 tok/s，按需生成 session_status 事件。"""

    def __init__(self) -> None:
        self.reset()

    def reset(self) -> None:
        self.model = ""
        self.effort = ""
        self.tps_tenths = -1
        # config.toml 镜像: Desktop 的倍速开关、选择器默认强度与模型 (None = 未读到)
        self.fast: bool | None = None
        self.config_effort = ""
        self.config_model = ""
        self._smoothed: float | None = None
        self._baseline: tuple[float, int] | None = None
        self._sent: tuple | None = None

    def _observe_turn_context(self, raw: dict) -> bool:
        payload = raw.get("payload") or {}
        model = str(payload.get("model") or "")
        mode = payload.get("collaboration_mode") or {}
        settings = mode.get("settings") or {}
        if not model:
            model = str(settings.get("model") or "")
        effort = str(settings.get("reasoning_effort") or
                     payload.get("reasoning_effort") or "")
        changed = False
        if model and model != self.model:
            self.model = model
            changed = True
        if effort != self.effort:
            self.effort = effort
            changed = True
        return changed

    def _observe_thread_settings(self, raw: dict) -> bool:
        """CLI 0.160 起切换模型/强度会立即写 thread_settings_applied, 不必等下一轮 turn_context。"""
        settings = (raw.get("payload") or {}).get("thread_settings") or {}
        mode_settings = (settings.get("collaboration_mode") or {}).get("settings") or {}
        model = str(settings.get("model") or mode_settings.get("model") or "")
        effort = str(settings.get("reasoning_effort") or
                     mode_settings.get("reasoning_effort") or "")
        changed = False
        if model and model != self.model:
            self.model = model
            changed = True
        if effort and effort != self.effort:
            self.effort = effort
            changed = True
        return changed

    def _observe_token_count(self, raw: dict) -> bool:
        payload = raw.get("payload") or {}
        info = payload.get("info")
        total = info.get("total_token_usage") if isinstance(info, dict) else None
        # 只更新 rate_limits、info 为 null 的 token_count 没有产出计数,
        # 不能把基线打到 0, 否则下一条真实样本会算出几百 t/s 的假速度。
        if not isinstance(total, dict) or total.get("output_tokens") is None:
            return False
        try:
            output_tokens = int(total.get("output_tokens"))
        except (TypeError, ValueError):
            return False
        now = event_sort_time(raw, 0.0)
        if now <= 0:
            return False

        baseline = self._baseline
        self._baseline = (now, output_tokens)
        if baseline is None:
            return False

        elapsed = now - baseline[0]
        produced = output_tokens - baseline[1]
        # 会话切换或计数回绕时 produced 会为负; 空闲太久的均速没有参考价值.
        if produced <= 0 or elapsed <= 0 or elapsed > SESSION_SPEED_IDLE_GAP_SECONDS:
            return False

        sample = produced / elapsed
        if self._smoothed is None:
            self._smoothed = sample
        else:
            self._smoothed += SESSION_SPEED_SMOOTHING * (sample - self._smoothed)

        tps_tenths = int(round(self._smoothed * 10))
        if self.tps_tenths >= 0 and                 abs(tps_tenths - self.tps_tenths) < SESSION_SPEED_MIN_DELTA_TENTHS:
            return False
        self.tps_tenths = tps_tenths
        return True

    def observe(self, raw: dict,
                project_meta: dict | None = None) -> dict | None:
        """喂一行 rollout; 需要推送时返回 session_status 事件, 否则 None。"""
        if not isinstance(raw, dict):
            return None
        kind = raw.get("type")
        payload_type = (raw.get("payload") or {}).get("type") if kind == "event_msg" else None
        if kind == "turn_context":
            changed = self._observe_turn_context(raw)
        elif payload_type == "thread_settings_applied":
            changed = self._observe_thread_settings(raw)
        elif payload_type == "token_count":
            changed = self._observe_token_count(raw)
        else:
            return None
        changed = self.refresh_from_config() or changed
        if not changed and not self.has_display_state():
            return None

        state = (self.model, self.effort, self.tps_tenths, self.fast,
                 self.config_effort, self.config_model)
        if state == self._sent:
            return None
        return self.snapshot(project_meta, time_label=event_time_label(raw),
                             event_id=event_id_label(raw))

    def refresh_from_config(self) -> bool:
        """同步 config.toml 里的倍速与默认强度 (Desktop 会写它们); 变化返回 True。"""
        top = read_codex_config_top()
        tier = top.get("service_tier")
        fast_on = None if tier is None else tier == CODEX_FAST_SERVICE_TIER
        config_effort = str(top.get("model_reasoning_effort") or "")
        config_model = str(top.get("model") or "")
        changed = False
        if fast_on != self.fast:
            self.fast = fast_on
            changed = True
        if config_effort != self.config_effort:
            self.config_effort = config_effort
            changed = True
        if config_model != self.config_model:
            self.config_model = config_model
            changed = True
        return changed

    def has_display_state(self) -> bool:
        """有会话模型或 config 模型任一即可上屏; 开机/新线程还没 turn 时靠 config。"""
        return bool(self.model or self.config_model)

    def snapshot(self, project_meta: dict | None = None, *,
                 time_label: str, event_id: str) -> dict:
        """当前状态的 session_status 事件; 同时记为已发送, 避免紧接着重复推。"""
        self._sent = (self.model, self.effort, self.tps_tenths, self.fast,
                      self.config_effort, self.config_model)
        # 会话里还没有 turn_context 时, 用 Desktop 选择器写进 config 的模型兜底,
        # 这样开机/新线程一连上就能显示, 不用等第一轮对话。
        event = {
            "type": "session_status",
            "model": self.model or self.config_model or "--",
            "effort": self.effort,
            "tps_tenths": self.tps_tenths,
            "config_effort": self.config_effort,
            "time": time_label,
            "event_id": event_id,
        }
        if self.fast is not None:
            event["fast"] = self.fast
        return with_project(event, project_meta)


SESSION_STATUS = SessionStatusTracker()


def parse_session_status(raw: dict,
                         project_meta: dict | None = None) -> dict | None:
    """共享跟踪器入口: codex_tail 和图形上位机走同一份会话状态。"""
    return SESSION_STATUS.observe(raw, project_meta)


def seed_session_status(path: Path | None,
                        project_meta: dict | None = None) -> dict | None:
    """切换会话时重扫整个 rollout, 让屏幕立刻显示当前模型/强度/速度。

    turn_context 通常在文件开头, 不能像 token_count 那样只读尾部窗口。
    每次会话切换只扫一遍, 之后由 tail 增量喂给同一个跟踪器。"""
    SESSION_STATUS.reset()
    if path is None:
        return None
    try:
        f = path.open("rb")
    except OSError:
        return None
    with f:
        for line in f:
            if not line.strip():
                continue
            try:
                raw = json.loads(line.decode("utf-8", "replace"))
            except json.JSONDecodeError:
                continue
            SESSION_STATUS.observe(raw, project_meta)
    SESSION_STATUS.refresh_from_config()
    if not SESSION_STATUS.has_display_state():
        return None
    return SESSION_STATUS.snapshot(
        project_meta, time_label=event_time_label(None),
        event_id=f"session-status-{stable_hash(str(path)):08x}")


def item_content_text(item: dict) -> str:
    """拼接 item.content 中的文本段; 新格式类型名大小写不一 (text / Text)。"""
    parts = []
    for part in item.get("content") or []:
        if isinstance(part, dict) and str(part.get("type") or "").lower() == "text":
            text = part.get("text")
            if isinstance(text, str) and text.strip():
                parts.append(text)
    return "\n".join(parts)


def parse_event(raw: dict, project_meta: dict | None = None) -> dict | None:
    """从 codex 一行 → 我们的协议. 返回 None 表示忽略."""
    if raw.get("type") != "event_msg":
        return None
    payload = raw.get("payload") or {}
    t = payload.get("type")
    event_time = event_time_label(raw)
    if t == "user_message":
        text = task_title(payload.get("message") or "")
        return with_project({
            "type": "user_message",
            "text": text,
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "item_completed":
        # CLI 0.160 起不再写 event_msg.user_message, 用户输入改由 item_completed/UserMessage
        # 承载。response_item 里 role=user 的消息混有 environment_context、IDE/浏览器上下文
        # 等注入内容, 不能拿来当用户提问。AgentMessage 已由 response_item.message 推送, 这里忽略。
        item = payload.get("item") or {}
        if str(item.get("type") or "").lower() != "usermessage":
            return None
        text = task_title(item_content_text(item))
        if not text:
            return None
        return with_project({
            "type": "user_message",
            "text": text,
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "task_started":
        return with_project({
            "type": "task_started",
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "task_complete":
        return with_project({
            "type": "task_complete",
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "agent_message":
        text = clean_agent_message(payload.get("message") or "")
        if not text:
            return None
        return with_project({
            "type": t,
            "text": text,
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "token_count":
        info = payload.get("info") or {}
        total = info.get("total_token_usage") or {}
        current_total = int(total.get("total_tokens") or 0)
        limits = payload.get("rate_limits") or {}
        primary = limits.get("primary") or {}
        secondary = limits.get("secondary") or {}
        primary_percent = remaining_percent(primary)
        secondary_percent = remaining_percent(secondary)
        # 单个限额缺字段时只把该字段标记为未知 (PERCENT_UNKNOWN),
        # 不丢弃整条事件, 保住 total_tokens 和另一个有效限额.
        return with_project({
            "type": "token_count",
            "total_tokens": cumulative_tokens_from_state(current_total),
            "primary_percent": PERCENT_UNKNOWN if primary_percent is None else primary_percent,
            "secondary_percent": PERCENT_UNKNOWN if secondary_percent is None else secondary_percent,
            "primary_reset": reset_label(primary),
            "secondary_reset": reset_label(secondary),
            "_limit_id": str(limits.get("limit_id") or ""),
            "_limit_name": str(limits.get("limit_name") or ""),
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    # 其余 event_msg 不推送。过程事件主要走 response_item。
    return None


def stringify_tool_output(output) -> str:
    if isinstance(output, str):
        return output
    if isinstance(output, list):
        parts = []
        for item in output:
            if isinstance(item, dict):
                text = item.get("text") or item.get("output") or item.get("content")
                parts.append(str(text) if text is not None else json.dumps(item, ensure_ascii=False))
            else:
                parts.append(str(item))
        return "\n".join(parts)
    if output is None:
        return ""
    if isinstance(output, dict):
        return json.dumps(output, ensure_ascii=False)
    return str(output)


def summarize_tool_output(output) -> str:
    output = stringify_tool_output(output)
    lines = [line.strip() for line in output.splitlines() if line.strip()]
    if not lines:
        return "工具已返回结果"
    head = lines[0]
    for line in lines:
        if line.startswith("Exit code:") or line.startswith("Output:"):
            head = line
            break
    return shorten(head, 160)


def parse_tool_arguments(payload: dict) -> dict:
    args = payload.get("arguments")
    if args is None:
        args = payload.get("input")
    if isinstance(args, dict):
        return args
    if isinstance(args, str) and args.strip():
        try:
            parsed = json.loads(args)
            return parsed if isinstance(parsed, dict) else {}
        except json.JSONDecodeError:
            return {"input": args}
    return {}


def short_path_label(path_text: str | None) -> str | None:
    if not path_text:
        return None
    text = path_text.strip().strip('"').strip("'").rstrip('",\'}])')
    if not text:
        return None
    try:
        if "\\" in text or re.match(r"^[A-Za-z]:", text):
            return PureWindowsPath(text).name or text
        return Path(text).name or text
    except ValueError:
        return text


def patch_target_labels(patch_text: str) -> list[str]:
    labels: list[str] = []
    seen: set[str] = set()
    for line in patch_text.splitlines():
        match = re.match(r"\*\*\* (?:Update|Add|Delete) File: (.+)$", line.strip())
        if not match:
            continue
        label = short_path_label(match.group(1))
        if label and label not in seen:
            labels.append(label)
            seen.add(label)
    return labels


def command_path_label(command: str) -> str | None:
    patterns = [
        r"[A-Za-z]:\\[^\s;|}]+",
        r"(?:[\w.-]+[\\/])+[\w.-]+",
        r"[\w.-]+\.(?:c|h|py|md|json|txt|csv|cmake|yml|yaml|ini|toml)",
    ]
    for pattern in patterns:
        matches = re.findall(pattern, command)
        for match in matches:
            if match.startswith("$"):
                continue
            label = short_path_label(match)
            if label:
                return label
    return None


def command_file_labels(command: str, exts: tuple[str, ...],
                        limit: int = 3) -> list[str]:
    labels: list[str] = []
    seen: set[str] = set()
    ext_pattern = "|".join(re.escape(ext.lstrip(".")).lower() for ext in exts)
    patterns = [
        rf"[A-Za-z]:\\[^\s;|}}]+\.({ext_pattern})\b",
        rf"(?:[\w.-]+[\\/])+[\w.-]+\.({ext_pattern})\b",
        rf"[\w.-]+\.({ext_pattern})\b",
    ]
    for pattern in patterns:
        for match in re.finditer(pattern, command, flags=re.IGNORECASE):
            label = short_path_label(match.group(0))
            if label and label not in seen:
                labels.append(label)
                seen.add(label)
                if len(labels) >= limit:
                    return labels
    return labels


def format_file_action(prefix: str, labels: list[str]) -> str:
    if not labels:
        return prefix
    if len(labels) == 1:
        return f"{prefix} {labels[0]}"
    return f"{prefix} {'、'.join(labels[:2])} 等 {len(labels)} 个文件"


def apply_patch_status(payload: dict) -> str:
    patch_text = payload.get("input") or payload.get("arguments") or ""
    labels = patch_target_labels(str(patch_text))
    if len(labels) == 1:
        return f"正在编辑 {labels[0]}"
    if len(labels) > 1:
        preview = "、".join(labels[:2])
        if len(labels) > 2:
            preview += f" 等 {len(labels)} 个文件"
        return f"正在编辑 {preview}"
    return "正在编辑文件"


def shell_status(args: dict) -> str:
    command = str(args.get("command") or "").strip()
    lower = command.lower()
    if not command:
        return "正在运行命令"

    if "idf.py" in lower and "app-flash" in lower:
        return "正在烧录固件"
    if "idf.py" in lower and "build" in lower:
        return "正在编译固件"
    if "py_compile" in lower:
        labels = command_file_labels(command, (".py",))
        return format_file_action("正在检查", labels) if labels else "正在检查 Python 脚本"
    if re.search(r"\b(?:gcc|g\+\+|clang|clang\+\+|cc|c\+\+)\b", lower):
        labels = command_file_labels(command, (".c", ".cc", ".cpp", ".cxx", ".s", ".S"))
        if labels:
            return format_file_action("正在编译", labels)
    if re.search(r"\bgit\s+status\b", lower):
        return "正在检查工程状态"
    if re.search(r"\bgit\s+diff\b", lower):
        return "正在查看改动"
    if re.search(r"\brg\b|select-string", lower):
        return "正在搜索代码"

    if "get-content" in lower:
        if "$log" in lower or "host.log" in lower:
            return "正在查看日志"
        label = command_path_label(command)
        if label:
            return f"正在查看 {label}"
        return "正在查看文件"

    return "正在运行命令"


def tool_call_status(payload: dict) -> str:
    name = (payload.get("name") or "").strip()
    args = parse_tool_arguments(payload)
    if name == "apply_patch":
        return apply_patch_status(payload)
    if name == "shell_command":
        return shell_status(args)
    if name == "update_plan":
        return "正在更新计划"
    if name == "view_image":
        return "正在查看图片"
    if name == "read_thread_terminal":
        return "正在读取终端"
    if name == "load_workspace_dependencies":
        return "正在加载依赖"
    if name == "js":
        return "正在执行脚本"
    return f"正在运行 {name}" if name else "正在运行工具"


def response_message_text(payload: dict) -> str:
    """兼容 Codex response_item.message 的正文结构."""
    if payload.get("role") not in (None, "assistant"):
        return ""
    content = payload.get("content") or []
    if isinstance(content, str):
        return content.strip()
    if not isinstance(content, list):
        return ""

    parts = []
    for item in content:
        if not isinstance(item, dict):
            continue
        if item.get("type") in ("output_text", "text"):
            text = item.get("text")
            if isinstance(text, str) and text.strip():
                parts.append(text.strip())
    return "\n".join(parts).strip()


def parse_response_item(raw: dict, project_meta: dict | None = None) -> dict | None:
    if raw.get("type") != "response_item":
        return None
    payload = raw.get("payload") or {}
    t = payload.get("type")
    event_time = event_time_label(raw)
    if t == "message":
        text = clean_agent_message(response_message_text(payload))
        if not text:
            return None
        return with_project({
            "type": "agent_message",
            "text": text,
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "reasoning":
        return with_project({
            "type": "reasoning",
            "text": "正在思考",
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t in ("function_call", "custom_tool_call"):
        return with_project({
            "type": "function_call",
            "text": tool_call_status(payload),
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    if t == "function_call_output":
        output = payload.get("output") or ""
        return with_project({
            "type": "tool_result",
            "text": summarize_tool_output(output),
            "time": event_time,
            "event_id": event_id_label(raw),
        }, project_meta)
    return None


# 固件单行缓冲 LINE_BUF_SIZE=32768, 超长整行会被设备丢弃; 留出余量.
MAX_LINE_BYTES = 30000
TRUNCATED_SUFFIX = "…(内容过长已截断)"


def serialize_event_line(event: dict) -> tuple[dict, bytes]:
    """序列化为一行; 超过固件行缓冲时截断 text 字段, 避免设备整行丢弃."""
    data = (json.dumps(event, ensure_ascii=False) + "\n").encode("utf-8")
    text = event.get("text")
    if len(data) <= MAX_LINE_BYTES or not isinstance(text, str) or not text:
        return event, data
    while len(data) > MAX_LINE_BYTES and text:
        # 按 字符数/字节数 比例估算可保留的长度, 多字节文本不会被过度截断
        keep = int(len(text) * MAX_LINE_BYTES / len(data)) - len(TRUNCATED_SUFFIX)
        keep = max(0, min(keep, len(text) - 1))
        text = text[:keep]
        event = dict(event, text=text + TRUNCATED_SUFFIX)
        data = (json.dumps(event, ensure_ascii=False) + "\n").encode("utf-8")
    LOG.warning("事件正文超过固件单行上限, 已截断到 %d 字符", len(text))
    return event, data


def send(ser: serial.Serial, event: dict, *, echo: bool = True,
         force_usage: bool = False) -> dict:
    event = normalize_token_event_for_send(event)
    event = ensure_time(event)
    event = attach_usage_snapshot(event, force_refresh=force_usage)
    event = strip_internal_event_fields(event)
    event, data = serialize_event_line(event)
    write_serial_all(ser, data)
    ser.flush()
    if echo:
        LOG.info("发送 %s", event_log_summary(event))
    return event


def event_log_summary(event: dict) -> str:
    return json.dumps(event, ensure_ascii=False)


def write_control_event(ser: serial.Serial, event: dict) -> None:
    """发送不附带用量快照的短控制消息。"""
    message = dict(event)
    message.setdefault("v", PROTOCOL_VERSION)
    data = (json.dumps(message, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
    write_serial_all(ser, data)
    ser.flush()


def require_device_event(ser: serial.Serial, event_type: str,
                         timeout_seconds: float) -> dict:
    event = read_device_event(ser, wanted_type=event_type,
                              timeout_seconds=timeout_seconds)
    if event is None:
        raise serial.SerialException(f"等待设备 {event_type} 应答超时")
    if event.get("ok") is False:
        raise serial.SerialException(
            f"设备 {event_type} 失败: {event.get('error') or 'unknown'}"
        )
    return event


def sync_pet_avatar_asset(ser: serial.Serial, avatar_id: str | None,
                          *, force: bool = False,
                          progress=None) -> tuple[str, tuple | None, bool]:
    """必要时上传动态素材包，返回 (avatar, asset_key, uploaded)。"""
    avatar = available_avatar_or_codex(avatar_id)
    package = pet_package_info(avatar)
    if package is None or package["source"] == "builtin":
        write_control_event(ser, {"type": "avatar_status"})
        status = require_device_event(ser, "avatar_status", 3.0)
        selected = pet_avatar_event(avatar, source="builtin")
        if status.get("apply_ack"):
            selected["ack"] = True
        write_control_event(ser, selected)
        if selected.get("ack"):
            require_device_event(ser, "avatar_selected", 5.0)
        return avatar, pet_asset_key(avatar, package), False

    write_control_event(ser, {"type": "avatar_status"})
    status = require_device_event(ser, "avatar_status", 3.0)
    slots = []
    for raw_slot in status.get("slots") or []:
        if not isinstance(raw_slot, dict):
            continue
        slots.append({
            "slot": raw_slot.get("slot", raw_slot.get("s")),
            "available": raw_slot.get("available", True),
            "avatar": raw_slot.get("avatar", raw_slot.get("a")),
            "sha256": raw_slot.get("sha256", raw_slot.get("h")),
            "size": raw_slot.get("size", raw_slot.get("z")),
            "generation": raw_slot.get("generation", raw_slot.get("g")),
        })
    active_slot_number = status.get("active", status.get("slot"))
    active_slot = next(
        (slot for slot in slots if slot.get("slot") == active_slot_number), None
    )
    same_asset = (
        (active_slot or {}).get("avatar", status.get("avatar")) == avatar and
        str((active_slot or {}).get("sha256", status.get("sha256")) or "").lower()
        == package["sha256"] and
        int((active_slot or {}).get("size", status.get("size")) or 0)
        == package["size"]
    )
    if same_asset:
        selected = pet_avatar_event(avatar, source="dynamic")
        if status.get("apply_ack"):
            selected["ack"] = True
        write_control_event(ser, selected)
        if selected.get("ack"):
            require_device_event(ser, "avatar_selected", 5.0)
        return avatar, package["asset_key"], False

    for slot in slots:
        if not isinstance(slot, dict) or not slot.get("available"):
            continue
        same_slot_asset = (
            slot.get("avatar") == avatar and
            str(slot.get("sha256") or "").lower() == package["sha256"] and
            int(slot.get("size") or 0) == package["size"]
        )
        if not same_slot_asset:
            continue
        activate_event = {
            "type": "avatar_activate",
            "slot": int(slot.get("slot")),
            "avatar": avatar,
            "sha256": package["sha256"],
        }
        for attempt in range(10):
            write_control_event(ser, activate_event)
            activated = read_device_event(
                ser, wanted_type="avatar_activated", timeout_seconds=3.0
            )
            if activated is None:
                raise serial.SerialException("等待设备 avatar_activated 应答超时")
            if activated.get("ok") is not False:
                break
            if (activated.get("error") != "ESP_ERR_INVALID_STATE" or
                    attempt == 9):
                raise serial.SerialException(
                    "设备 avatar_activated 失败: "
                    f"{activated.get('error') or 'unknown'}"
                )
            time.sleep(0.05)
        # 支持执行确认的固件已在激活应答前完成显示，不重复切换和播放音效。
        if not status.get("apply_ack"):
            write_control_event(ser, pet_avatar_event(avatar, source="dynamic"))
        return avatar, package["asset_key"], False

    begin_event = {
        "type": "avatar_begin",
        "proto": AVATAR_PROTOCOL_VERSION,
        "avatar": avatar,
        "size": package["size"],
        "sha256": package["sha256"],
    }
    for attempt in range(10):
        write_control_event(ser, begin_event)
        ready = read_device_event(ser, wanted_type="avatar_ready",
                                  timeout_seconds=15.0)
        if ready is None:
            raise serial.SerialException("等待设备 avatar_ready 应答超时")
        if ready.get("ok") is not False:
            break
        if ready.get("error") != "ESP_ERR_INVALID_STATE" or attempt == 9:
            raise serial.SerialException(
                f"设备 avatar_ready 失败: {ready.get('error') or 'unknown'}"
            )
        time.sleep(0.1)

    data = package["data"]
    try:
        total = len(data)
        for offset in range(0, total, PET_PACKAGE_CHUNK_SIZE):
            chunk = data[offset:offset + PET_PACKAGE_CHUNK_SIZE]
            write_serial_all(ser, chunk)
            if progress is not None:
                progress(min(offset + len(chunk), total), total)
        ser.flush()
        require_device_event(ser, "avatar_received", 30.0)
        write_control_event(ser, {
            "type": "avatar_commit",
            "avatar": avatar,
            "sha256": package["sha256"],
        })
        require_device_event(ser, "avatar_committed", 15.0)
    except Exception:
        try:
            # 未收齐的二进制流无法解释 JSON 取消；用线路关闭让固件结束会话。
            ser.dtr = False
            ser.rts = False
            ser.reset_output_buffer()
            reset_device_reader(ser)
        except Exception:
            pass
        raise

    # 新固件提交成功即表示显示已应用；旧协议仍补发选择命令。
    if not status.get("apply_ack"):
        write_control_event(ser, pet_avatar_event(avatar, source="dynamic"))
    return avatar, package["asset_key"], True


def send_pet_avatar(ser: serial.Serial, avatar_id: str | None,
                    *, echo: bool = True,
                    project_meta: dict | None = None) -> str:
    avatar, _, uploaded = sync_pet_avatar_asset(ser, avatar_id)
    if echo:
        action = "上传并切换" if uploaded else "切换"
        LOG.info("宠物形象已%s: %s", action, pet_display_name(avatar))
    return avatar


def read_hello(ser: serial.Serial, timeout_seconds: float = 2.0) -> dict:
    event = read_device_event(ser, wanted_type="hello",
                              timeout_seconds=timeout_seconds)
    if event:
        if int(event.get("v") or 0) != PROTOCOL_VERSION:
            raise serial.SerialException(
                f"协议版本不匹配: PC={PROTOCOL_VERSION}, 设备={event.get('v')}"
            )
        return event
    raise serial.SerialException("等待设备 hello 超时")


HELLO_FIRST_WAIT_SECONDS = 2.0
HELLO_RECOVERY_DEADLINE_SECONDS = 10.0
HELLO_RELINK_LOW_SECONDS = 0.5


def negotiate_hello(ser: serial.Serial) -> dict:
    """DTR 拉高后等 hello; 没等到就做线路重握手, 而不是直接放弃。

    上位机进程被 PM2/任务管理器强杀后, 板端可能没有收到 DTR 下降沿, 仍把线路当作
    "已连接"; 之后每次重新打开串口都只是 DTR 保持为高, 板端不会再发 hello, 但 JSON
    命令照常应答。2026-09-11 在 COM3 实测: 设备能应答 avatar_status 时, 把 DTR/RTS
    拉低 0.5 秒再拉高, 板端按"断开 -> 连接"重新握手, hello 在 0.2 秒内到达。
    顺序: 1) 显式 hello 请求 (新固件直接重发); 2) avatar_status 探测线路是否在线,
    在线则拉低再拉高; 3) 探测没有应答就保持 DTR 高继续探测, 等板端迟到进入在线。
    协议版本不匹配不重试, 直接抛出。"""
    deadline = time.monotonic() + HELLO_RECOVERY_DEADLINE_SECONDS
    first_error: Exception
    try:
        return read_hello(ser, HELLO_FIRST_WAIT_SECONDS)
    except serial.SerialException as exc:
        if "协议版本不匹配" in str(exc):
            raise
        first_error = exc
    attempt = 0
    while time.monotonic() < deadline:
        attempt += 1
        write_control_event(ser, {"type": "hello"})
        hello = read_device_event(ser, wanted_type="hello", timeout_seconds=0.8)
        if hello is None:
            write_control_event(ser, {"type": "avatar_status"})
            probe = read_device_event(ser, wanted_type="avatar_status",
                                      timeout_seconds=1.5)
            if probe is None:
                # 板端当前把线路当作离线, DTR 已是高电平, 只能等它迟到地进入在线
                time.sleep(0.5)
                continue
            ser.dtr = False
            ser.rts = False
            time.sleep(HELLO_RELINK_LOW_SECONDS)
            ser.dtr = True
            ser.rts = True
            hello = read_device_event(ser, wanted_type="hello", timeout_seconds=2.0)
        if hello is None:
            continue
        # 探测期间的 avatar_status 应答不能留给后面的素材同步当作新鲜结果
        while read_device_event(ser, wanted_type="avatar_status", timeout_seconds=0):
            pass
        if int(hello.get("v") or 0) != PROTOCOL_VERSION:
            raise serial.SerialException(
                f"协议版本不匹配: PC={PROTOCOL_VERSION}, 设备={hello.get('v')}"
            )
        LOG.warning("打开串口时未收到设备 hello, 已通过线路重握手恢复 (第 %d 次尝试)", attempt)
        return hello
    raise first_error


def write_serial_all(ser, data: bytes) -> None:
    """保留短写的偏移，绝不把剩余字节交给下一条命令。"""
    sent = 0
    deadline = time.monotonic() + float(getattr(ser, "write_timeout", None) or 2)
    while sent < len(data):
        n = ser.write(data[sent:])
        if not isinstance(n, int) or n <= 0 or n > len(data) - sent:
            raise serial.SerialTimeoutException("串口发送没有取得进展")
        sent += n
        if sent < len(data) and time.monotonic() >= deadline:
            raise serial.SerialTimeoutException("串口发送剩余数据超时")


class DeviceEventReader:
    """每个串口独立的有界行缓冲及事件邮箱，由同一上位机线程调用。"""
    def __init__(self):
        self.buffer = bytearray()
        self.events: list[dict] = []
        self.dropping = False

    def feed(self, raw: bytes) -> None:
        for b in raw:
            if b in (10, 13):
                if self.buffer and not self.dropping:
                    try:
                        event = json.loads(self.buffer.decode("utf-8"))
                    except (ValueError, UnicodeError):
                        event = None
                    if isinstance(event, dict):
                        if len(self.events) >= 256:
                            raise serial.SerialException("设备事件积压超过上限，请重新连接")
                        self.events.append(event)
                self.buffer.clear()
                self.dropping = False
            elif not self.dropping:
                if len(self.buffer) >= 4096:
                    self.buffer.clear()
                    self.dropping = True
                else:
                    self.buffer.append(b)

    def pop(self, wanted_type=None):
        for i, event in enumerate(self.events):
            if wanted_type is None or event.get("type") == wanted_type:
                return self.events.pop(i)
        return None


def reset_device_reader(ser) -> None:
    ser._codex_event_reader = DeviceEventReader()


def read_device_event(ser: serial.Serial, wanted_type: str | None = None,
                      timeout_seconds: float = 1.0) -> dict | None:
    reader = getattr(ser, "_codex_event_reader", None)
    if reader is None:
        reset_device_reader(ser)
        reader = ser._codex_event_reader
    deadline = time.monotonic() + timeout_seconds
    old_timeout = ser.timeout
    ser.timeout = min(0.2, max(0, timeout_seconds))
    try:
        while True:
            event = reader.pop(wanted_type)
            if event is not None:
                return event
            raw = ser.readline()
            if raw:
                reader.feed(raw)
            event = reader.pop(wanted_type)
            if event is not None:
                return event
            if time.monotonic() >= deadline:
                return None
    finally:
        try:
            ser.timeout = old_timeout
        except (OSError, getattr(serial, "SerialException", OSError)):
            pass
    return None


def open_codex_serial(port: str, baud: int, *, require_hello: bool = True,
                      verbose: bool = True) -> serial.Serial:
    """打开串口并等 hello; 首条 hello 存到 ser.codex_hello, 供上位机补发/推快照。"""
    if serial is None:
        raise RuntimeError("缺少 pyserial，请先安装依赖")
    # 先保持 DTR/RTS 关闭再打开端口，避免设备提前发送的 hello 被清缓冲丢弃。
    ser = serial.Serial(port=None, baudrate=baud, timeout=1, write_timeout=2)
    ser.port = port
    ser.dtr = False
    ser.rts = False
    try:
        ser.open()
        ser.reset_input_buffer()
        ser.reset_output_buffer()
        time.sleep(0.05)
        ser.dtr = True
        ser.rts = True
        hello = negotiate_hello(ser) if require_hello else None
    except Exception:
        ser.close()
        raise
    # 打开串口时已经把 hello 读走, 调用方再 drain 是看不到的; 挂在对象上传出去
    ser.codex_hello = hello
    if verbose:
        if hello:
            LOG.info("串口已打开: %s DTR=%d RTS=%d hello=%s",
                     port, int(ser.dtr), int(ser.rts), hello)
        else:
            LOG.info("串口已打开: %s DTR=%d RTS=%d",
                     port, int(ser.dtr), int(ser.rts))
    return ser


_EVENT_SCAN_CACHE: dict[tuple[str, str], tuple[tuple[int, int], dict | None, tuple | None]] = {}
_EVENT_SCAN_CACHE_LIMIT = 64


def _scan_file_for_event(path: Path, stat, event_type: str) -> tuple[dict | None, tuple | None]:
    """在单个会话文件中找指定类型的最新事件, 返回 (事件, 排序键)."""
    project_meta = session_project_meta(path)
    best_event = None
    best_key: tuple[float, float, int, str] | None = None
    line_no = 0
    try:
        f = path.open("rb")
    except OSError:
        return None, None
    with f:
        if event_type == "token_count" and stat.st_size > TOKEN_EVENT_SCAN_BYTES:
            f.seek(stat.st_size - TOKEN_EVENT_SCAN_BYTES)
            f.readline()
        for line in f:
            if not line.strip():
                continue
            try:
                raw = json.loads(line.decode("utf-8", "replace"))
            except json.JSONDecodeError:
                continue
            ev = parse_event(raw, project_meta) or parse_response_item(raw, project_meta)
            if ev and ev.get("type") == event_type:
                if event_type == "token_count" and not token_event_has_known_quota(ev):
                    line_no += 1
                    continue
                key = (
                    token_event_preference(ev) if event_type == "token_count" else 0,
                    event_sort_time(raw, stat.st_mtime),
                    stat.st_mtime,
                    line_no,
                    str(path),
                )
                if best_key is None or key > best_key:
                    best_key = key
                    best_event = ev
            line_no += 1
    return best_event, best_key


def latest_event_of_type(event_type: str) -> dict | None:
    """在最近的会话文件中找指定类型的最新事件.

    每个文件的扫描结果按 (size, mtime) 签名缓存: 文件没变化就不重读重解析,
    避免周期同步时反复解析数 MB JSONL."""
    best_event = None
    best_key: tuple | None = None
    sessions = recent_session_files()
    if not sessions:
        latest = latest_session_file()
        sessions = [latest] if latest else []

    for path in sessions:
        try:
            stat = path.stat()
        except FileNotFoundError:
            continue
        signature = (stat.st_size, stat.st_mtime_ns)
        cache_key = (str(path), event_type)
        cached = _EVENT_SCAN_CACHE.get(cache_key)
        if cached and cached[0] == signature:
            file_event, file_key = cached[1], cached[2]
        else:
            file_event, file_key = _scan_file_for_event(path, stat, event_type)
            _EVENT_SCAN_CACHE[cache_key] = (signature, file_event, file_key)
            while len(_EVENT_SCAN_CACHE) > _EVENT_SCAN_CACHE_LIMIT:
                _EVENT_SCAN_CACHE.pop(next(iter(_EVENT_SCAN_CACHE)))
        if file_event and (best_key is None or (file_key or ()) > best_key):
            best_key = file_key
            best_event = file_event
    return best_event


def latest_token_event(*, project_meta: dict | None = None) -> dict:
    """返回账号级最新 Token 快照.

    周额度通过官方 account/rateLimits/read 获取 limitId=codex 的 10080 分钟
    窗口。会话里的模型专属额度不能冒充账号额度；官方快照不可用时显示未知。
    project_meta 只用于给事件贴名称/图标/颜色等展示标签。
    """
    event = account_weekly_token_event()
    session_event = latest_event_of_type("token_count")
    session_total = int((session_event or {}).get("total_tokens") or 0)
    if event is None:
        event = {
            "type": "token_count",
            "total_tokens": cumulative_tokens_from_state(session_total),
            "primary_percent": PERCENT_UNKNOWN,
            "secondary_percent": PERCENT_UNKNOWN,
            "primary_reset": "--",
            "secondary_reset": "--",
            "plan": "",
            "primary_window_minutes": 0,
        }
    else:
        event = dict(event)
        event["total_tokens"] = cumulative_tokens_from_state(
            max(session_total, int(event.get("total_tokens") or 0))
        )
    if project_meta:
        out = dict(event)
        for key in ("project", "project_icon", "project_color"):
            if key in project_meta:
                out[key] = project_meta[key]
        return out
    return event


def replay_last(ser: serial.Serial, n: int) -> None:
    latest = latest_session_file()
    if latest is None or n <= 0:
        return
    print(f"📜 回放 {latest.name} 最后 {n} 个事件")
    events: list[dict] = []
    project_meta = session_project_meta(latest)
    with latest.open("rb") as f:
        for line in f:
            if not line.strip():
                continue
            try:
                raw = json.loads(line.decode("utf-8", "replace"))
            except json.JSONDecodeError:
                continue
            ev = parse_event(raw, project_meta) or parse_response_item(raw, project_meta)
            if ev:
                events.append(ev)
    for ev in events[-n:]:
        send(ser, ev)
        time.sleep(0.4)


def tail_loop(ser: serial.Serial) -> None:
    current: Path | None = None
    project_meta = project_meta_from_cwd(None)
    pos = 0
    last_token_sync = 0.0
    last_token_key: tuple | None = None
    while True:
        latest = latest_session_file()
        if latest is None:
            print("等待 codex 会话...")
            time.sleep(2)
            continue
        if latest != current:
            print(f"📄 会话切换 -> {latest}")
            current = latest
            # 新会话从文件末尾开始, 避免重放历史
            pos = latest.stat().st_size
            project_meta = session_project_meta(latest)
            invalidate_usage_cache()
            status = seed_session_status(current, project_meta)
            if status:
                send(ser, status)
            last_token_key = None
            last_token_sync = 0.0

        try:
            sz = current.stat().st_size
        except FileNotFoundError:
            current = None
            continue

        if sz < pos:
            print(f"⚠️ 会话文件被截断，跳过历史: {current}", file=sys.stderr)
            pos = sz
        if sz == pos:
            if time.time() - last_token_sync >= 30:
                token_event = latest_token_event(project_meta=project_meta)
                token_key = token_event_key(token_event)
                send(ser, token_event)
                last_token_key = token_key
                last_token_sync = time.time()
            time.sleep(0.3)
            continue

        with current.open("rb") as f:
            f.seek(pos)
            chunk = f.read()

        # 只消费到最后一个换行符: 写端可能正在写最后一行,
        # 半行留给下次读, 否则该事件会被永久跳过.
        nl = chunk.rfind(b"\n")
        if nl < 0:
            time.sleep(0.1)
            continue
        pos += nl + 1
        chunk = chunk[:nl]

        # 按行解析
        for line in chunk.splitlines():
            if not line.strip():
                continue
            try:
                raw = json.loads(line.decode("utf-8", "replace"))
            except json.JSONDecodeError:
                continue
            status = parse_session_status(raw, project_meta)
            if status:
                try:
                    send(ser, status)
                except serial.SerialException as e:
                    print(f"⚠️ 串口异常: {e}", file=sys.stderr)
                    return
            ev = parse_event(raw, project_meta) or parse_response_item(raw, project_meta)
            if ev:
                try:
                    if ev.get("type") == "token_count":
                        ev = normalize_token_event_for_send(ev)
                        token_key = token_event_key(ev)
                        if token_key == last_token_key:
                            last_token_sync = time.time()
                            continue
                    send(ser, ev)
                    if ev.get("type") == "token_count":
                        last_token_key = token_event_key(ev)
                        last_token_sync = time.time()
                except serial.SerialException as e:
                    print(f"⚠️ 串口异常: {e}", file=sys.stderr)
                    return


def main() -> int:
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    if serial is None:
        print("缺少 pyserial: pip install pyserial", file=sys.stderr)
        return 1

    p = argparse.ArgumentParser()
    p.add_argument("--port", help="例如 COM59；不填则自动查找 Codex USB CDC 串口")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--avatar", default="codex",
                   help="启动时同步的宠物形象: codex/tater/build-bot/context-cat 等")
    p.add_argument("--replay-last", type=int, default=0,
                   help="启动时先回放最新会话的最后 N 个事件 (调试用)")
    args = p.parse_args()

    print(f"📄 会话目录: {SESS_ROOT}")
    ser = None
    try:
        while True:
            detected_port = detect_codex_port()
            port = args.port or detected_port
            if args.port and detected_port and detected_port != args.port:
                print(f"📡 指定端口 {args.port} 不再是当前 Codex 设备，自动切换到 {detected_port}")
                port = detected_port
            if not port:
                print("⏳ 未找到 Codex USB CDC 串口，等待设备连接...", file=sys.stderr)
                time.sleep(1.5)
                continue
            if not args.port:
                print(f"📡 自动选择 Codex CDC 串口: {port}")

            try:
                print(f"📡 打开串口 {port} @ {args.baud}")
                ser = open_codex_serial(port, args.baud)
                latest = latest_session_file()
                project_meta = session_project_meta(latest)
                synced_avatar = send_pet_avatar(ser, args.avatar,
                                                project_meta=project_meta)
                print(f"🖼️ 已同步设备本地形象: {pet_display_name(synced_avatar)}")
                time.sleep(0.2)
                token_event = latest_token_event(project_meta=project_meta)
                print("📊 启动同步最新剩余用量")
                send(ser, token_event)
                time.sleep(0.2)
                if args.replay_last > 0:
                    replay_last(ser, args.replay_last)
                tail_loop(ser)
            except Exception as exc:
                print(f"⚠️ 串口链路断开: {exc}", file=sys.stderr)
            finally:
                if ser is not None:
                    try:
                        ser.close()
                    except Exception:
                        pass
                    ser = None
            print("⏳ 等待 Codex USB 设备重新连接...", file=sys.stderr)
            time.sleep(1.5)
    except KeyboardInterrupt:
        print("\n再见.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
