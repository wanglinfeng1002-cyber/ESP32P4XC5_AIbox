"""Codex Desktop (macOS) 选择器自动化: 用 Accessibility (AX) API 改推理强度/倍速/听写。

与 tools/codex_desktop_ui.py (Windows UI Automation) 对外接口一致:
    available() / desktop_process_running() / DesktopPicker / apply_* / read_state / diagnose

macOS 实测要点 (Codex Desktop 152.x, ChatGPT.app, bundle com.openai.codex, 2026-09):
- 找应用: NSWorkspace 里 bundleIdentifier 以 com.openai. 开头且 localizedName 为
  Codex/ChatGPT 的进程 (同前缀还有 com.openai.sky.* 的 Computer Use 服务, 名字不同)。
- Chromium 默认不建 AX 树: 应用元素只有两个 AXMenuBar (200 多个菜单项)。给应用元素设
  AXManualAccessibility / AXEnhancedUserInterface 后才出现 AXWindow -> AXWebArea。
  判定"树已建好"必须看有没有 AXWindow 和 AXWebArea, 不能数节点总数 (菜单栏就够 50)。
  主窗口在其它桌面空间/被最小化时 AXWindows 为空, 此时无法操作, 需明确报错。
- 选择器是输入框右下的 AXPopUpButton, 标题 "<模型名> <档位>" 例如 "GPT-6 Astra 高",
  模型名不一定以数字开头; 空态标题是 "选择强度"。
- 输入框那排还有 AXButton "听写" / "开启语音聊天"; 听写中变成 "取消听写"/"停止听写"/
  "转录并发送" (与 Windows 一致, 同一套 React 界面)。
- 菜单实测 (AXPress 选择器后出现, 名字全在 AXDescription 上):
    AXGroup "Select effort"                  菜单容器 (英文 aria-label, 不是 "选择强度")
      AXMenuItem "Select model" / "Reset to default"
      AXMenuItem "启用快速模式"  AXValue 0/1  倍速开关 (开启后改名 "启用标准模式")
      AXMenuItem "强度"                       焦点放这里后用左右方向键调档
      AXStaticText "GPT-6 Astra 深度，第 3 项，共 5 项。"  当前档位
  选择器打开期间自身改名 "Select effort"。五档 (gpt-6-astra 实测, config=high 时停在第 3 项,
  按钮短标签 高): 轻度=low, 标准=medium, 深度=high, 极高=xhigh, Ultra=ultra; 与 Windows
  版按 minimal 起算的假设差一档, 这里按实测顺序 EFFORT_SLOTS 定位并用档位文案复核。
  Desktop 26.930 起为六档, 极高与 Ultra 之间新增 Max (文案取自安装包 zh-CN 资源,
  中/高 取代了旧的 标准/深度, 两套文案都收录)。
  Desktop 改选择器不会回写 config.toml。
- 动作: AXPress 代替鼠标点击 (不抢前台、不动鼠标); 方向键/ESC 通过 CGEventPostToPid
  只发给 Codex 进程, 不影响当前前台应用。

前置条件: 运行上位机的 python 必须在 "系统设置 → 隐私与安全性 → 辅助功能" 里被
允许, 否则 AX 调用全部返回 kAXErrorAPIDisabled。TCC 按进程可执行文件记账:
venv/bin/python 是符号链接, 真正要加进名单的是它解析出的 Homebrew/python.org
解释器 (accessibility_target_path()); 从 Terminal 手工运行时权限归 Terminal,
由 PM2/launchd 拉起的后台进程则必须单独授权。
`python3 codex_desktop_mac.py grant` 会打开辅助功能设置并在 Finder 里选中该
解释器, 拖进列表勾选即可; 系统提示框每个进程只弹一次, 不会随每次触摸重复弹出。
"""
from __future__ import annotations

import logging
import os
import re
import subprocess
import sys
import time

LOG = logging.getLogger("codex_desktop_mac")

# 菜单档位的实际顺序 (第 N 项 -> id)。Desktop 26.930 主力模型为六档, Max 位于极高与
# Ultra 之间; 档位少的模型 (如 gpt-6-luna 无 Ultra) 是同一顺序的前缀, 下标仍然对齐。
EFFORT_SLOTS = ("low", "medium", "high", "xhigh", "max", "ultra")
EFFORT_ORDER = EFFORT_SLOTS  # 与 Windows 后端同名导出, 供上层/测试引用
# 菜单不提供 minimal 时就近落到最低一档
EFFORT_ALIASES = {"minimal": "low"}
# 档位文案 -> id, 用于复核方向键真的停在目标档; 与 codex_tail.CODEX_EFFORT_LABEL_IDS 一致
EFFORT_LABEL_IDS = {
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
EFFORT_LABELS = tuple(EFFORT_LABEL_IDS)
# 空态 "选择强度", 或 "<模型名若干词> <档位文案>"; 模型名不限定格式
PICKER_NAME_RE = re.compile(
    r"^(?:选择强度|.+\s(?:" + "|".join(map(re.escape, EFFORT_LABELS)) + r"))$")
POSITION_RE = re.compile(r"(.+?)，第 (\d+) 项，共 (\d+) 项")
MENU_NAMES = ("Select effort", "选择强度")
STRENGTH_ITEM = "强度"
FAST_CHECKBOX_RE = re.compile(r"^启用(快速|标准)模式$")
FAST_ON_NAME = "启用标准模式"
PICKER_ROLES = ("AXPopUpButton", "AXButton", "AXMenuButton")
TOGGLE_ROLES = ("AXCheckBox", "AXMenuItem", "AXMenuButton", "AXButton", "AXRadioButton")
DICTATION_ROLES = ("AXButton", "AXMenuButton")
APP_NAMES = ("Codex", "ChatGPT")
BUNDLE_PREFIX = "com.openai."

KEY_LEFT = 123
KEY_RIGHT = 124
KEY_ESC = 53

# 等 Chromium 建好 AX 树的上限; 树已存在时首轮即返回
AX_TREE_READY_TIMEOUT_S = 4.0
AX_TREE_POLL_S = 0.25
MENU_OPEN_TIMEOUT_S = 2.0
WALK_LIMIT = 6000

_TRUST_PROMPTED = False
_LAST_ERROR = ""
ACCESSIBILITY_SETTINGS_URL = (
    "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")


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


def accessibility_target_path() -> str:
    """需要加入"辅助功能"名单的可执行文件: 当前解释器的真实路径 (穿透 venv 符号链接)。"""
    try:
        return os.path.realpath(sys.executable)
    except OSError:
        return sys.executable


def accessibility_trusted(prompt: bool = False) -> bool:
    """是否已获辅助功能授权; prompt=True 且未授权时弹系统提示, 每个进程只弹一次。"""
    global _TRUST_PROMPTED
    try:
        from ApplicationServices import AXIsProcessTrustedWithOptions
        from Foundation import NSDictionary
        show_prompt = bool(prompt) and not _TRUST_PROMPTED
        if show_prompt:
            _TRUST_PROMPTED = True
        opts = NSDictionary.dictionaryWithObject_forKey_(show_prompt, "AXTrustedCheckOptionPrompt")
        return bool(AXIsProcessTrustedWithOptions(opts))
    except Exception as exc:
        LOG.debug("AXIsProcessTrustedWithOptions 失败: %s", exc)
        return False


def access_hint() -> str:
    """给上位机日志的一句话原因; 已授权或非 macOS 返回空串。"""
    if sys.platform != "darwin" or not available():
        return ""
    if accessibility_trusted(prompt=False):
        return ""
    return ("macOS 未授予辅助功能权限, 无法操作 Codex Desktop: 请在 系统设置 → 隐私与安全性 → "
            f"辅助功能 里添加并勾选 {accessibility_target_path()} (可执行 codex_desktop_mac.py grant 打开设置并定位该文件), "
            "然后重启后台: pm2 restart CodexPetHost")


def last_error() -> str:
    """最近一次 apply_* / connect 失败的原因, 供上位机写日志; 成功后清空。"""
    return _LAST_ERROR


def _remember(picker: "DesktopPicker") -> None:
    global _LAST_ERROR
    _LAST_ERROR = picker.last_error


def open_accessibility_settings() -> None:
    """打开辅助功能设置页, 并在 Finder 中选中需要授权的解释器, 方便直接拖入列表。"""
    target = accessibility_target_path()
    subprocess.run(["open", ACCESSIBILITY_SETTINGS_URL], check=False)
    subprocess.run(["open", "-R", target], check=False)
    print("请把 Finder 里选中的文件拖进「辅助功能」列表并勾选:")
    print(f"  {target}")
    print("授权后重启后台: pm2 restart CodexPetHost")


class AXElement:
    """AXUIElementRef 的薄包装: 属性读写、动作、子树遍历。"""

    def __init__(self, ref) -> None:
        self.ref = ref

    def __eq__(self, other) -> bool:
        return isinstance(other, AXElement) and self.ref == other.ref

    def __hash__(self) -> int:
        return hash(self.ref)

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
        for key in ("AXTitle", "AXDescription", "AXValue", "AXHelp"):
            value = self.attr(key)
            if isinstance(value, str) and value.strip():
                return value.strip()
        return ""

    def texts(self) -> tuple[str, ...]:
        """所有可能承载文案的属性 (去重), 供按内容而非按角色匹配。"""
        out: list[str] = []
        for key in ("AXTitle", "AXDescription", "AXValue", "AXHelp"):
            value = self.attr(key)
            if isinstance(value, str) and value.strip() and value.strip() not in out:
                out.append(value.strip())
        return tuple(out)

    @property
    def parent(self) -> "AXElement | None":
        ref = self.attr("AXParent")
        return AXElement(ref) if ref is not None else None

    @property
    def children(self) -> list["AXElement"]:
        kids = self.attr("AXChildren") or []
        return [AXElement(k) for k in kids]

    def walk(self, max_depth: int = 40, limit: int = WALK_LIMIT):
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
        self.last_error = ""

    # ---- 应用与无障碍 ----
    def connect(self) -> bool:
        self.last_error = ""
        if not available():
            self.last_error = "缺少 pyobjc 依赖"
            return False
        if not accessibility_trusted(prompt=True):
            self.last_error = access_hint()
            LOG.warning("未获辅助功能授权, 需要放行: %s", accessibility_target_path())
            return False
        app = _running_app()
        if app is None:
            self.last_error = "Codex Desktop 未运行"
            LOG.info("未找到 Codex Desktop 进程")
            return False
        from ApplicationServices import AXUIElementCreateApplication
        self.app = app
        self.pid = int(app.processIdentifier())
        self.root = AXElement(AXUIElementCreateApplication(self.pid))
        if not self._wait_for_tree():
            self.last_error = ("Codex Desktop 窗口不可访问: 主窗口可能在其它桌面空间、已最小化"
                               "或 Chromium 未暴露无障碍树")
            LOG.info("%s", self.last_error)
            return False
        return True

    def _wait_for_tree(self) -> bool:
        """每次连接都重新要求 Chromium 建树 (属性会随窗口关闭失效), 等到出现
        AXWindow 且能走到 AXWebArea 才算就绪。"""
        assert self.root is not None
        self.root.set_attr("AXManualAccessibility", True)
        self.root.set_attr("AXEnhancedUserInterface", True)
        deadline = time.monotonic() + AX_TREE_READY_TIMEOUT_S
        while True:
            if self.windows() and self._first("AXWebArea") is not None:
                return True
            if time.monotonic() >= deadline:
                return False
            time.sleep(AX_TREE_POLL_S)

    def windows(self) -> list[AXElement]:
        if self.root is None:
            return []
        refs = self.root.attr("AXWindows") or []
        return [AXElement(ref) for ref in refs]

    def _search_roots(self) -> list[AXElement]:
        """只搜窗口, 跳过应用级的两个 AXMenuBar (菜单栏几百项, 且会误匹配 AXMenu)。"""
        wins = self.windows()
        if wins:
            return wins
        if self.root is None:
            return []
        return [c for c in self.root.children if c.role != "AXMenuBar"]

    def _iter(self):
        for root in self._search_roots():
            yield from root.walk()

    # ---- 控件定位 ----
    def _find_all(self, roles, name_re=None, name=None) -> list[AXElement]:
        role_set = (roles,) if isinstance(roles, str) else tuple(roles)
        out: list[AXElement] = []
        for el, _ in self._iter():
            if el.role not in role_set:
                continue
            texts = el.texts()
            if name is not None and name not in texts:
                continue
            if name_re is not None and not any(name_re.match(t) for t in texts):
                continue
            out.append(el)
        return out

    def _first(self, roles, name=None, name_re=None) -> AXElement | None:
        found = self._find_all(roles, name_re=name_re, name=name)
        return found[-1] if found else None

    def _picker_button(self) -> AXElement | None:
        return self._first(PICKER_ROLES, name_re=PICKER_NAME_RE)

    def _strength_item(self) -> AXElement | None:
        return self._first(("AXMenuItem", "AXMenuButton", "AXButton", "AXGroup"), name=STRENGTH_ITEM)

    def _menu(self) -> AXElement | None:
        """菜单打开的判据: 出现 "强度" 菜单项 (取其容器), 或名为 Select effort/选择强度 的容器。"""
        item = self._strength_item()
        if item is not None:
            return item.parent or item
        for name in MENU_NAMES:
            menu = self._first(("AXMenu", "AXGroup", "AXList"), name=name)
            if menu is not None:
                return menu
        return None

    def _read_position(self) -> tuple[str, int, int] | None:
        """返回 (档位文案含模型名, 第几项, 共几项), 例如 ("GPT-6 Astra 深度", 3, 5)。"""
        for el, _ in self._iter():
            for text in el.texts():
                m = POSITION_RE.search(text)
                if m:
                    return m.group(1), int(m.group(2)), int(m.group(3))
        return None

    @staticmethod
    def effort_from_label(label: str) -> str | None:
        """"GPT-6 Astra 深度" -> "high"; 取最后一个词查表。"""
        word = (label or "").strip().split()[-1] if (label or "").strip() else ""
        return EFFORT_LABEL_IDS.get(word)

    @staticmethod
    def effort_from_slot(index: int) -> str | None:
        if 1 <= index <= len(EFFORT_SLOTS):
            return EFFORT_SLOTS[index - 1]
        return None

    def _fast_checkbox(self) -> AXElement | None:
        return self._first(TOGGLE_ROLES, name_re=FAST_CHECKBOX_RE)

    @staticmethod
    def _fast_state(box: AXElement | None) -> bool | None:
        if box is None:
            return None
        value = box.attr("AXValue")
        if isinstance(value, (int, bool)) and not isinstance(value, str):
            return bool(value)
        return any(t == FAST_ON_NAME for t in box.texts())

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
            self.last_error = "未找到选择强度按钮 (AXPopUpButton)"
            LOG.info("%s", self.last_error)
            return False
        if not button.press():
            self.last_error = "选择强度按钮 AXPress 失败"
            return False
        deadline = time.monotonic() + MENU_OPEN_TIMEOUT_S
        while time.monotonic() < deadline:
            if self._menu():
                return True
            time.sleep(0.15)
        self.last_error = "点击后菜单未出现"
        return False

    def close_menu(self) -> None:
        """ESC 关菜单最多 3 次; 仍开着就再按一次选择器按钮把它收起。"""
        for _ in range(3):
            if not self._menu():
                return
            self._key(KEY_ESC)
            time.sleep(0.3)
        if self._menu():
            button = self._picker_button()
            if button is not None:
                button.press()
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
                effort = self.effort_from_label(label) or self.effort_from_slot(index)
            return {"effort": effort, "fast": self._fast_state(self._fast_checkbox()), "label": label}
        finally:
            self.close_menu()

    def set_effort(self, effort: str) -> bool:
        """把选择器调到目标档: 先按 EFFORT_SLOTS 算目标序号, 每步方向键后重读位置;
        到达后再用档位文案复核 (文案能识别且与目标不符则判失败)。"""
        effort = (effort or "").strip().lower()
        effort = EFFORT_ALIASES.get(effort, effort)
        if effort not in EFFORT_SLOTS:
            self.last_error = f"不支持的推理强度: {effort!r}"
            return False
        target = EFFORT_SLOTS.index(effort) + 1
        if not self.open_menu():
            return False
        try:
            item = self._strength_item()
            if item is None:
                self.last_error = "菜单里没有 '强度' 项"
                return False
            item.set_attr("AXFocused", True)
            time.sleep(0.2)
            for _ in range(len(EFFORT_SLOTS) + 2):
                pos = self._read_position()
                if not pos:
                    self.last_error = "读不到当前档位文案 (焦点可能离开了强度项)"
                    return False
                label, index, _total = pos
                if index == target:
                    seen = self.effort_from_label(label)
                    if seen is not None and seen != effort:
                        self.last_error = f"第 {index} 项文案 {label!r} 对应 {seen}, 与目标 {effort} 不符"
                        LOG.warning("%s", self.last_error)
                        return False
                    return True
                self._key(KEY_RIGHT if target > index else KEY_LEFT)
                time.sleep(0.3)
                after = self._read_position()
                if after is None or after[1] == index:
                    self.last_error = f"强度档位 {target} ({effort}) 不可达, 停在第 {index} 项"
                    LOG.info("%s", self.last_error)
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
                self.last_error = "菜单里没有倍速开关"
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
        if self._first(DICTATION_ROLES, name="停止听写") is not None:
            return True
        if self._first(DICTATION_ROLES, name="听写") is not None:
            return False
        return None

    def set_dictation(self, action: str) -> tuple[bool, bool | None]:
        state = self.dictation_state()
        if state is None:
            self.last_error = "没找到听写按钮"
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
        button = self._first(DICTATION_ROLES, name=names[action])
        if button is None or not button.press():
            self.last_error = f"按钮 {names[action]!r} 不存在或 AXPress 失败"
            return False, state
        if action == "start":
            for _ in range(12):
                time.sleep(0.25)
                if self.dictation_state() is True:
                    return True, True
            return False, self.dictation_state()
        # 转录期间按钮行仍显示"停止听写", 以其消失为结束, 最长等 8 秒
        for _ in range(32):
            time.sleep(0.25)
            if self.dictation_state() is not True:
                return True, False
        return True, True

    # ---- 诊断 ----
    def dump(self, max_items: int = 400) -> list[str]:
        lines = []
        for el, depth in self._iter():
            nm = el.name
            role = el.role
            if role in ("AXButton", "AXPopUpButton", "AXMenuButton", "AXMenu", "AXMenuItem",
                        "AXCheckBox", "AXRadioButton", "AXStaticText", "AXTextArea") and nm:
                lines.append(f"{'  ' * min(depth, 20)}{role} {nm[:60]!r}")
                if len(lines) >= max_items:
                    break
        return lines

    def dump_menu(self) -> list[str]:
        """打开选择器菜单, 输出新增节点 (含角色/名字/AXValue), 然后关掉。"""
        before = {(el.role, *el.texts()) for el, _ in self._iter()}
        if not self.open_menu():
            return [f"打开菜单失败: {self.last_error}"]
        try:
            lines = []
            for el, depth in self._iter():
                key = (el.role, *el.texts())
                if key in before:
                    continue
                lines.append(f"{'  ' * min(depth, 20)}{el.role} {el.texts()!r} value={el.attr('AXValue')!r}")
            return lines
        finally:
            self.close_menu()


def apply_effort(effort: str) -> bool:
    picker = DesktopPicker()
    ok = picker.connect() and picker.set_effort(effort)
    _remember(picker)
    return ok


def apply_fast(on: bool) -> bool:
    picker = DesktopPicker()
    ok = picker.connect() and picker.set_fast(on)
    _remember(picker)
    return ok


def apply_dictation(action: str) -> tuple[bool, bool | None]:
    picker = DesktopPicker()
    if not picker.connect():
        _remember(picker)
        return False, None
    result = picker.set_dictation(action)
    _remember(picker)
    return result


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
    report["python"] = accessibility_target_path()
    report["process"] = desktop_process_running()
    picker = DesktopPicker()
    report["window"] = picker.connect()
    if not report["window"]:
        report["error"] = picker.last_error
        return report
    report["elements"] = sum(1 for _ in picker._iter())
    button = picker._picker_button()
    report["picker_button"] = button.name if button else None
    report["dictation"] = picker.dictation_state()
    try:
        report["state"] = picker.read_state()
    except Exception as exc:
        report["state_error"] = f"{type(exc).__name__}: {str(exc)[:80]}"
    if picker.last_error:
        report["error"] = picker.last_error
    return report


def _main(argv: list[str]) -> int:
    import json
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    if not argv or argv[0] == "read":
        print(json.dumps(diagnose(), ensure_ascii=False, indent=1))
        return 0
    if argv[0] == "trust":
        trusted = accessibility_trusted(prompt=False)
        print(f"辅助功能授权: {'已允许' if trusted else '未允许'}")
        print(f"需放行的解释器: {accessibility_target_path()}")
        return 0 if trusted else 1
    if argv[0] == "grant":
        open_accessibility_settings()
        return 0
    if argv[0] in ("dump", "menu"):
        picker = DesktopPicker()
        if not picker.connect():
            print(f"连接失败: {picker.last_error}")
            return 1
        print("\n".join(picker.dump() if argv[0] == "dump" else picker.dump_menu()))
        return 0
    if argv[0] == "effort" and len(argv) > 1:
        print("ok" if apply_effort(argv[1]) else "fail")
        return 0
    if argv[0] == "fast" and len(argv) > 1:
        print("ok" if apply_fast(argv[1].lower() in ("1", "on", "true")) else "fail")
        return 0
    if argv[0] == "dictation" and len(argv) > 1:
        print(apply_dictation(argv[1]))
        return 0
    print("用法: codex_desktop_mac.py read | trust | grant | dump | menu | "
          "effort <level> | fast on|off | dictation start|send|cancel|toggle")
    return 2


if __name__ == "__main__":
    sys.exit(_main(sys.argv[1:]))
