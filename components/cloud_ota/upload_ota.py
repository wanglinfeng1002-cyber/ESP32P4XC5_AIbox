#!/usr/bin/env python3
# 🐍 让 PEP 604 联合类型（dict | None 等）在 Python 3.7~3.9 也能解析
from __future__ import annotations

import argparse
import getpass
import json
import mimetypes
import os
import re
import shlex
import subprocess
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
import uuid
from pathlib import Path


# 🔧 Windows 控制台默认 GBK，日志里的 emoji 会触发 UnicodeEncodeError
#    在 Python 3.7+ 将 stdout/stderr 切到 UTF-8，不可编码的字符 fallback 成替代符
if os.name == "nt":
    for _stream in (sys.stdout, sys.stderr):
        try:
            _stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, OSError):
            pass


# 📁 当前脚本位于 components/cloud_ota/upload_ota.py → parents[2] 即工程根目录
REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BUILD_DIR = REPO_ROOT / "build"
DEFAULT_PROJECT_DESC = DEFAULT_BUILD_DIR / "project_description.json"
DEFAULT_BIN_PATH = DEFAULT_BUILD_DIR / "aoa_broadcast.bin"
DEFAULT_CMAKELISTS = REPO_ROOT / "CMakeLists.txt"
PROJECT_VER_PATTERN = re.compile(r'set\(PROJECT_VER\s+"([^"]+)"\)')

# 🔑 本地凭据文件（已加入 .gitignore，不会被提交）
OTA_ENV_FILE = Path(__file__).resolve().parent / ".ota_env"


def load_env_file() -> None:
    """🔑 从 .ota_env 读取 KEY=VALUE 到 os.environ（已存在的键不覆盖）

    支持格式：
        OTA_PASSWORD=xxx
        OTA_USERNAME=sila
        OTA_SERVER=http://8.160.177.229
        # 以 # 开头的行为注释，空行忽略
    """
    if not OTA_ENV_FILE.exists():
        return
    try:
        for line in OTA_ENV_FILE.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, _, value = line.partition("=")
            key = key.strip()
            value = value.strip().strip("'\"")
            # 🔒 已存在的环境变量优先级更高，避免覆盖 CI/终端显式设置
            if key and key not in os.environ:
                os.environ[key] = value
    except OSError as exc:
        print(f"⚠️ 读取 {OTA_ENV_FILE} 失败: {exc}", file=sys.stderr)


def api_request(
    url: str,
    method: str = "GET",
    headers: dict | None = None,
    data: bytes | None = None,
) -> dict | list:
    request = urllib.request.Request(url, data=data, method=method)
    for key, value in (headers or {}).items():
        request.add_header(key, value)

    with urllib.request.urlopen(request, timeout=120) as response:
        body = response.read()
        if not body:
            return {}
        return json.loads(body.decode("utf-8"))


def json_request(url: str, method: str, payload: dict, token: str | None = None) -> dict | list:
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    return api_request(
        url,
        method=method,
        headers=headers,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
    )


def encode_multipart(fields: dict[str, str], file_field: str, file_path: Path) -> tuple[bytes, str]:
    boundary = f"----CodexBoundary{uuid.uuid4().hex}"
    line_break = b"\r\n"
    chunks: list[bytes] = []

    for name, value in fields.items():
        chunks.extend(
            [
                f"--{boundary}".encode("utf-8"),
                f'Content-Disposition: form-data; name="{name}"'.encode("utf-8"),
                b"",
                str(value).encode("utf-8"),
            ]
        )

    mime_type = mimetypes.guess_type(file_path.name)[0] or "application/octet-stream"
    chunks.extend(
        [
            f"--{boundary}".encode("utf-8"),
            (
                f'Content-Disposition: form-data; name="{file_field}"; '
                f'filename="{file_path.name}"'
            ).encode("utf-8"),
            f"Content-Type: {mime_type}".encode("utf-8"),
            b"",
            file_path.read_bytes(),
        ]
    )
    chunks.append(f"--{boundary}--".encode("utf-8"))
    chunks.append(b"")
    return line_break.join(chunks), f"multipart/form-data; boundary={boundary}"


def read_project_version(cmakelists_path: Path) -> str:
    text = cmakelists_path.read_text(encoding="utf-8")
    match = PROJECT_VER_PATTERN.search(text)
    if not match:
        raise RuntimeError(f"未在 {cmakelists_path} 中找到 PROJECT_VER")
    return match.group(1)


def bump_patch_version(version: str) -> str:
    parts = version.split(".")
    if len(parts) < 3 or not all(part.isdigit() for part in parts):
        raise RuntimeError(f"当前版本号不是 x.y.z 格式，无法自动递增: {version}")
    numbers = [int(part) for part in parts]
    numbers[-1] += 1
    return ".".join(str(number) for number in numbers)


def write_project_version(cmakelists_path: Path, version: str) -> None:
    text = cmakelists_path.read_text(encoding="utf-8")
    new_text, count = PROJECT_VER_PATTERN.subn(f'set(PROJECT_VER "{version}")', text, count=1)
    if count != 1:
        raise RuntimeError(f"更新 PROJECT_VER 失败: {cmakelists_path}")
    cmakelists_path.write_text(new_text, encoding="utf-8")


def load_project_description(path: Path) -> dict:
    if not path.exists():
        return {}
    return json.loads(path.read_text(encoding="utf-8"))


def _resolve_idf_paths() -> tuple[str, str]:
    """🔧 从 .vscode/settings.json 与 C:/Espressif/esp_idf.json 推导 IDF 根与 python env 路径

    返回 (idf_root, idf_python_env_path)。两者都用正斜杠，调用方按需转换。
    """
    idf_root = ""
    python_env = ""

    # 1️⃣ 优先读工程的 .vscode/settings.json
    vscode_settings = REPO_ROOT / ".vscode" / "settings.json"
    if vscode_settings.exists():
        try:
            data = json.loads(vscode_settings.read_text(encoding="utf-8"))
            idf_root = str(data.get("idf.currentSetup", "") or "").rstrip("/\\")
        except (json.JSONDecodeError, OSError):
            pass

    # 2️⃣ 从 C:/Espressif/esp_idf.json 读 python 虚拟环境（版本号不要猜）
    esp_idf_json = Path("C:/Espressif/esp_idf.json")
    if esp_idf_json.exists():
        try:
            info = json.loads(esp_idf_json.read_text(encoding="utf-8"))
            installed = info.get("idfInstalled") or {}
            selected_id = info.get("idfSelectedId")
            entry = (
                installed.get(selected_id)
                if selected_id and isinstance(installed, dict)
                else None
            )
            if entry is None and isinstance(installed, dict) and installed:
                entry = next(iter(installed.values()))
            if isinstance(entry, dict):
                python_exe = entry.get("python", "")
                if python_exe:
                    # .../python_env/idf5.5_py3.11_env/Scripts/python.exe → .../idf5.5_py3.11_env
                    python_env = str(Path(python_exe).parent.parent).replace("\\", "/")
                if not idf_root:
                    idf_root = str(entry.get("path", "") or "").rstrip("/\\")
        except (json.JSONDecodeError, OSError):
            pass

    if not idf_root:
        raise RuntimeError(
            "未能推导 ESP-IDF 根路径，请检查 .vscode/settings.json 的 idf.currentSetup "
            "或 C:/Espressif/esp_idf.json"
        )
    if os.name == "nt" and not python_env:
        raise RuntimeError(
            "未能推导 IDF_PYTHON_ENV_PATH，请检查 C:/Espressif/esp_idf.json 的 idfInstalled.*.python"
        )

    return idf_root, python_env


def run_build() -> None:
    """🏗️ 通过生成临时 bat 加载 ESP-IDF 环境后执行 idf.py build

    该实现遵循 CLAUDE.md 3.2：Git Bash / PowerShell 下直接调 export.bat 会被 MSYSTEM 干扰，
    统一生成临时批处理并用 cmd.exe /c 调用，完成后立即删除。
    """
    idf_root, python_env = _resolve_idf_paths()

    if os.name != "nt":
        # 🐧 类 Unix：自动 source export.sh 后再调 idf.py，避免依赖调用方提前 source
        export_sh = shlex.quote(f"{idf_root}/export.sh")
        cmd = f". {export_sh} >/dev/null && idf.py build"
        subprocess.run(["bash", "-c", cmd], cwd=str(REPO_ROOT), check=True)
        return

    idf_root_win = idf_root.replace("/", "\\")
    bat_fd, bat_path = tempfile.mkstemp(suffix=".bat")
    try:
        with os.fdopen(bat_fd, "w", encoding="utf-8", newline="\r\n") as bat:
            bat.write("@echo off\r\n")
            bat.write("set MSYSTEM=\r\n")
            bat.write(f"set IDF_PYTHON_ENV_PATH={python_env}\r\n")
            bat.write(f'call "{idf_root_win}\\export.bat" >nul\r\n')
            bat.write("if errorlevel 1 exit /b %errorlevel%\r\n")
            bat.write("idf.py build\r\n")
            bat.write("exit /b %errorlevel%\r\n")

        subprocess.run(["cmd.exe", "/c", bat_path], cwd=str(REPO_ROOT), check=True)
    finally:
        try:
            os.unlink(bat_path)
        except OSError:
            pass


def login(base_url: str, username: str, password: str) -> str:
    response = json_request(
        urllib.parse.urljoin(base_url, "/api/auth/login"),
        method="POST",
        payload={"username": username, "password": password},
    )
    token = response.get("access_token")
    if not token:
        raise RuntimeError("登录失败：未拿到 access_token")
    return token


def get_products(base_url: str, token: str) -> list[dict]:
    response = api_request(
        urllib.parse.urljoin(base_url, "/api/admin/products"),
        headers={"Authorization": f"Bearer {token}"},
    )
    return response if isinstance(response, list) else []


def ensure_product(
    base_url: str,
    token: str,
    board_type: str,
    board_name: str,
    description: str,
) -> dict:
    """📦 确保服务器存在匹配 board_type 的产品，缺则自动创建"""
    for product in get_products(base_url, token):
        if product.get("board_type") == board_type:
            print(f"🔗 复用已有产品 #{product.get('id')} board_type={board_type}")
            return product

    # ➕ 未找到 → 自动创建
    response = json_request(
        urllib.parse.urljoin(base_url, "/api/admin/products"),
        method="POST",
        token=token,
        payload={
            "board_type": board_type,
            "board_name": board_name,
            "description": description,
        },
    )
    if not isinstance(response, dict) or "id" not in response:
        raise RuntimeError("创建产品失败")
    print(
        f"➕ 已自动创建产品 #{response.get('id')} "
        f"board_type={board_type} board_name={board_name}"
    )
    return response


def upload_firmware(
    base_url: str,
    token: str,
    product_id: int,
    version: str,
    file_path: Path,
    release_notes: str,
    is_active: bool,
    force_update: bool,
) -> dict:
    fields = {
        "product_id": str(product_id),
        "version": version,
        "release_notes": release_notes,
        "is_active": "true" if is_active else "false",
        "force_update": "true" if force_update else "false",
    }
    body, content_type = encode_multipart(fields, "file", file_path)
    return api_request(
        urllib.parse.urljoin(base_url, "/api/admin/firmwares/upload"),
        method="POST",
        headers={
            "Authorization": f"Bearer {token}",
            "Content-Type": content_type,
            "Content-Length": str(len(body)),
        },
        data=body,
    )


DEFAULT_SERVER = "http://8.160.177.229"
DEFAULT_USERNAME = "sila"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="自动递增版本、构建并上传固件到 OTA 服务器")
    parser.add_argument(
        "--server",
        default=os.environ.get("OTA_SERVER", DEFAULT_SERVER),
        help=f"OTA 服务器地址，默认 {DEFAULT_SERVER}（也可用 OTA_SERVER 环境变量覆盖）",
    )
    parser.add_argument(
        "--username",
        default=os.environ.get("OTA_USERNAME", DEFAULT_USERNAME),
        help=f"OTA 后台用户名，默认 {DEFAULT_USERNAME}（也可用 OTA_USERNAME 环境变量覆盖）",
    )
    parser.add_argument(
        "--password",
        default=None,
        help="OTA 后台密码；若未指定，将优先读取 OTA_PASSWORD 环境变量，否则交互输入",
    )
    parser.add_argument("--board-type", default="PDTECH-Adio1-003", help="产品 board_type（需与固件 main/CMakeLists.txt 中 BOARD_TYPE 一致）")
    parser.add_argument("--board-name", default="PDTECH-Adio1-003", help="产品显示名称")
    parser.add_argument("--description", default="ESP32-P4 OTA 发布通道", help="产品描述")
    parser.add_argument("--file", default=str(DEFAULT_BIN_PATH), help="待上传固件路径")
    parser.add_argument("--version", default="", help="手动指定版本号；指定后不再自动递增")
    parser.add_argument("--release-notes", default="自动上传发布", help="发布说明")
    parser.add_argument("--no-activate", action="store_true", help="上传后不设为当前激活版本")
    parser.add_argument("--force-update", action="store_true", help="将该版本标记为强制更新")
    parser.add_argument(
        "--skip-build",
        action="store_true",
        help="跳过版本递增与编译，按当前 PROJECT_VER 直接上传 build/ 下的现有 bin",
    )
    parser.add_argument(
        "--cmakelists",
        default=str(DEFAULT_CMAKELISTS),
        help="PROJECT_VER 所在的 CMakeLists.txt 路径",
    )
    return parser.parse_args()


def resolve_password(cli_password: str | None, username: str) -> str:
    """🔑 密码来源优先级：命令行参数 > .ota_env/OTA_PASSWORD 环境变量 > 交互输入"""
    if cli_password:
        return cli_password
    env_password = os.environ.get("OTA_PASSWORD")
    if env_password:
        return env_password
    # 💡 首次使用提示：创建 .ota_env 即可实现免密运行
    if not OTA_ENV_FILE.exists():
        print(
            f"💡 提示：在 {OTA_ENV_FILE} 写入 OTA_PASSWORD=<密码> 可实现免密运行",
            file=sys.stderr,
        )
    try:
        return getpass.getpass(f"请输入 OTA 后台密码（用户 {username}）: ")
    except (EOFError, KeyboardInterrupt):
        print("\n已取消输入", file=sys.stderr)
        sys.exit(130)


def main() -> int:
    # 🔑 最先载入 .ota_env，让 argparse 默认值能拿到文件里的 OTA_SERVER / OTA_USERNAME
    load_env_file()
    args = parse_args()
    cmakelists_path = Path(args.cmakelists).resolve()

    # 🔑 在任何网络操作前先拿到密码
    args.password = resolve_password(args.password, args.username)
    if not args.password:
        print("未提供 OTA 密码，终止运行", file=sys.stderr)
        return 1

    # 🔖 记录原版本号：若 build 失败则回滚，避免 PROJECT_VER 跳号
    try:
        original_version = read_project_version(cmakelists_path)
    except Exception as exc:
        print(f"读取 PROJECT_VER 失败: {exc}", file=sys.stderr)
        return 1

    try:
        # 🔢 默认行为：bump + build + upload。
        #    --skip-build  → 不 bump、不编译，按当前 PROJECT_VER 直接上传已有 bin
        #    --version X   → 使用指定版本号（覆盖自动递增）
        if args.skip_build:
            version = args.version if args.version else original_version
            if args.version and args.version != original_version:
                write_project_version(cmakelists_path, version)
            print(f"⏭️ --skip-build：跳过编译，按版本 {version} 上传现有产物")
        else:
            if args.version:
                version = args.version
            else:
                version = bump_patch_version(original_version)
                print(f"🔢 PROJECT_VER 自动递增: {original_version} → {version}")
            write_project_version(cmakelists_path, version)

            print("🏗️ 开始构建固件...")
            try:
                run_build()
            except subprocess.CalledProcessError:
                # ↩️ 构建失败：回滚 PROJECT_VER，下次运行不跳号
                if version != original_version:
                    try:
                        write_project_version(cmakelists_path, original_version)
                        print(
                            f"↩️ 构建失败，已恢复 PROJECT_VER → {original_version}",
                            file=sys.stderr,
                        )
                    except Exception as rollback_err:
                        print(
                            f"⚠️ 版本号回滚失败: {rollback_err}",
                            file=sys.stderr,
                        )
                raise

        project_desc = load_project_description(DEFAULT_PROJECT_DESC)
        build_version = project_desc.get("project_version", "")
        if build_version != version:
            raise RuntimeError(
                f"构建产物版本不匹配，期望 {version}，实际 {build_version or '(空)'}"
            )

        file_path = Path(args.file).resolve()
        if not file_path.exists():
            raise RuntimeError(f"固件文件不存在: {file_path}")

        base_url = args.server.rstrip("/")
        token = login(base_url, args.username, args.password)
        product = ensure_product(
            base_url=base_url,
            token=token,
            board_type=args.board_type,
            board_name=args.board_name,
            description=args.description,
        )
        firmware = upload_firmware(
            base_url=base_url,
            token=token,
            product_id=int(product["id"]),
            version=version,
            file_path=file_path,
            release_notes=args.release_notes,
            is_active=not args.no_activate,
            force_update=args.force_update,
        )
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode("utf-8", errors="replace")
        print(f"❌ HTTP {exc.code}: {exc.reason}", file=sys.stderr)
        print(f"   URL: {exc.url}", file=sys.stderr)
        print(f"   响应头: {dict(exc.headers)}", file=sys.stderr)
        print(f"   响应体: {detail[:500]}", file=sys.stderr)
        return 1
    except urllib.error.URLError as exc:
        print(f"网络请求失败: {exc}", file=sys.stderr)
        return 1
    except subprocess.CalledProcessError as exc:
        print(f"构建失败，退出码: {exc.returncode}", file=sys.stderr)
        return exc.returncode or 1
    except Exception as exc:
        print(f"执行失败: {exc}", file=sys.stderr)
        return 1

    summary = {
        "server": base_url,
        "product_id": product["id"],
        "board_type": product["board_type"],
        "version": firmware.get("version"),
        "filename": firmware.get("filename"),
        "is_active": firmware.get("is_active"),
        "force_update": firmware.get("force_update"),
        "file_size": firmware.get("file_size"),
    }
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
