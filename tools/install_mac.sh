#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENV="$ROOT/.host_venv"
VENV_PYTHON="$VENV/bin/python"
REQUIREMENTS="$ROOT/tools/requirements-host.txt"
UI_SCRIPT="$ROOT/tools/codex_host_ui.py"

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
    exit 1
fi
echo "使用 Python: $BASE_PYTHON"

echo "🔧 准备 Codex 宠物屏上位机环境..."
if [[ -e "$VENV" ]] && { [[ ! -x "$VENV_PYTHON" ]] || ! python_has_tkinter "$VENV_PYTHON"; }; then
    BACKUP_VENV="${VENV}.backup.$(date +%Y%m%d-%H%M%S).$$"
    echo "现有虚拟环境不兼容，保留备份: $BACKUP_VENV"
    mv "$VENV" "$BACKUP_VENV"
fi

if [[ ! -x "$VENV_PYTHON" ]]; then
    echo "🧱 创建虚拟环境: $VENV"
    "$BASE_PYTHON" -m venv "$VENV"
fi

echo "🧱 安装依赖..."
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 30 --upgrade pip
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 30 -r "$REQUIREMENTS"
"$VENV_PYTHON" -c "import tkinter, serial; print('✅ Python UI 依赖正常')"
if [[ "$(uname -s)" == "Darwin" ]]; then
    "$VENV_PYTHON" -c "import Cocoa, ApplicationServices, Quartz; print('✅ macOS 自动化依赖正常')"
fi

echo "✅ 上位机环境已就绪"
if [[ "${1:-}" == "--run" ]]; then
    echo "🚀 部署上位机到 PM2..."
    exec "$VENV_PYTHON" "$UI_SCRIPT" --install-pm2
elif [[ "${1:-}" == "--installer" ]]; then
    echo "🚀 启动一键安装部署窗口..."
    exec "$VENV_PYTHON" "$UI_SCRIPT" --installer
elif [[ "${1:-}" == "--debug" ]]; then
    echo "🚀 启动图形上位机..."
    exec "$VENV_PYTHON" "$UI_SCRIPT" --auto-start
fi
