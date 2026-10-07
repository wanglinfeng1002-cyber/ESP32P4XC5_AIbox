"""Codex Desktop (Windows) 选择器自动化: 用 UI Automation 改推理强度与倍速。

Desktop 启动后只读一次 config.toml, 不监视外部改动; 屏幕上的切换要真正作用到
正在开的窗口, 只能操作它自己的选择器。实测要点 (Codex Desktop 26.8; 26.930 已从
安装包 zh-CN 资源核对锚点文案未变, 档位增加 Max 共六档):

- 主窗口标题 "ChatGPT", 类名 Chrome_WidgetWin_1, 进程 ChatGPT.exe。
- Chromium 默认不开无障碍树 (UIA 只看到 7 个 Pane); 对根 IAccessible 做一次
  IServiceProvider/IAccessible2 查询后, 才升到完整模式, 之后整个进程生命周期内
  保持开启。
- 输入框右下角按钮 "选择强度" / "选择模型" (也可能是 "5.6 Sol 极高" 这类), 点开后
  是同名 Menu: CheckBox 或 MenuItem "启用快速模式" (闪电)、MenuItem "选择模型"、
  MenuItem "强度" (用左右方向键调, 旁边 Text "5.6 Sol 极高，第 4 项，共 5 项")。
- 档位数量和当前位置从实际菜单读取，显示文案从关闭后的选择器按钮回读，
  不按下标推断运行时强度名称；控制前后核对当前任务及模型。

不做鼠标点击以外的任何全局操作; click_input 会短暂移动鼠标并让 Desktop 获得
焦点, 用完把鼠标放回原位。所有函数在非 Windows 或找不到窗口时返回 False/None。
"""
from __future__ import annotations

import logging
import hashlib
import re
import subprocess
import sys
import time

LOG = logging.getLogger("codex_desktop_ui")

# 档位文案取自 Desktop 26.930 的 zh-CN 资源 (composer.mode.local.reasoning.*.label):
# 极低/轻度/中/高/极高/Max/Ultra/持续/无；另保留 26.8 的旧文案。与 codex_tail.CODEX_EFFORT_LABEL_IDS
# 保持一致 (test_codex_controls 校验)。
EFFORT_LABELS = ("无", "极低", "最低", "轻度", "低", "中", "标准", "高", "深度",
                 "极高", "Max", "Ultra", "超高", "持续")
# 按钮可访问名要么是 "选择强度"，要么是 "<模型名> <档位文案>"。模型名可能多词
# ("5.3 Codex Spark 极高") 或带连字符 ("GPT-5.6-Sol 中")，只要求首词含字母或数字，
# 避免把以 " 高" 结尾的普通中文按钮误认成选择器。
PICKER_NAME_RE = re.compile(
    r"^(?:选择强度|Select effort|选择模型|Select model|"
    r"(?=\S*[A-Za-z0-9]).+\s(?:" + "|".join(map(re.escape, EFFORT_LABELS)) + r"))$")
POSITION_RE = re.compile(r"(.+?)，第 (\d+) 项，共 (\d+) 项")
# 当前 Desktop 会混用英文菜单名与中文条目，兼容两种无障碍名称。
MENU_NAMES = ("选择强度", "Select effort", "选择模型", "Select model")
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
    def connect(self, *, allow_restore: bool = True) -> bool:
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
                if not allow_restore:
                    continue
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
    def control_snapshot(self) -> dict:
        """只读取可见窗口；菜单未打开时快速模式为未知，不弹菜单轮询。"""
        buttons = self.window.descendants(control_type="Button")
        names = [b.element_info.name or '' for b in buttons]
        if '聊天操作' not in names:
            raise RuntimeError('无法确认当前任务标题')
        index = names.index('聊天操作')
        if index < 1:
            raise RuntimeError('当前任务标题缺失')
        title = names[index - 1]
        project = next((n for n in reversed(names[:index]) if n.startswith('项目：')), '')
        button = self._picker_button()
        label = button.element_info.name if button is not None else ''
        if label in MENU_NAMES:
            pos = self._read_position()
            label = pos[0] if pos else ''
        model, separator, effort = label.rpartition(' ')
        if not title or not separator or not model or not effort:
            raise RuntimeError('无法读取当前模型和强度文字')
        branch_index = names.index('提交或推送') if '提交或推送' in names else 0
        branch = names[branch_index - 1] if branch_index > 0 else ''
        identity = hashlib.sha256(f'{self.handle}|{project}|{title}|{branch}|{model}'.encode()).hexdigest()
        return {'identity': identity, 'title': f'{project} / {title}',
                'model': model, 'effort_label': effort,
                'menu_open': self._menu() is not None,
                'fast': self._fast_state(self._fast_checkbox()) if self._menu() else None}

    def _cancel_ultra_confirmation(self) -> bool:
        """权限确认必须由用户在电脑端决定；这里只取消本次待确认切换。"""
        for dialog in self.window.descendants(control_type='Window'):
            if dialog.element_info.name == '是否启用 Ultra 搭配完整访问权限？':
                for button in dialog.descendants(control_type='Button'):
                    if button.element_info.name == '关闭对话框':
                        self._click_button(button)
                        time.sleep(0.2)
                        return True
        return False

    def control_action(self, action: str, identity: str) -> dict:
        """按实际菜单档位移动；保持上下文一致，并在菜单关闭后回读文字。"""
        def guard():
            if self.control_snapshot()['identity'] != identity:
                raise RuntimeError('当前任务或模型已切换，停止控制')

        guard()
        if self._menu():
            raise RuntimeError('Desktop 菜单正在使用，请关闭后重试')
        if not self.open_menu():
            raise RuntimeError('无法打开 Desktop 选择器')
        actual_fast = None
        target_position = None
        try:
            guard()
            if action == 'cycle_effort':
                pos = self._read_position()
                if not pos or not 1 <= pos[1] <= pos[2] <= 10:
                    raise RuntimeError('Desktop 未提供有效的档位范围')
                target_position = pos[1] + 1 if pos[1] < pos[2] else 1
                item = self._find('MenuItem', STRENGTH_ITEM)
                if item is None:
                    raise RuntimeError('当前模型没有可操作的强度项')
                item.set_focus()
                time.sleep(0.2)
                for _ in range(10):
                    guard()
                    pos = self._read_position()
                    if not pos:
                        # Electron 重建菜单后可能短暂收起；回读后决定是否还需要按键。
                        if not self.open_menu():
                            raise RuntimeError('强度菜单状态已变化')
                        guard()
                        pos = self._read_position()
                        if not pos:
                            raise RuntimeError('强度菜单未提供位置')
                    if pos[1] == target_position:
                        break
                    item = self._find('MenuItem', STRENGTH_ITEM)
                    if item is None:
                        raise RuntimeError('强度项已不可访问')
                    item.set_focus()
                    time.sleep(0.1)
                    self._send_key('{RIGHT}' if pos[1] < target_position else '{LEFT}')
                    time.sleep(0.25)
                else:
                    raise RuntimeError('强度切换未达到目标档位')
            elif action == 'toggle_fast':
                box = self._fast_checkbox()
                current = self._fast_state(box)
                if current is None:
                    raise RuntimeError('当前模型不支持或未暴露快速模式')
                expected_fast = not current
                guard()
                if not self._click_button(box):
                    raise RuntimeError('快速模式按钮被遮挡')
                time.sleep(0.25)
            else:
                raise ValueError('未知控制动作')
            # 点击可能关闭/重建菜单，重新打开后再核对，不能仅凭 click 成功返回成功。
            self.close_menu()
            guard()
            if not self.open_menu():
                raise RuntimeError('操作后无法回读菜单')
            guard()
            actual_fast = self._fast_state(self._fast_checkbox())
            if target_position is not None:
                pos = self._read_position()
                if not pos or pos[1] != target_position:
                    raise RuntimeError('强度回读与目标不一致')
            elif actual_fast != expected_fast:
                raise RuntimeError('快速模式回读与目标不一致')
        except Exception:
            if self._cancel_ultra_confirmation():
                raise RuntimeError('Ultra 需要在电脑端确认权限，本次未启用') from None
            raise
        finally:
            self.close_menu()
        result = self.control_snapshot()
        if result['identity'] != identity:
            raise RuntimeError('操作后当前任务已变化')
        result['fast'] = actual_fast
        return result

    def _picker_button(self):
        buttons = [c for c in self.window.descendants(control_type="Button")
                   if PICKER_NAME_RE.match(c.element_info.name or "")]
        return buttons[-1] if buttons else None

    def _menu(self):
        for c in self.window.descendants(control_type="Menu"):
            if c.element_info.name in MENU_NAMES:
                return c
        return None

    def _read_position(self) -> tuple[str, int, int] | None:
        menu = self._menu()
        for c in menu.descendants(control_type="Text") if menu is not None else []:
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
        menu = self._menu()
        if menu is not None:
            # Chromium 可能将菜单复选框暴露为 MenuItem，而非 CheckBox。
            for control_type in ("CheckBox", "MenuItem"):
                for c in menu.descendants(control_type=control_type):
                    if FAST_CHECKBOX_RE.match(c.element_info.name or ""):
                        return c
        return None

    @staticmethod
    def _fast_state(box) -> bool | None:
        if box is None:
            return None
        try:
            state = box.get_toggle_state()
            return state == 1 if state in (0, 1) else None
        except Exception:
            name = box.element_info.name or ""
            return name == FAST_ON_NAME if FAST_CHECKBOX_RE.match(name) else None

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
        """诊断时读取位置及关闭菜单后的真实文字，不把菜单下标翻译成模型参数。"""
        if not self.open_menu():
            return None
        try:
            pos = self._read_position()
            fast = self._fast_state(self._fast_checkbox())
        finally:
            self.close_menu()
        state = self.control_snapshot()
        state.update(fast=fast, menu_position=pos)
        return state

    # ---- 写入 ----
    def set_effort(self, effort: str) -> bool:
        LOG.warning("不再按固定下标设置强度，请使用带上下文的下一档控制")
        return False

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
