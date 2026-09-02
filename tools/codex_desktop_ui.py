"""Codex Desktop (Windows) 选择器自动化: 用 UI Automation 改推理强度与倍速。

Desktop 启动后只读一次 config.toml, 不监视外部改动; 屏幕上的切换要真正作用到
正在开的窗口, 只能操作它自己的选择器。实测要点 (Codex Desktop 26.8):

- 主窗口标题 "ChatGPT", 类名 Chrome_WidgetWin_1, 进程 ChatGPT.exe。
- Chromium 默认不开无障碍树 (UIA 只看到 7 个 Pane); 对根 IAccessible 做一次
  IServiceProvider/IAccessible2 查询后, 才升到完整模式, 之后整个进程生命周期内
  保持开启。
- 输入框右下角按钮 "选择强度" (可访问名也可能是 "5.6 Sol 极高" 这类), 点开后
  是 Menu "选择强度": CheckBox "启用快速模式" (闪电)、MenuItem "选择模型"、
  MenuItem "强度" (用左右方向键调, 旁边 Text "5.6 Sol 极高，第 4 项，共 5 项")。
- 5 档顺序 = minimal/low/medium/high/xhigh, 文案 轻度/标准/深度/极高/(第 5 档
  当前不可达)。方向键改动立即作用于 Desktop 选择器, 不一定回写 config.toml。

不做鼠标点击以外的任何全局操作; click_input 会短暂移动鼠标并让 Desktop 获得
焦点, 用完把鼠标放回原位。所有函数在非 Windows 或找不到窗口时返回 False/None。
"""
from __future__ import annotations

import logging
import re
import subprocess
import sys
import time

LOG = logging.getLogger("codex_desktop_ui")

# Desktop 菜单 5 档 (轻度/标准/深度/极高/Ultra); 第 5 档运行时 id 是 ultra, xhigh 为旧名
EFFORT_ORDER = ("minimal", "low", "medium", "high", "ultra")
EFFORT_ALIASES = {"xhigh": "ultra", "max": "ultra"}
# 按钮可访问名要么是 "选择强度"，要么以版本号开头、档位文案结尾；模型名
# 可能由多个单词组成（例如 "5.3 Codex Spark 极高"），不能按固定三段解析。
PICKER_NAME_RE = re.compile(r"^(?:选择强度|\d+(?:\.\d+)?(?:\s+\S+)+\s+(?:轻度|标准|深度|极高|Ultra|最低|低|中|高))$")
POSITION_RE = re.compile(r"(.+?)，第 (\d+) 项，共 (\d+) 项")
MENU_NAME = "选择强度"
STRENGTH_ITEM = "强度"
# 闪电勾选框的名字随状态翻转: 关闭时 "启用快速模式"(toggle=0), 开启时 "启用标准模式"(toggle=1)
FAST_CHECKBOX_RE = re.compile(r"^启用(快速|标准)模式$")
FAST_ON_NAME = "启用标准模式"
WINDOW_TITLE = "ChatGPT"
WINDOW_CLASS = "Chrome_WidgetWin_1"

_ACCESSIBILITY_PRIMED = False


def available() -> bool:
    if not sys.platform.startswith("win"):
        return False
    try:
        import pywinauto  # noqa: F401
        return True
    except ImportError:
        return False


def desktop_process_running() -> bool:
    """窗口暂时不可访问时，区分 Desktop 未启动与自动化定位失败。"""
    if not sys.platform.startswith("win"):
        return False
    try:
        result = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq ChatGPT.exe", "/NH"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=3,
        )
    except (OSError, subprocess.SubprocessError):
        return False
    return result.returncode == 0 and "chatgpt.exe" in result.stdout.lower()


class DesktopPicker:
    """一次操作一个上下文: connect() 找窗口, set_effort()/set_fast() 各自开关菜单。"""

    def __init__(self) -> None:
        self.window = None
        self.handle = None

    # ---- 窗口与无障碍 ----
    def connect(self) -> bool:
        if not available():
            return False
        import ctypes
        from pywinauto import Application
        from pywinauto.findwindows import find_windows
        user32 = ctypes.windll.user32
        # 含隐藏窗口: Desktop 收进托盘后主窗口不可见, 但进程仍在; 同名的还有
        # 头像悬浮小窗等辅助窗口, 用"树里有选择器按钮"来辨认主窗口。
        handles = find_windows(title=WINDOW_TITLE, class_name=WINDOW_CLASS, visible_only=False)
        if not handles:
            LOG.info("未找到 Codex Desktop 窗口")
            return False
        # 可见的优先
        handles.sort(key=lambda h: 0 if user32.IsWindowVisible(h) else 1)
        for handle in handles:
            shown_by_us = False
            if not user32.IsWindowVisible(handle):
                user32.ShowWindow(handle, 9)  # SW_RESTORE: 从托盘/最小化还原
                user32.ShowWindow(handle, 5)  # SW_SHOW
                shown_by_us = True
                time.sleep(0.6)
            try:
                window = Application(backend="uia").connect(handle=handle).window(handle=handle)
                self.handle, self.window = handle, window
                self._prime_accessibility()
                if self._picker_button() is not None:
                    if shown_by_us:
                        LOG.info("Codex Desktop 主窗口已从托盘还原")
                    return True
            except Exception as exc:
                LOG.debug("窗口 %#x 不可用: %s", handle, exc)
            if shown_by_us:
                user32.ShowWindow(handle, 0)  # SW_HIDE: 不是主窗口, 还原成隐藏
        self.handle, self.window = None, None
        LOG.info("Codex Desktop 进程在跑, 但没有找到带选择器的主窗口")
        return False

    def _prime_accessibility(self) -> None:
        """让 Chromium 打开完整无障碍树: 对根 IAccessible 查询 IAccessible2。"""
        global _ACCESSIBILITY_PRIMED
        if _ACCESSIBILITY_PRIMED:
            return
        try:
            import ctypes
            import ctypes.wintypes as wt
            import comtypes
            import comtypes.client
            from comtypes import GUID, IUnknown
            comtypes.client.GetModule("oleacc.dll")
            from comtypes.gen import Accessibility as acc_mod
            oleacc = ctypes.oledll.oleacc
            root = ctypes.POINTER(acc_mod.IAccessible)()
            oleacc.AccessibleObjectFromWindow(wt.HWND(self.handle), wt.DWORD(0xFFFFFFFC),
                                              ctypes.byref(acc_mod.IAccessible._iid_), ctypes.byref(root))

            class IServiceProvider(IUnknown):
                _iid_ = GUID("{6d5140c1-7436-11ce-8034-00aa006009fa}")
                _methods_ = [comtypes.COMMETHOD([], ctypes.HRESULT, "QueryService",
                                                (["in"], ctypes.POINTER(GUID), "guidService"),
                                                (["in"], ctypes.POINTER(GUID), "riid"),
                                                (["out"], ctypes.POINTER(ctypes.c_void_p), "ppv"))]
            ia2 = GUID("{E89F726E-C4F4-4c19-BB19-B647D7FA8478}")
            try:
                sp = root.QueryInterface(IServiceProvider)
                sp.QueryService(ia2, ia2)
            except Exception:
                pass  # 查询本身就是触发条件, 返回值无所谓
        except Exception as exc:
            LOG.debug("无障碍预热失败: %s", exc)
        # 等 Chromium 把树建起来
        for _ in range(8):
            try:
                if len(self.window.descendants()) > 50:
                    _ACCESSIBILITY_PRIMED = True
                    return
            except Exception:
                pass
            time.sleep(0.5)

    # ---- 控件定位 ----
    def _picker_button(self):
        buttons = [c for c in self.window.descendants(control_type="Button")
                   if PICKER_NAME_RE.match(c.element_info.name or "")]
        return buttons[-1] if buttons else None

    def _menu(self):
        for c in self.window.descendants(control_type="Menu"):
            if c.element_info.name == MENU_NAME:
                return c
        return None

    def _read_position(self) -> tuple[str, int, int] | None:
        for c in self.window.descendants(control_type="Text"):
            m = POSITION_RE.search(c.element_info.name or "")
            if m:
                return m.group(1), int(m.group(2)), int(m.group(3))
        return None

    def _find(self, control_type: str, name: str):
        for c in self.window.descendants(control_type=control_type):
            if c.element_info.name == name:
                return c
        return None

    def _fast_checkbox(self):
        for c in self.window.descendants(control_type="CheckBox"):
            if FAST_CHECKBOX_RE.match(c.element_info.name or ""):
                return c
        return None

    @staticmethod
    def _fast_state(box) -> bool | None:
        if box is None:
            return None
        try:
            return box.get_toggle_state() == 1
        except Exception:
            return (box.element_info.name or "") == FAST_ON_NAME

    # ---- 前台与点击安全 ----
    def _bring_to_front(self) -> None:
        """点击是按屏幕坐标发的, 被别的窗口(截图工具/微信/终端)盖住就会点错。
        先记住原前台窗口, 把 Codex 拉到前台; 操作结束后由 _restore_front 还回去。

        后台进程直接 SetForegroundWindow 会被系统前台锁拒绝, 依次尝试:
        1) 直接 SetForegroundWindow; 2) AttachThreadInput 挂到当前前台线程再切;
        3) 都不行就临时 TOPMOST 置顶保证至少能点到。"""
        import ctypes
        user32 = ctypes.windll.user32
        kernel32 = ctypes.windll.kernel32
        if getattr(self, "_prev_front", None) is None:
            self._prev_front = user32.GetForegroundWindow()
        if user32.IsIconic(self.handle):
            user32.ShowWindow(self.handle, 9)  # SW_RESTORE
        if user32.GetForegroundWindow() == self.handle:
            return
        # 注意: 不能用 "轻按 ALT" 解前台锁 —— 会激活 Electron 的菜单栏, 之后的
        # 点击被菜单栏模式吃掉, 选择器打不开。
        user32.SetForegroundWindow(self.handle)
        time.sleep(0.15)
        if user32.GetForegroundWindow() == self.handle:
            return
        # 2) 挂到前台线程
        fg = user32.GetForegroundWindow()
        fg_tid = user32.GetWindowThreadProcessId(fg, None) if fg else 0
        my_tid = kernel32.GetCurrentThreadId()
        if fg_tid and fg_tid != my_tid:
            user32.AttachThreadInput(my_tid, fg_tid, True)
            try:
                user32.BringWindowToTop(self.handle)
                user32.SetForegroundWindow(self.handle)
            finally:
                user32.AttachThreadInput(my_tid, fg_tid, False)
            time.sleep(0.15)
        if user32.GetForegroundWindow() == self.handle:
            return
        # 3) 临时置顶: 至少保证按钮不被遮挡; 操作完由 _restore_front 取消置顶
        HWND_TOPMOST, HWND_NOTOPMOST = -1, -2
        SWP_NOMOVE, SWP_NOSIZE, SWP_SHOWWINDOW = 0x0002, 0x0001, 0x0040
        user32.SetWindowPos(self.handle, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW)
        self._topmost_applied = True
        time.sleep(0.15)

    def _is_foreground(self) -> bool:
        import ctypes
        return ctypes.windll.user32.GetForegroundWindow() == self.handle

    def _send_key(self, key_name: str) -> None:
        """方向键/ESC: Codex 在前台就用 type_keys; 否则用 PostMessage 投递给
        Codex 窗口, 绝不把按键打进当前前台的其它程序。"""
        import ctypes
        vk = {"{LEFT}": 0x25, "{RIGHT}": 0x27, "{ESC}": 0x1B}[key_name]
        if self._is_foreground():
            self.window.type_keys(key_name, set_foreground=False)
            return
        user32 = ctypes.windll.user32
        user32.PostMessageW(self.handle, 0x0100, vk, 0)           # WM_KEYDOWN
        user32.PostMessageW(self.handle, 0x0101, vk, 0xC0000000)  # WM_KEYUP

    def _restore_front(self) -> None:
        import ctypes
        user32 = ctypes.windll.user32
        if getattr(self, "_topmost_applied", False):
            user32.SetWindowPos(self.handle, -2, 0, 0, 0, 0, 0x0002 | 0x0001)  # HWND_NOTOPMOST
            self._topmost_applied = False
        prev = getattr(self, "_prev_front", None)
        self._prev_front = None
        if prev and prev != self.handle and user32.IsWindow(prev):
            try:
                user32.SetForegroundWindow(prev)
            except Exception:
                pass

    def _point_owned_by_us(self, x: int, y: int) -> bool:
        import ctypes
        import ctypes.wintypes as wt
        user32 = ctypes.windll.user32
        h = user32.WindowFromPoint(wt.POINT(x, y))
        return user32.GetAncestor(h, 2) == self.handle

    # ---- 菜单开关 ----
    def open_menu(self) -> bool:
        # 残留的菜单(例如上次误入模型子菜单)先关掉, 保证从主菜单开始
        if self._menu():
            self.close_menu()
        button = self._picker_button()
        if button is None:
            LOG.info("未找到选择器按钮")
            return False
        import ctypes
        import ctypes.wintypes as wt
        user32 = ctypes.windll.user32
        rect = button.element_info.rectangle
        cx, cy = (rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2
        # 非前台窗口收到的第一下点击往往只被当作"激活", 不会真正触发按钮;
        # 所以只要 Codex 不在前台就先拉前台, 点完没出菜单再补点一次。
        if not self._is_foreground() or not self._point_owned_by_us(cx, cy):
            self._bring_to_front()
            if not self._point_owned_by_us(cx, cy):
                LOG.info("选择器按钮被其它窗口遮挡, 放弃点击")
                return False
        pt = wt.POINT()
        try:
            user32.GetCursorPos(ctypes.byref(pt))
        except Exception:
            pt = None
        for attempt in range(2):
            button.click_input()
            for _ in range(8):
                if self._menu():
                    break
                time.sleep(0.15)
            if self._menu():
                break
            LOG.info("选择器点击第 %d 次未打开菜单, 重试", attempt + 1)
            button = self._picker_button() or button
        if pt is not None:
            try:
                user32.SetCursorPos(pt.x, pt.y)
            except Exception:
                pass
        return self._menu() is not None

    def close_menu(self) -> None:
        """连按 ESC 直到菜单(含模型子菜单)全部关闭, 最多 3 次; 然后把前台窗口还给用户。"""
        try:
            for _ in range(3):
                if not self._menu():
                    return
                self._send_key("{ESC}")
                time.sleep(0.3)
        finally:
            self._restore_front()

    # ---- 读取 ----
    def read_state(self) -> dict | None:
        """返回 {"effort": str|None, "fast": bool|None, "label": str}; 会短暂打开菜单。"""
        if not self.open_menu():
            return None
        try:
            pos = self._read_position()
            effort = None
            label = ""
            if pos:
                label, index, total = pos
                if 1 <= index <= len(EFFORT_ORDER):
                    effort = EFFORT_ORDER[index - 1]
            fast = self._fast_state(self._fast_checkbox())
            return {"effort": effort, "fast": fast, "label": label}
        finally:
            self.close_menu()

    # ---- 写入 ----
    def set_effort(self, effort: str) -> bool:
        effort = (effort or "").strip().lower()
        effort = EFFORT_ALIASES.get(effort, effort)
        if effort not in EFFORT_ORDER:
            return False
        target = EFFORT_ORDER.index(effort) + 1
        if not self.open_menu():
            return False
        try:
            item = self._find("MenuItem", STRENGTH_ITEM)
            if item is None:
                return False
            try:
                item.set_focus()
            except Exception:
                pass
            time.sleep(0.2)
            for _ in range(8):
                pos = self._read_position()
                if not pos:
                    return False
                _, index, _ = pos
                if index == target:
                    return True
                self._send_key("{RIGHT}" if target > index else "{LEFT}")
                time.sleep(0.3)
                after = self._read_position()
                if after is None:
                    # 最右档不可达时 RIGHT 会把焦点带进"选择模型"子菜单
                    LOG.info("强度档位 %d 不可达 (焦点离开强度项), 已回退", target)
                    return False
                if after[1] == index:
                    LOG.info("强度档位 %d 不可达 (停在 %d)", target, index)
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
            box.click_input()
            time.sleep(0.5)
            # 点击后勾选框会改名重建, 重新查找再核对
            return self._fast_state(self._fast_checkbox()) == bool(on)
        finally:
            self.close_menu()


    # ---- 听写 (语音对话) ----
    # 空闲: 输入框右侧 Button "听写"; 听写中: "取消听写" / "停止听写" / "转录并发送"。
    def _composer_button(self, name: str):
        for c in self.window.descendants(control_type="Button"):
            if c.element_info.name == name:
                return c
        return None

    def _click_button(self, button) -> bool:
        rect = button.element_info.rectangle
        cx, cy = (rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2
        if not self._is_foreground() or not self._point_owned_by_us(cx, cy):
            self._bring_to_front()
            if not self._point_owned_by_us(cx, cy):
                LOG.info("按钮 %r 被其它窗口遮挡, 放弃点击", button.element_info.name)
                return False
        import ctypes
        import ctypes.wintypes as wt
        pt = wt.POINT()
        ctypes.windll.user32.GetCursorPos(ctypes.byref(pt))
        button.click_input()
        try:
            ctypes.windll.user32.SetCursorPos(pt.x, pt.y)
        except Exception:
            pass
        return True

    def dictation_state(self) -> bool | None:
        """True 听写中, False 空闲, None 找不到输入框按钮。"""
        if self._composer_button("停止听写") is not None:
            return True
        if self._composer_button("听写") is not None:
            return False
        return None

    def set_dictation(self, action: str) -> tuple[bool, bool | None]:
        """action: start / send / cancel / toggle。返回 (成功, 结束后是否在听写)。"""
        state = self.dictation_state()
        if state is None:
            return False, None
        if action == "toggle":
            action = "send" if state else "start"
        try:
            if action == "start":
                if state:
                    return True, True
                button = self._composer_button("听写")
            elif action == "send":
                if not state:
                    return True, False
                button = self._composer_button("转录并发送")
            elif action == "cancel":
                if not state:
                    return True, False
                button = self._composer_button("取消听写")
            else:
                return False, state
            if button is None or not self._click_button(button):
                return False, state
            if action == "start":
                for _ in range(12):
                    time.sleep(0.25)
                    if self.dictation_state() is True:
                        return True, True
                return False, self.dictation_state()
            # send/cancel: Desktop 转录期间那排按钮仍显示"停止听写", 可能持续数秒;
            # 以"停止听写"消失为结束标志 (None 也算, 即按钮行正在切换), 最长等 8 秒。
            for _ in range(32):
                time.sleep(0.25)
                if self.dictation_state() is not True:
                    return True, False
            LOG.info("转录/取消后 8 秒内仍显示听写中, 按未结束上报")
            return True, True
        finally:
            self._restore_front()


def apply_dictation(action: str) -> tuple[bool, bool | None]:
    picker = DesktopPicker()
    if not picker.connect():
        return False, None
    return picker.set_dictation(action)


def apply_effort(effort: str) -> bool:
    """给上位机用的一次性入口: 找窗口 -> 改强度 -> 关菜单。找不到窗口返回 False。"""
    picker = DesktopPicker()
    if not picker.connect():
        return False
    return picker.set_effort(effort)


def apply_fast(on: bool) -> bool:
    picker = DesktopPicker()
    if not picker.connect():
        return False
    return picker.set_fast(on)


def read_state() -> dict | None:
    picker = DesktopPicker()
    if not picker.connect():
        return None
    return picker.read_state()


def diagnose() -> dict:
    """分步自检: 窗口 -> 无障碍树规模 -> 选择器按钮 -> 打开菜单 -> 读取状态。"""
    report: dict = {"available": available()}
    if not report["available"]:
        return report
    picker = DesktopPicker()
    report["window"] = picker.connect()
    if not report["window"]:
        return report
    try:
        report["descendants"] = len(picker.window.descendants())
    except Exception as exc:
        report["descendants_error"] = f"{type(exc).__name__}: {str(exc)[:80]}"
        return report
    button = picker._picker_button()
    report["picker_button"] = button.element_info.name if button is not None else None
    if button is None:
        return report
    try:
        report["state"] = picker.read_state()
    except Exception as exc:
        report["state_error"] = f"{type(exc).__name__}: {str(exc)[:80]}"
    finally:
        picker.close_menu()
    return report


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    argv = sys.argv[1:]
    if not argv or argv[0] == "read":
        print(read_state())
    elif argv[0] == "effort" and len(argv) > 1:
        print("ok" if apply_effort(argv[1]) else "fail")
    elif argv[0] == "fast" and len(argv) > 1:
        print("ok" if apply_fast(argv[1].lower() in ("1", "on", "true")) else "fail")
    elif argv[0] == "dictation" and len(argv) > 1:
        print(apply_dictation(argv[1]))
    else:
        print("用法: codex_desktop_ui.py read | effort <level> | fast on|off")
