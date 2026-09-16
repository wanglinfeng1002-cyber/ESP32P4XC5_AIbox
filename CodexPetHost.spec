# -*- mode: python ; coding: utf-8 -*-
# CodexPetHost 宿主端打包配方：pyinstaller CodexPetHost.spec
# 路径基于 SPECPATH（PyInstaller 自动注入，指向本 spec 所在目录），
# 换机器/换盘符都能直接用，勿改回绝对路径。
import os

from PyInstaller.utils.hooks import collect_submodules, collect_all

hiddenimports = ['tomllib', 'codex_desktop_ui', 'codex_control', 'codex_desktop_mac',
                 'tkinter', '_tkinter', 'tkinter.ttk', 'tkinter.messagebox', 'tkinter.filedialog']
hiddenimports += collect_submodules('serial.tools')
extra_datas, extra_binaries = [], []
for package in ('pywinauto', 'comtypes'):
    package_datas, package_binaries, package_imports = collect_all(package)
    extra_datas += package_datas
    extra_binaries += package_binaries
    hiddenimports += package_imports

PET_PACKAGES = os.path.join(SPECPATH, 'assets', 'codex_pets', 'packages')  # noqa: F821

a = Analysis(
    [os.path.join(SPECPATH, 'tools', 'codex_host_ui.py')],  # noqa: F821
    pathex=[os.path.join(SPECPATH, 'tools')],
    binaries=extra_binaries,
    datas=[(PET_PACKAGES, 'assets/codex_pets/packages')] + extra_datas,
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
