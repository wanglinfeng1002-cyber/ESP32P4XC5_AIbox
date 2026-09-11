param(
    [switch]$Run,
    [switch]$Debug,
    [switch]$Installer
)

[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Venv = Join-Path $Root ".host_venv"
$VenvPython = Join-Path $Venv "Scripts\python.exe"
$Requirements = Join-Path $Root "tools\requirements-host.txt"
$UiScript = Join-Path $Root "tools\codex_host_ui.py"

# 参数不能叫 $Args: 函数内 $Args/@Args 会解析成 PowerShell 自动变量 (未绑定参数, 这里恒为空),
# 结果是 `py -3` 不带任何参数启动交互式 REPL, 首次安装 (还没有 .host_venv) 会卡死在这里。
function Invoke-BasePython {
    param([string[]]$PythonArgs)
    if (Get-Command py -ErrorAction SilentlyContinue) {
        & py -3 @PythonArgs
    } elseif (Get-Command python -ErrorAction SilentlyContinue) {
        & python @PythonArgs
    } else {
        throw "Python 3 was not found. Please install Python 3.10 or newer."
    }
    if ($LASTEXITCODE -ne 0) {
        throw "Python command failed (exit $LASTEXITCODE): $($PythonArgs -join ' ')"
    }
}

Write-Host "Preparing Codex host environment..."
if (-not (Test-Path $VenvPython)) {
    Write-Host "Creating virtual environment: $Venv"
    Invoke-BasePython -PythonArgs @("-m", "venv", $Venv)
}

Write-Host "Installing dependencies..."
& $VenvPython -m pip install --disable-pip-version-check --timeout 30 -r $Requirements
if ($LASTEXITCODE -ne 0) { throw "pip install failed (exit $LASTEXITCODE)" }
& $VenvPython -c "import tkinter, serial; print('Python UI dependencies OK')"
if ($LASTEXITCODE -ne 0) { throw "Python UI dependencies check failed (exit $LASTEXITCODE)" }

Write-Host "Codex host environment is ready."
if ($Run) {
    if ($Debug) {
        Write-Host "Starting Codex host debug UI..."
        & $VenvPython $UiScript --auto-start
    } elseif ($Installer) {
        Write-Host "Starting Codex host installer..."
        & $VenvPython $UiScript --installer
    } else {
        Write-Host "Deploying Codex host to PM2..."
        & $VenvPython $UiScript --install-pm2
    }
}
