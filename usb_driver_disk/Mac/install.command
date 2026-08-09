#!/usr/bin/env bash
set -euo pipefail

SOURCE_DIR="$(cd "$(dirname "$0")" && pwd)"
INSTALL_DIR="$HOME/.codex_pet_host/macos"
VENV_DIR="$HOME/.codex_pet_host/venv"
VENV_PYTHON="$VENV_DIR/bin/python"

if command -v python3 >/dev/null 2>&1; then
    BASE_PYTHON="python3"
else
    echo "未找到 Python 3，请先安装 Python 3.10 或更新版本。"
    read -r -p "按回车键退出..."
    exit 1
fi

echo "正在复制 Codex Pet macOS 上位机..."
mkdir -p "$INSTALL_DIR"
cp "$SOURCE_DIR/codex_host_ui.py" "$INSTALL_DIR/codex_host_ui.py"
cp "$SOURCE_DIR/codex_tail.py" "$INSTALL_DIR/codex_tail.py"
cp "$SOURCE_DIR/requirements-host.txt" "$INSTALL_DIR/requirements-host.txt"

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
