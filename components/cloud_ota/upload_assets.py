#!/usr/bin/env python3
"""📤 素材包 OTA 上传工具

📁 目录约定：
    sdcard_assets/                 ← 工程根目录下的素材源目录
    ├── VERSION                    ← 版本号（纯文本，一行，如 "1.0.0"）
    ├── 神仙/
    ├── 神仙旁白/
    └── 背景颜色/

📦 工作流：
    1. 读取 sdcard_assets/VERSION
    2. 递归打包 sdcard_assets/ 下除 VERSION 外的所有内容为 tar（保留目录结构）
    3. 登录 OTA 后台 → 上传到 /api/admin/assets/upload
    4. 服务端自动解压 + 生成 manifest.json

🔑 凭据复用 components/cloud_ota/.ota_env 中的 OTA_USERNAME / OTA_PASSWORD / OTA_SERVER。
"""
# 🐍 让 PEP 604 联合类型（dict | None 等）在 Python 3.7~3.9 也能解析
from __future__ import annotations

import argparse
import getpass
import io
import json
import os
import re
import sys
import tarfile
import urllib.error
import urllib.parse
import urllib.request
import uuid
from pathlib import Path


# 🔧 Windows 控制台 UTF-8
if os.name == "nt":
    for _stream in (sys.stdout, sys.stderr):
        try:
            _stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, OSError):
            pass


COMPONENT_DIR = Path(__file__).resolve().parent
REPO_ROOT = COMPONENT_DIR.parents[1]
DEFAULT_ASSETS_DIR = REPO_ROOT / "sdcard_assets"
DEFAULT_VERSION_FILE = DEFAULT_ASSETS_DIR / "VERSION"

# 🔑 复用固件上传脚本的凭据文件（与 upload_ota.py 同目录）
OTA_ENV_FILE = COMPONENT_DIR / ".ota_env"

DEFAULT_SERVER = "http://8.160.177.229"
DEFAULT_USERNAME = "sila"
DEFAULT_BOARD_TYPE = "PDTECH-Adio1-003"  # 须与固件 main/CMakeLists.txt 中 BOARD_TYPE 一致
DEFAULT_BOARD_NAME = "PDTECH-Adio1-003"

VERSION_PATTERN = re.compile(r"^\d+(\.\d+)*$")


# ─────────────────────────────────────────────────────────────
# 🔑 凭据加载
# ─────────────────────────────────────────────────────────────

def load_env_file() -> None:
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
            if key and key not in os.environ:
                os.environ[key] = value
    except OSError as exc:
        print(f"⚠️ 读取 {OTA_ENV_FILE} 失败: {exc}", file=sys.stderr)


# ─────────────────────────────────────────────────────────────
# 🌐 HTTP helpers
# ─────────────────────────────────────────────────────────────

def api_request(url: str, method: str = "GET",
                headers: dict | None = None, data: bytes | None = None) -> dict | list:
    request = urllib.request.Request(url, data=data, method=method)
    for key, value in (headers or {}).items():
        request.add_header(key, value)
    with urllib.request.urlopen(request, timeout=300) as response:
        body = response.read()
        if not body:
            return {}
        return json.loads(body.decode("utf-8"))


def json_request(url: str, method: str, payload: dict,
                 token: str | None = None) -> dict | list:
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    return api_request(
        url,
        method=method,
        headers=headers,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
    )


def encode_multipart(fields: dict[str, str], file_field: str,
                     file_name: str, file_bytes: bytes) -> tuple[bytes, str]:
    boundary = f"----AssetsBoundary{uuid.uuid4().hex}"
    line_break = b"\r\n"
    chunks: list[bytes] = []

    for name, value in fields.items():
        chunks.extend([
            f"--{boundary}".encode("utf-8"),
            f'Content-Disposition: form-data; name="{name}"'.encode("utf-8"),
            b"",
            str(value).encode("utf-8"),
        ])

    chunks.extend([
        f"--{boundary}".encode("utf-8"),
        (f'Content-Disposition: form-data; name="{file_field}"; '
         f'filename="{file_name}"').encode("utf-8"),
        b"Content-Type: application/x-tar",
        b"",
        file_bytes,
    ])
    chunks.append(f"--{boundary}--".encode("utf-8"))
    chunks.append(b"")
    return line_break.join(chunks), f"multipart/form-data; boundary={boundary}"


# ─────────────────────────────────────────────────────────────
# 📦 打包
# ─────────────────────────────────────────────────────────────

def read_version(version_file: Path) -> str:
    if not version_file.exists():
        raise RuntimeError(f"版本文件不存在: {version_file}")
    content = version_file.read_text(encoding="utf-8").strip()
    if not VERSION_PATTERN.match(content):
        raise RuntimeError(f"VERSION 格式非法 (应为 x.y.z): {content!r}")
    return content


def bump_patch_version(version: str) -> str:
    """🔢 patch 位 +1 —— 与 upload_ota.py 的 CMakeLists 递增保持一致"""
    parts = version.split(".")
    if len(parts) < 3 or not all(p.isdigit() for p in parts):
        raise RuntimeError(f"版本号不是 x.y.z 格式，无法自动递增: {version}")
    nums = [int(p) for p in parts]
    nums[-1] += 1
    return ".".join(str(n) for n in nums)


def write_version(version_file: Path, version: str) -> None:
    """💾 写回 VERSION 文件（保留末尾换行）"""
    version_file.write_text(version + "\n", encoding="utf-8")


def build_tar(assets_dir: Path) -> tuple[bytes, int, int]:
    """📦 把 assets_dir 下内容（排除 VERSION）打成 tar 返回字节与统计

    返回 (tar_bytes, file_count, total_size)。tar 成员路径是相对 assets_dir 的 POSIX 路径。
    """
    if not assets_dir.is_dir():
        raise RuntimeError(f"素材目录不存在: {assets_dir}")

    buf = io.BytesIO()
    file_count = 0
    total_size = 0

    # 📋 先收集文件列表，排序保证 tar 内容顺序稳定（sha256 可复现）
    entries: list[Path] = []
    for root, _dirs, files in os.walk(assets_dir):
        for fname in files:
            if fname == "VERSION":
                continue
            entries.append(Path(root) / fname)
    entries.sort()

    with tarfile.open(fileobj=buf, mode="w", format=tarfile.PAX_FORMAT) as tar:
        for abs_path in entries:
            rel = abs_path.relative_to(assets_dir).as_posix()
            size = abs_path.stat().st_size
            total_size += size
            file_count += 1
            print(f"  📄 {rel}  ({size:,} bytes)")
            tar.add(str(abs_path), arcname=rel, recursive=False)

    return buf.getvalue(), file_count, total_size


# ─────────────────────────────────────────────────────────────
# 🔐 登录 + 产品
# ─────────────────────────────────────────────────────────────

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


def ensure_product(base_url: str, token: str, board_type: str,
                   board_name: str, description: str) -> dict:
    for product in get_products(base_url, token):
        if product.get("board_type") == board_type:
            print(f"🔗 复用已有产品 #{product.get('id')} board_type={board_type}")
            return product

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
    print(f"➕ 已自动创建产品 #{response.get('id')} board_type={board_type}")
    return response


def upload_asset(base_url: str, token: str, product_id: int, version: str,
                 tar_bytes: bytes, release_notes: str,
                 is_active: bool, force_update: bool) -> dict:
    fields = {
        "product_id": str(product_id),
        "version": version,
        "release_notes": release_notes,
        "is_active": "true" if is_active else "false",
        "force_update": "true" if force_update else "false",
    }
    body, content_type = encode_multipart(
        fields, "file", f"assets_{version}.tar", tar_bytes,
    )
    return api_request(
        urllib.parse.urljoin(base_url, "/api/admin/assets/upload"),
        method="POST",
        headers={
            "Authorization": f"Bearer {token}",
            "Content-Type": content_type,
            "Content-Length": str(len(body)),
        },
        data=body,
    )


# ─────────────────────────────────────────────────────────────
# 🎯 入口
# ─────────────────────────────────────────────────────────────

def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="🗂️ 打包 sdcard_assets/ 并上传为素材包 OTA")
    parser.add_argument("--server", default=os.environ.get("OTA_SERVER", DEFAULT_SERVER))
    parser.add_argument("--username", default=os.environ.get("OTA_USERNAME", DEFAULT_USERNAME))
    parser.add_argument("--password", default=None)
    parser.add_argument("--board-type", default=DEFAULT_BOARD_TYPE)
    parser.add_argument("--board-name", default=DEFAULT_BOARD_NAME)
    parser.add_argument("--description", default="ESP32-P4 素材 OTA 发布通道")
    parser.add_argument("--assets-dir", default=str(DEFAULT_ASSETS_DIR),
                        help="素材源目录（默认 sdcard_assets/）")
    parser.add_argument("--version", default="",
                        help="手动指定版本；默认读 VERSION 并自动递增 patch 位")
    parser.add_argument("--no-bump", action="store_true",
                        help="不自动递增 VERSION，按当前值上传（与 --version 冲突时以 --version 为准）")
    parser.add_argument("--release-notes", default="素材包自动发布")
    parser.add_argument("--no-activate", action="store_true", help="上传后不设为当前激活版本")
    parser.add_argument("--force-update", action="store_true", help="标记为强制更新")
    parser.add_argument("--dry-run", action="store_true",
                        help="只打包不上传，输出 tar 大小与文件清单")
    return parser.parse_args()


def resolve_password(cli_password: str | None, username: str) -> str:
    if cli_password:
        return cli_password
    env_password = os.environ.get("OTA_PASSWORD")
    if env_password:
        return env_password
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
    load_env_file()
    args = parse_args()

    assets_dir = Path(args.assets_dir).resolve()
    version_file = assets_dir / "VERSION"

    # 🔢 版本号：--version 覆盖 > 默认读 VERSION 并 patch+1 > --no-bump 直接用当前值
    original_version = ""
    if args.version:
        version = args.version.strip()
        if not VERSION_PATTERN.match(version):
            print(f"❌ --version 格式非法: {version!r}", file=sys.stderr)
            return 1
        try:
            write_version(version_file, version)
        except OSError as exc:
            print(f"❌ 写入 VERSION 失败: {exc}", file=sys.stderr)
            return 1
        print(f"🔢 素材版本: {version} (手动指定, 已写入 {version_file.name})")
    else:
        try:
            original_version = read_version(version_file)
        except Exception as exc:
            print(f"❌ {exc}", file=sys.stderr)
            return 1
        if args.no_bump or args.dry_run:
            version = original_version
            hint = "dry-run 不递增" if args.dry_run else "--no-bump"
            print(f"🔢 素材版本: {version} ({hint})")
        else:
            try:
                version = bump_patch_version(original_version)
                write_version(version_file, version)
            except Exception as exc:
                print(f"❌ 版本递增失败: {exc}", file=sys.stderr)
                return 1
            print(f"🔢 素材版本: {original_version} → {version} (已写入 {version_file.name})")

    # 📦 打包
    print(f"📦 正在打包 {assets_dir}")
    try:
        tar_bytes, file_count, total_size = build_tar(assets_dir)
    except Exception as exc:
        print(f"❌ 打包失败: {exc}", file=sys.stderr)
        return 1
    print(f"✅ 打包完成: {file_count} 个文件, 原始 {total_size:,} bytes, tar {len(tar_bytes):,} bytes")

    if args.dry_run:
        print("🧪 dry-run 结束，未执行上传")
        return 0

    # 🔑 登录
    password = resolve_password(args.password, args.username)
    if not password:
        print("❌ 未提供 OTA 密码", file=sys.stderr)
        return 1

    base_url = args.server.rstrip("/")
    try:
        token = login(base_url, args.username, password)
        product = ensure_product(
            base_url=base_url, token=token,
            board_type=args.board_type, board_name=args.board_name,
            description=args.description,
        )
        result = upload_asset(
            base_url=base_url, token=token,
            product_id=int(product["id"]), version=version,
            tar_bytes=tar_bytes,
            release_notes=args.release_notes,
            is_active=not args.no_activate,
            force_update=args.force_update,
        )
    except Exception as exc:
        # ↩️ 上传失败且之前自动 bump 过 → 回滚 VERSION，避免跳号
        if original_version and original_version != version and not args.version:
            try:
                write_version(version_file, original_version)
                print(f"↩️ 上传失败，已回滚 VERSION → {original_version}", file=sys.stderr)
            except OSError as rb:
                print(f"⚠️ VERSION 回滚失败: {rb}", file=sys.stderr)

        if isinstance(exc, urllib.error.HTTPError):
            detail = exc.read().decode("utf-8", errors="replace")
            print(f"❌ HTTP {exc.code}: {exc.reason}", file=sys.stderr)
            print(f"   URL: {exc.url}", file=sys.stderr)
            print(f"   响应体: {detail[:500]}", file=sys.stderr)
        elif isinstance(exc, urllib.error.URLError):
            print(f"❌ 网络请求失败: {exc}", file=sys.stderr)
        else:
            print(f"❌ 执行失败: {exc}", file=sys.stderr)
        return 1

    summary = {
        "server": base_url,
        "product_id": product["id"],
        "board_type": product["board_type"],
        "version": result.get("version"),
        "filename": result.get("filename"),
        "is_active": result.get("is_active"),
        "force_update": result.get("force_update"),
        "file_size": result.get("file_size"),
        "asset_file_count": file_count,
        "asset_total_bytes": total_size,
    }
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
