#!/usr/bin/env bash
set -euo pipefail

SOURCE_DIR="$(cd "$(dirname "$0")" && pwd)"
INSTALL_DIR="$HOME/.codex_pet_host/macos"
VENV_DIR="$HOME/.codex_pet_host/venv"
VENV_PYTHON="$VENV_DIR/bin/python"

python_has_tkinter() {
    "$1" - <<'PYCHK' >/dev/null 2>&1
import tkinter
PYCHK
}

select_base_python() {
    # 图形上位机依赖 tkinter。Homebrew 的 python3 默认不带 tcl-tk，
    # macOS 上优先用系统 Python，避免装完才在启动时报 ModuleNotFoundError。
    if [[ -n "${PYTHON:-}" ]]; then
        if python_has_tkinter "$PYTHON"; then
            echo "$PYTHON"
            return 0
        fi
        echo "指定的 PYTHON 缺少 tkinter: $PYTHON" >&2
        return 1
    fi

    local candidates=()
    if [[ "$(uname -s)" == "Darwin" ]]; then
        candidates=(/usr/bin/python3 python3 python3.14 python3.13 python3.12 python3.11 python3.10)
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
    echo "未找到带 tkinter 的 Python 3。"
    echo "请安装 Python 3.10 或更新版本（含 Tcl/Tk）后重试；"
    echo "用 Homebrew 装的 Python 需要额外执行: brew install python-tk"
    read -r -p "按回车键退出..."
    exit 1
fi
echo "使用 Python: $BASE_PYTHON"

echo "正在复制 Codex Pet macOS 上位机..."
mkdir -p "$INSTALL_DIR"
cp "$SOURCE_DIR/codex_host_ui.py" "$INSTALL_DIR/codex_host_ui.py"
cp "$SOURCE_DIR/codex_control.py" "$INSTALL_DIR/codex_control.py"
cp "$SOURCE_DIR/codex_tail.py" "$INSTALL_DIR/codex_tail.py"
cp "$SOURCE_DIR/codex_desktop_mac.py" "$INSTALL_DIR/codex_desktop_mac.py"
cp "$SOURCE_DIR/requirements-host.txt" "$INSTALL_DIR/requirements-host.txt"

if [[ -x "$VENV_PYTHON" ]] && ! python_has_tkinter "$VENV_PYTHON"; then
    echo "现有 Python 环境缺少 tkinter，正在重建..."
    rm -rf "$VENV_DIR"
fi

if [[ ! -x "$VENV_PYTHON" ]]; then
    echo "正在创建独立 Python 环境..."
    "$BASE_PYTHON" -m venv "$VENV_DIR"
fi

echo "正在安装 pyserial..."
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 30 \
    -r "$INSTALL_DIR/requirements-host.txt"
"$VENV_PYTHON" -c "import tkinter, serial; print('macOS 上位机依赖检查通过')"

echo "正在打开 Codex Pet 一键部署窗口..."
exec "$VENV_PYTHON" "$INSTALL_DIR/codex_host_ui.py" --installer
