#!/usr/bin/env bash
# 把 tools/codex_host_ui.py 打包成 dist/CodexPetHost (PyInstaller --onefile --windowed)
# 用法:
#   ./tools/build_exe.sh             # 默认增量
#   ./tools/build_exe.sh --clean     # 先清 build/dist 缓存
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENV="$ROOT/.host_venv"
VENV_PYTHON="$VENV/bin/python"
BUILD_REQ="$ROOT/tools/requirements-build.txt"
ENTRY="$ROOT/tools/codex_host_ui.py"
PACKAGE_DIR="$ROOT/assets/codex_pets/packages"
DIST_DIR="$ROOT/dist"
BUILD_DIR="$ROOT/.cache/pyinstaller"

python_has_tkinter() {
    "$1" - <<'PY' >/dev/null 2>&1
import tkinter
PY
}

select_base_python() {
    if [[ -n "${PYTHON:-}" ]]; then
        if python_has_tkinter "$PYTHON"; then
            echo "$PYTHON"
            return 0
        fi
        echo "指定的 PYTHON 缺少 tkinter，无法打包图形上位机: $PYTHON" >&2
        return 1
    fi

    # macOS 优先使用系统 Python，避免 Homebrew Python 缺少 tkinter 导致成品无法启动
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
    echo "未找到带 tkinter 的 Python 3。请安装 Python 3 和 Tcl/Tk，或用 PYTHON=/path/to/python 指定。" >&2
    return 1
}

BASE_PYTHON="$(select_base_python)"
echo "使用 Python: $BASE_PYTHON"

if [[ -x "$VENV_PYTHON" ]] && ! python_has_tkinter "$VENV_PYTHON"; then
    echo "现有虚拟环境缺少 tkinter，正在重建: $VENV"
    rm -rf "$VENV"
fi

if [[ ! -x "$VENV_PYTHON" ]]; then
    echo "创建虚拟环境: $VENV"
    "$BASE_PYTHON" -m venv "$VENV"
fi

echo "安装构建依赖 (pyinstaller + host requirements)..."
"$VENV_PYTHON" -m pip install --disable-pip-version-check --timeout 60 -r "$BUILD_REQ"

if [[ "${1:-}" == "--clean" ]]; then
    echo "清理 dist/ .cache/pyinstaller/"
    rm -rf "$DIST_DIR" "$BUILD_DIR" "$ROOT/CodexPetHost.spec"
fi

echo "运行 PyInstaller..."
if [[ ! -f "$PACKAGE_DIR/codex.cpet" ]]; then
    echo "缺少宠物素材包，请先运行 tools/build_pet_assets.py --format package" >&2
    exit 1
fi
"$VENV_PYTHON" -m PyInstaller \
    --noconfirm --clean --onefile --windowed \
    --name "CodexPetHost" \
    --distpath "$DIST_DIR" \
    --workpath "$BUILD_DIR" \
    --specpath "$ROOT" \
    --collect-submodules "serial.tools" \
    --hidden-import "tomllib" \
    --add-data "$PACKAGE_DIR:assets/codex_pets/packages" \
    "$ENTRY"

# macOS 上 PyInstaller --windowed 会同时生成 .app bundle, 这里也提示一下
OUT="$DIST_DIR/CodexPetHost"
APP="$DIST_DIR/CodexPetHost.app"
[[ -f "$OUT" ]] && echo "Build complete: $OUT ($(du -h "$OUT" | cut -f1))"
[[ -d "$APP" ]] && echo "macOS bundle:   $APP"
echo
echo "Test commands:"
echo "  $OUT --self-test"
echo "  $OUT --install-pm2"
echo "  $OUT --installer"
