#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENV="$ROOT/.host_venv"
VENV_PYTHON="$VENV/bin/python"
REQUIREMENTS="$ROOT/tools/requirements-host.txt"
UI_SCRIPT="$ROOT/tools/codex_host_ui.py"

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
    echo "未找到带 tkinter 的 Python 3。请安装 Python 3.10+ 与 Tcl/Tk"
    echo "(Homebrew: brew install python-tk)，或用 PYTHON=/path/to/python 指定。"
    exit 1
fi
echo "使用 Python: $BASE_PYTHON"

echo "🔧 准备 Codex 宠物屏上位机环境..."
if [[ -x "$VENV_PYTHON" ]] && ! python_has_tkinter "$VENV_PYTHON"; then
    echo "🧹 现有虚拟环境缺少 tkinter，正在重建: $VENV"
    rm -rf "$VENV"
fi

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
