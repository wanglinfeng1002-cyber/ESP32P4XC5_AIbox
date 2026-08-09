#!/usr/bin/env python3
"""最小回环测试: 往 P4 USB CDC 推几条 JSON, 验证宠物/卡片是否更新.

用法: python tools/smoke_test.py --port COM58
"""

from __future__ import annotations

import argparse
import json
import sys
import time

import serial
import codex_tail

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")

CODEX_USB_VID = 0x303A
CODEX_USB_PID = 0x4001


EVENTS = [
    {"type": "pet_avatar", "avatar": "codex"},
    {"type": "task_started"},
    {"type": "user_message", "text": "你好 codedX, 帮我看下当前小程序的 BUG."},
    {"type": "reasoning"},
    {"type": "function_call", "text": "read main.c"},
    {"type": "tool_result", "text": "Exit code: 0"},
    {"type": "agent_message",
     "text": "已经定位到一处空指针, 在 render_frame 第 142 行."},
    {"type": "function_call", "text": "apply_patch"},
    {"type": "tool_result", "text": "Exit code: 0"},
    {"type": "agent_message", "text": "修好了, 重新跑下编译看看."},
    {"type": "token_count", "total_tokens": 5600000000,
     "primary_percent": 92, "secondary_percent": 48,
     "primary_reset": "22:12", "secondary_reset": "5月27日"},
    {"type": "task_complete"},
    {"type": "pet_avatar", "avatar": "codex"},
]


def detect_codex_port() -> str | None:
    """自动查找固件暴露的 Codex USB CDC 串口."""
    from serial.tools import list_ports

    matches = []
    for port in list_ports.comports():
        if port.vid == CODEX_USB_VID and port.pid == CODEX_USB_PID:
            matches.append(port)
    if not matches:
        return None
    return matches[0].device


def open_codex_serial(port: str, baud: int) -> serial.Serial:
    ser = serial.Serial(port, baud, timeout=1, write_timeout=2)
    ser.dtr = True
    ser.rts = True
    time.sleep(0.2)
    ser.reset_input_buffer()
    ser.reset_output_buffer()
    print(f"serial ready: DTR={int(ser.dtr)} RTS={int(ser.rts)}")
    return ser


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--port", help="例如 COM59；不填则自动查找 Codex USB CDC 串口")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--delay", type=float, default=1.5,
                   help="seconds between messages")
    p.add_argument("--avatar",
                   help="先同步设备本地宠物形象，例如 codex/dewey/fireball")
    args = p.parse_args()

    port = args.port or detect_codex_port()
    if not port:
        print("❌ 未找到 Codex USB CDC 串口，请确认板子已连接，或手动指定 --port COMx",
              file=sys.stderr)
        return 2
    if not args.port:
        print(f"📡 自动选择 Codex CDC 串口: {port}")

    print(f"opening {port} @ {args.baud}")
    s = open_codex_serial(port, args.baud)
    time.sleep(0.3)
    if args.avatar:
        avatar = codex_tail.send_pet_avatar(s, args.avatar, echo=True)
        print(f"avatar: {avatar}")
        time.sleep(0.5)
    for ev in EVENTS:
        ev = dict(ev)
        ev.setdefault("time", time.strftime("%H:%M"))
        ev.setdefault("project", "esp32p4_6.2in_axs15260d")
        ev.setdefault("project_icon", "E")
        ev.setdefault("project_color", 0x059669)
        line = json.dumps(ev, ensure_ascii=False) + "\n"
        s.write(line.encode("utf-8"))
        s.flush()
        print(f"→ {line.strip()}")
        time.sleep(args.delay)
    s.close()
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
