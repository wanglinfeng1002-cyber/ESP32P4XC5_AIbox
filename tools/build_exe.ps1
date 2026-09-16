# 把 tools/codex_host_ui.py 打包成 dist/CodexPetHost.exe (PyInstaller --onefile --windowed)
# 用法:
#   .\tools\build_exe.ps1           # 在 .host_venv 里跑 (无需先 activate)
#   .\tools\build_exe.ps1 -Clean    # 先清 build/dist 缓存

param(
    [switch]$Clean
)

[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Venv = Join-Path $Root ".host_venv"
$VenvPython = Join-Path $Venv "Scripts\python.exe"
$BuildReq = Join-Path $Root "tools\requirements-build.txt"
$Entry = Join-Path $Root "tools\codex_host_ui.py"
$PackageDir = Join-Path $Root "assets\codex_pets\packages"
$DistDir = Join-Path $Root "dist"
$BuildDir = Join-Path $Root ".cache\pyinstaller"

function Invoke-BasePython {
    param([string[]]$ArgumentList)
    # 优先使用 PATH 中项目已验证过的 Python，避免 py -3 自动跳到未经验证的新版本。 ASCII EOL.
    if (Get-Command python -ErrorAction SilentlyContinue) {
        & python @ArgumentList
    } elseif (Get-Command py -ErrorAction SilentlyContinue) {
        & py -3 @ArgumentList
    } else {
        throw "Python 3 was not found. Please install Python 3.10 or newer."
    }
    if ($LASTEXITCODE -ne 0) {
        throw "Python command failed with exit $LASTEXITCODE"
    }
}

if (-not (Test-Path $VenvPython)) {
    Write-Host "Creating venv: $Venv"
    Invoke-BasePython -ArgumentList @("-m", "venv", $Venv)
    if (-not (Test-Path $VenvPython)) {
        throw "Virtual environment was not created correctly: $VenvPython"
    }
}

Write-Host "Installing build dependencies (pyinstaller + host requirements)..."
& $VenvPython -m pip install --disable-pip-version-check --timeout 60 -r $BuildReq
if ($LASTEXITCODE -ne 0) {
    throw "构建依赖安装失败，停止打包。"
}

if ($Clean) {
    Write-Host "Clean: removing dist/ and .cache/pyinstaller/"
    Remove-Item $DistDir -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $BuildDir -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host "Running PyInstaller..."
if (-not (Test-Path (Join-Path $PackageDir "codex.cpet"))) {
    throw "Pet packages are missing. Run tools\build_pet_assets.py --format package first."
}
$PackageData = "$PackageDir$([IO.Path]::PathSeparator)assets/codex_pets/packages"
$Args = @(
    "-m", "PyInstaller",
    "--noconfirm",
    "--clean",
    "--onefile",
    "--windowed",
    "--name", "CodexPetHost",
    "--distpath", $DistDir,
    "--workpath", $BuildDir,
    "--specpath", $BuildDir,
    "--collect-submodules", "serial.tools",
    "--collect-all", "pywinauto",
    "--collect-all", "comtypes",
    "--hidden-import", "tomllib",
    "--hidden-import", "tkinter",
    "--hidden-import", "_tkinter",
    "--hidden-import", "tkinter.ttk",
    "--hidden-import", "tkinter.messagebox",
    "--hidden-import", "tkinter.filedialog",
    "--hidden-import", "codex_desktop_ui",
    "--hidden-import", "codex_control",
    "--hidden-import", "codex_desktop_mac",
    "--add-data", $PackageData,
    $Entry
)
& $VenvPython @Args
if ($LASTEXITCODE -ne 0) {
    throw "PyInstaller failed with exit $LASTEXITCODE"
}

$ExeOut = Join-Path $DistDir "CodexPetHost.exe"
if (-not (Test-Path $ExeOut)) {
    throw "Expected $ExeOut not generated."
}
$Size = (Get-Item $ExeOut).Length / 1MB
Write-Host ("Build complete: {0} ({1:N1} MB)" -f $ExeOut, $Size)
Write-Host "Customer usage:"
Write-Host "  Double click $ExeOut      # deploy silently and start PM2 background host"
Write-Host "Test commands:"
Write-Host "  $ExeOut --self-test       # check environment"
Write-Host "  $ExeOut --install-pm2     # deploy to PM2 silently"
