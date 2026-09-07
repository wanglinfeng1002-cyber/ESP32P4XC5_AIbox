#!/usr/bin/env bash
set -euo pipefail

SOURCE_DIR="$(cd "$(dirname "$0")" && pwd)"
INSTALL_DIR="$HOME/.codex_pet_host/macos"
VENV_DIR="$HOME/.codex_pet_host/venv"
VENV_PYTHON="$VENV_DIR/bin/python"

mkdir -p "$HOME/.codex_pet_host/logs"
INSTALL_LOG="$HOME/.codex_pet_host/logs/install.log"
exec > >(tee -a "$INSTALL_LOG") 2>&1
installation_failed() {
    local install_status=$?
    echo "安装失败（退出码 ${install_status}），详细日志: $INSTALL_LOG"
    if [[ -t 0 ]]; then
        read -r -p "按回车键退出..." || true
    fi
    exit "$install_status"
}
trap installation_failed ERR

python_has_tkinter() {
    "$1" - <<'PYCHK' >/dev/null 2>&1
import sys
if sys.version_info < (3, 10):
    raise SystemExit(1)
import tkinter
if tkinter.TkVersion < 8.6:
    raise SystemExit(1)
# 仅导入模块无法证明 Tk 能在当前 macOS 上创建窗口。
root = tkinter.Tk()
root.withdraw()
root.update_idletasks()
root.destroy()
PYCHK
}

select_base_python() {
    # 同时检查版本和图形运行时，避免误选 Xcode 附带的 Python 3.9 / Tk 8.5。
    if [[ -n "${PYTHON:-}" ]]; then
        if python_has_tkinter "$PYTHON"; then
            echo "$PYTHON"
            return 0
        fi
        echo "指定的 PYTHON 不满足 Python 3.10+、Tk 8.6+ 或无法创建窗口: $PYTHON" >&2
        return 1
    fi

    local candidates=()
    if [[ "$(uname -s)" == "Darwin" ]]; then
        candidates=(python3 python3.14 python3.13 python3.12 python3.11 python3.10)
        local version
        for version in 3.14 3.13 3.12 3.11 3.10; do
            candidates+=(
                "/Library/Frameworks/Python.framework/Versions/$version/bin/python3"
                "/opt/homebrew/opt/python@$version/bin/python$version"
                "/usr/local/opt/python@$version/bin/python$version"
            )
        done
        candidates+=(/usr/bin/python3)
    else
        candidates=(python3 python3.14 python3.13 python3.12 python3.11 python3.10)
    fi

    local candidate resolved
    for candidate in "${candidates[@]}"; do
        if resolved="$(command -v "$candidate" 2>/dev/null)" && python_has_tkinter "$resolved"; then
            echo "$resolved"
            return 0
        fi
    done
    return 1
}

if ! BASE_PYTHON="$(select_base_python)"; then
    echo "未找到可运行图形界面的 Python 3.10+ / Tk 8.6+。"
    echo "Homebrew 的 Python 3.14 请执行 brew install python-tk@3.14；其他版本需安装对应的 python-tk@版本。"
    echo "也可以安装 python.org 的 macOS Python，或用 PYTHON=/path/to/python 指定。"
    false
fi
echo "使用 Python: $BASE_PYTHON"

echo "正在复制 Codex Pet macOS 上位机..."
mkdir -p "$INSTALL_DIR"
# 先清掉旧版本残留 (例如早期的 codex_control.py 和字节码缓存), 避免新旧模块混用
rm -rf "$INSTALL_DIR"/__pycache__
for stale in "$INSTALL_DIR"/*.py; do
    [[ -e "$stale" ]] || continue
    if [[ ! -e "$SOURCE_DIR/$(basename "$stale")" ]]; then
        echo "删除过期模块: $(basename "$stale")"
        rm -f "$stale"
    fi
done
cp "$SOURCE_DIR/codex_host_ui.py" "$INSTALL_DIR/codex_host_ui.py"
cp "$SOURCE_DIR/codex_control.py" "$INSTALL_DIR/codex_control.py"
cp "$SOURCE_DIR/codex_tail.py" "$INSTALL_DIR/codex_tail.py"
cp "$SOURCE_DIR/codex_desktop_mac.py" "$INSTALL_DIR/codex_desktop_mac.py"
cp "$SOURCE_DIR/requirements-host.txt" "$INSTALL_DIR/requirements-host.txt"

if [[ -e "$VENV_DIR" ]] && { [[ ! -x "$VENV_PYTHON" ]] || ! python_has_tkinter "$VENV_PYTHON"; }; then
    BACKUP_VENV="${VENV_DIR}.backup.$(date +%Y%m%d-%H%M%S).$$"
    echo "现有虚拟环境不兼容，保留备份: $BACKUP_VENV"
    mv "$VENV_DIR" "$BACKUP_VENV"
fi

if [[ ! -x "$VENV_PYTHON" ]]; then
    echo "正在创建独立 Python 环境..."
    "$BASE_PYTHON" -m venv "$VENV_DIR"
fi

echo "正在安装串口和 macOS 自动化依赖..."
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 30 --upgrade pip
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 30 \
    -r "$INSTALL_DIR/requirements-host.txt"
"$VENV_PYTHON" -c "import tkinter, serial; print('macOS 上位机依赖检查通过')"
"$VENV_PYTHON" -c "import Cocoa, ApplicationServices, Quartz; print('macOS 自动化依赖检查通过')"

# 屏幕上切换强度/倍速/听写要靠辅助功能 (AX) 操作 Codex Desktop; 权限按解释器真实路径记账
if ! "$VENV_PYTHON" "$INSTALL_DIR/codex_desktop_mac.py" trust; then
    echo "提示: 尚未授予辅助功能权限, 屏幕上的强度/倍速/听写按钮暂时不可用。"
    echo "      执行 \"$VENV_PYTHON\" \"$INSTALL_DIR/codex_desktop_mac.py\" grant 打开设置并定位需要放行的文件,"
    echo "      拖入「辅助功能」列表并勾选后运行 pm2 restart CodexPetHost 生效。"
fi

if [[ "${1:-}" == "--check" ]]; then
    echo "安装检查完成。"
    exit 0
fi

echo "正在打开 Codex Pet 一键部署窗口..."
"$VENV_PYTHON" "$INSTALL_DIR/codex_host_ui.py" --installer
