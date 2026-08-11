# -*- mode: python ; coding: utf-8 -*-
# CodexPetHost 宿主端打包配方：pyinstaller CodexPetHost.spec
# 路径基于 SPECPATH（PyInstaller 自动注入，指向本 spec 所在目录），
# 换机器/换盘符都能直接用，勿改回绝对路径。
import os

from PyInstaller.utils.hooks import collect_submodules

hiddenimports = ['tomllib']
hiddenimports += collect_submodules('serial.tools')

PET_PACKAGES = os.path.join(SPECPATH, 'assets', 'codex_pets', 'packages')  # noqa: F821

a = Analysis(
    [os.path.join(SPECPATH, 'tools', 'codex_host_ui.py')],  # noqa: F821
    pathex=[],
    binaries=[],
    datas=[(PET_PACKAGES, 'assets/codex_pets/packages')],
    hiddenimports=hiddenimports,
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=[],
    noarchive=False,
    optimize=0,
)
pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    a.binaries,
    a.datas,
    [],
    name='CodexPetHost',
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=True,
    upx_exclude=[],
    runtime_tmpdir=None,
    console=False,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
)
