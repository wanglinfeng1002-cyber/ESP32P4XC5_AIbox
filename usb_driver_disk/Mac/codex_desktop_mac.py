"""Codex Desktop (macOS) 选择器自动化: 用 Accessibility (AX) API 改推理强度/倍速/听写。

与 tools/codex_desktop_ui.py (Windows UI Automation) 对外接口一致:
    available() / desktop_process_running() / DesktopPicker / apply_* / read_state / diagnose

macOS 要点 (与 Windows 的对应关系):
- 找应用: NSWorkspace 里 bundleIdentifier 以 com.openai. 开头且 localizedName 为
  Codex/ChatGPT 的进程 (Codex Desktop 在 mac 上也是 Electron, 窗口标题 "ChatGPT")。
- Chromium 默认不开无障碍树: 给应用元素设 AXManualAccessibility=true (以及
  AXEnhancedUserInterface) 后才会建树, 相当于 Windows 上的 IAccessible2 查询。
- 控件: AXButton (标题在 AXTitle 或 AXDescription) "选择强度"/"听写"/"停止听写"/
  "转录并发送"/"取消听写"; 菜单 AXMenu "选择强度" 内 AXCheckBox "启用快速模式"/
  "启用标准模式" (AXValue 0/1)、AXMenuItem "强度"、AXStaticText "…，第 N 项，共 5 项"。
- 动作: AXPress 代替鼠标点击 (不用拉前台、不动鼠标); 强度用左右方向键, 通过
  CGEventPostToPid 只发给 Codex 进程, 不影响当前前台应用。

前置条件: 运行上位机的 python (venv 里的 python3, 由 PM2 启动) 必须在
"系统设置 → 隐私与安全性 → 辅助功能" 里被允许, 否则 AX 调用全部返回 kAXErrorAPIDisabled。
首次调用 AXIsProcessTrustedWithOptions(prompt=True) 会弹出授权提示。

⚠️ 本模块在没有 Mac 的环境下按 Chromium/Electron 的 AX 行为编写, 未实测。
先在 Mac 上执行 `python3 codex_desktop_mac.py dump` 导出实际控件树, 再按需校正名字。
"""
from __future__ import annotations

import logging
import re
import sys
import time

LOG = logging.getLogger("codex_desktop_mac")

EFFORT_ORDER = ("minimal", "low", "medium", "high", "ultra")
EFFORT_ALIASES = {"xhigh": "ultra", "max": "ultra"}
PICKER_NAME_RE = re.compile(r"^(?:选择强度|\d+(?:\.\d+)?(?:\s+\S+){2,})$")
POSITION_RE = re.compile(r"(.+?)，第 (\d+) 项，共 (\d+) 项")
MENU_NAME = "选择强度"
STRENGTH_ITEM = "强度"
FAST_CHECKBOX_RE = re.compile(r"^启用(快速|标准)模式$")
FAST_ON_NAME = "启用标准模式"
APP_NAMES = ("Codex", "ChatGPT")
BUNDLE_PREFIX = "com.openai."

KEY_LEFT = 123
KEY_RIGHT = 124
KEY_ESC = 53

_AX_PRIMED_PIDS: set[int] = set()


def available() -> bool:
    if sys.platform != "darwin":
        return False
    try:
        import ApplicationServices  # noqa: F401  (pyobjc-framework-ApplicationServices)
        import AppKit  # noqa: F401
        import Quartz  # noqa: F401
        return True
    except ImportError:
        return False


def _running_app():
    from AppKit import NSWorkspace
    for app in NSWorkspace.sharedWorkspace().runningApplications():
        bundle = str(app.bundleIdentifier() or "")
        name = str(app.localizedName() or "")
        if bundle.startswith(BUNDLE_PREFIX) and name in APP_NAMES:
            return app
    return None


def desktop_process_running() -> bool:
    if sys.platform != "darwin":
        return False
    try:
        return _running_app() is not None
    except Exception:
        return False


def accessibility_trusted(prompt: bool = False) -> bool:
    """是否已获辅助功能授权; prompt=True 时未授权会弹系统提示。"""
    try:
        from ApplicationServices import AXIsProcessTrustedWithOptions
        from Foundation import NSDictionary
        opts = NSDictionary.dictionaryWithObject_forKey_(bool(prompt), "AXTrustedCheckOptionPrompt")
        return bool(AXIsProcessTrustedWithOptions(opts))
    except Exception as exc:
        LOG.debug("AXIsProcessTrustedWithOptions 失败: %s", exc)
        return False


class AXElement:
    """AXUIElementRef 的薄包装: 属性读写、动作、子树遍历。"""

    def __init__(self, ref) -> None:
        self.ref = ref

    def attr(self, name: str):
        from ApplicationServices import AXUIElementCopyAttributeValue
        err, value = AXUIElementCopyAttributeValue(self.ref, name, None)
        return value if err == 0 else None

    def set_attr(self, name: str, value) -> bool:
        from ApplicationServices import AXUIElementSetAttributeValue
        return AXUIElementSetAttributeValue(self.ref, name, value) == 0

    def press(self) -> bool:
        from ApplicationServices import AXUIElementPerformAction
        return AXUIElementPerformAction(self.ref, "AXPress") == 0

    @property
    def role(self) -> str:
        return str(self.attr("AXRole") or "")

    @property
    def name(self) -> str:
        for key in ("AXTitle", "AXDescription", "AXValue"):
            value = self.attr(key)
            if isinstance(value, str) and value.strip():
                return value.strip()
        return ""

    @property
    def children(self) -> list["AXElement"]:
        kids = self.attr("AXChildren") or []
        return [AXElement(k) for k in kids]

    def walk(self, max_depth: int = 40, limit: int = 6000):
        stack = [(self, 0)]
        seen = 0
        while stack and seen < limit:
            el, depth = stack.pop()
            seen += 1
            yield el, depth
            if depth < max_depth:
                stack.extend((c, depth + 1) for c in reversed(el.children))


class DesktopPicker:
    def __init__(self) -> None:
        self.app = None
        self.pid = 0
        self.root: AXElement | None = None

    # ---- 应用与无障碍 ----
    def connect(self) -> bool:
        if not available():
            return False
        if not accessibility_trusted(prompt=True):
            LOG.warning("未获辅助功能授权: 系统设置 → 隐私与安全性 → 辅助功能 里允许运行上位机的 python")
            return False
        app = _running_app()
        if app is None:
            LOG.info("未找到 Codex Desktop 进程")
            return False
        from ApplicationServices import AXUIElementCreateApplication
        self.app = app
        self.pid = int(app.processIdentifier())
        self.root = AXElement(AXUIElementCreateApplication(self.pid))
        self._prime_accessibility()
        return True

    def _prime_accessibility(self) -> None:
        """Chromium/Electron 只有在被要求时才建 AX 树: 设置 AXManualAccessibility。"""
        if self.pid in _AX_PRIMED_PIDS or self.root is None:
            return
        self.root.set_attr("AXManualAccessibility", True)
        self.root.set_attr("AXEnhancedUserInterface", True)
        for _ in range(10):
            count = sum(1 for _ in self.root.walk(limit=200))
            if count > 50:
                _AX_PRIMED_PIDS.add(self.pid)
                return
            time.sleep(0.5)

    # ---- 控件定位 ----
    def _find_all(self, role: str, name_re=None, name=None) -> list[AXElement]:
        out = []
        for el, _ in self.root.walk():
            if el.role != role:
                continue
            nm = el.name
            if name is not None and nm != name:
                continue
            if name_re is not None and not name_re.match(nm):
                continue
            out.append(el)
        return out

    def _first(self, role: str, name=None, name_re=None) -> AXElement | None:
        found = self._find_all(role, name_re=name_re, name=name)
        return found[-1] if found else None

    def _picker_button(self) -> AXElement | None:
        return self._first("AXButton", name_re=PICKER_NAME_RE)

    def _menu(self) -> AXElement | None:
        return self._first("AXMenu", name=MENU_NAME)

    def _read_position(self) -> tuple[str, int, int] | None:
        for el, _ in self.root.walk():
            if el.role != "AXStaticText":
                continue
            m = POSITION_RE.search(el.name)
            if m:
                return m.group(1), int(m.group(2)), int(m.group(3))
        return None

    def _fast_checkbox(self) -> AXElement | None:
        return self._first("AXCheckBox", name_re=FAST_CHECKBOX_RE)

    @staticmethod
    def _fast_state(box: AXElement | None) -> bool | None:
        if box is None:
            return None
        value = box.attr("AXValue")
        if isinstance(value, (int, bool)):
            return bool(value)
        return box.name == FAST_ON_NAME

    # ---- 键盘 (只发给 Codex 进程) ----
    def _key(self, keycode: int, repeat: int = 1) -> None:
        import Quartz
        for _ in range(repeat):
            down = Quartz.CGEventCreateKeyboardEvent(None, keycode, True)
            up = Quartz.CGEventCreateKeyboardEvent(None, keycode, False)
            Quartz.CGEventPostToPid(self.pid, down)
            Quartz.CGEventPostToPid(self.pid, up)
            time.sleep(0.05)

    # ---- 菜单 ----
    def open_menu(self) -> bool:
        if self._menu():
            self.close_menu()
        button = self._picker_button()
        if button is None:
            LOG.info("未找到选择器按钮")
            return False
        if not button.press():
            return False
        for _ in range(10):
            if self._menu():
                return True
            time.sleep(0.15)
        return False

    def close_menu(self) -> None:
        for _ in range(3):
            if not self._menu():
                return
            self._key(KEY_ESC)
            time.sleep(0.3)

    # ---- 读取 / 写入 ----
    def read_state(self) -> dict | None:
        if not self.open_menu():
            return None
        try:
            pos = self._read_position()
            effort = None
            label = ""
            if pos:
                label, index, _total = pos
                if 1 <= index <= len(EFFORT_ORDER):
                    effort = EFFORT_ORDER[index - 1]
            return {"effort": effort, "fast": self._fast_state(self._fast_checkbox()), "label": label}
        finally:
            self.close_menu()

    def set_effort(self, effort: str) -> bool:
        effort = EFFORT_ALIASES.get((effort or "").strip().lower(), (effort or "").strip().lower())
        if effort not in EFFORT_ORDER:
            return False
        target = EFFORT_ORDER.index(effort) + 1
        if not self.open_menu():
            return False
        try:
            item = self._first("AXMenuItem", name=STRENGTH_ITEM)
            if item is None:
                return False
            item.set_attr("AXFocused", True)
            time.sleep(0.2)
            for _ in range(8):
                pos = self._read_position()
                if not pos:
                    return False
                _, index, _ = pos
                if index == target:
                    return True
                self._key(KEY_RIGHT if target > index else KEY_LEFT)
                time.sleep(0.3)
                after = self._read_position()
                if after is None or after[1] == index:
                    LOG.info("强度档位 %d 不可达", target)
                    return False
            return False
        finally:
            self.close_menu()

    def set_fast(self, on: bool) -> bool:
        if not self.open_menu():
            return False
        try:
            box = self._fast_checkbox()
            if box is None:
                return False
            if self._fast_state(box) == bool(on):
                return True
            box.press()
            time.sleep(0.5)
            return self._fast_state(self._fast_checkbox()) == bool(on)
        finally:
            self.close_menu()

    # ---- 听写 ----
    def dictation_state(self) -> bool | None:
        if self._first("AXButton", name="停止听写") is not None:
            return True
        if self._first("AXButton", name="听写") is not None:
            return False
        return None

    def set_dictation(self, action: str) -> tuple[bool, bool | None]:
        state = self.dictation_state()
        if state is None:
            return False, None
        if action == "toggle":
            action = "send" if state else "start"
        names = {"start": "听写", "send": "转录并发送", "cancel": "取消听写"}
        if action not in names:
            return False, state
        if action == "start" and state:
            return True, True
        if action != "start" and not state:
            return True, False
        button = self._first("AXButton", name=names[action])
        if button is None or not button.press():
            return False, state
        if action == "start":
            for _ in range(12):
                time.sleep(0.25)
                if self.dictation_state() is True:
                    return True, True
            return False, self.dictation_state()
        for _ in range(32):
            time.sleep(0.25)
            if self.dictation_state() is not True:
                return True, False
        return True, True

    # ---- 诊断 ----
    def dump(self, max_items: int = 400) -> list[str]:
        lines = []
        for el, depth in self.root.walk():
            nm = el.name
            role = el.role
            if role in ("AXButton", "AXMenu", "AXMenuItem", "AXCheckBox", "AXStaticText", "AXTextArea", "AXRadioButton") and nm:
                lines.append(f"{'  ' * min(depth, 20)}{role} {nm[:60]!r}")
                if len(lines) >= max_items:
                    break
        return lines


def apply_effort(effort: str) -> bool:
    picker = DesktopPicker()
    return picker.connect() and picker.set_effort(effort)


def apply_fast(on: bool) -> bool:
    picker = DesktopPicker()
    return picker.connect() and picker.set_fast(on)


def apply_dictation(action: str) -> tuple[bool, bool | None]:
    picker = DesktopPicker()
    if not picker.connect():
        return False, None
    return picker.set_dictation(action)


def read_state() -> dict | None:
    picker = DesktopPicker()
    if not picker.connect():
        return None
    return picker.read_state()


def diagnose() -> dict:
    report: dict = {"available": available()}
    if not report["available"]:
        return report
    report["trusted"] = accessibility_trusted(prompt=False)
    report["process"] = desktop_process_running()
    picker = DesktopPicker()
    report["window"] = picker.connect()
    if not report["window"]:
        return report
    report["elements"] = sum(1 for _ in picker.root.walk(limit=3000))
    button = picker._picker_button()
    report["picker_button"] = button.name if button else None
    try:
        report["state"] = picker.read_state()
    except Exception as exc:
        report["state_error"] = f"{type(exc).__name__}: {str(exc)[:80]}"
    return report


if __name__ == "__main__":
    import json
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    argv = sys.argv[1:]
    if not argv or argv[0] == "read":
        print(json.dumps(diagnose(), ensure_ascii=False, indent=1))
    elif argv[0] == "dump":
        picker = DesktopPicker()
        if picker.connect():
            print("\n".join(picker.dump()))
        else:
            print("连接失败: 请确认 Desktop 已运行且已授予辅助功能权限")
    elif argv[0] == "effort" and len(argv) > 1:
        print("ok" if apply_effort(argv[1]) else "fail")
    elif argv[0] == "fast" and len(argv) > 1:
        print("ok" if apply_fast(argv[1].lower() in ("1", "on", "true")) else "fail")
    elif argv[0] == "dictation" and len(argv) > 1:
        print(apply_dictation(argv[1]))
    else:
        print("用法: codex_desktop_mac.py read | dump | effort <level> | fast on|off | dictation start|send|cancel|toggle")
