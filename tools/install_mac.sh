#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENV="$ROOT/.host_venv"
VENV_PYTHON="$VENV/bin/python"
REQUIREMENTS="$ROOT/tools/requirements-host.txt"
UI_SCRIPT="$ROOT/tools/codex_host_ui.py"

if [[ -n "${PYTHON:-}" ]]; then
    BASE_PYTHON="$PYTHON"
elif command -v python3 >/dev/null 2>&1; then
    BASE_PYTHON="python3"
else
    echo "未找到 Python 3。请先安装 Python 3.10 或更新版本。"
    exit 1
fi

echo "🔧 准备 Codex 宠物屏上位机环境..."
if [[ ! -x "$VENV_PYTHON" ]]; then
    echo "🧱 创建虚拟环境: $VENV"
    "$BASE_PYTHON" -m venv "$VENV"
fi

echo "🧱 安装依赖..."
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 30 -r "$REQUIREMENTS"
"$VENV_PYTHON" -c "import tkinter, serial; print('✅ Python UI 依赖正常')"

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
