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

function Invoke-BasePython {
    param([string[]]$Args)
    if (Get-Command py -ErrorAction SilentlyContinue) {
        & py -3 @Args
    } elseif (Get-Command python -ErrorAction SilentlyContinue) {
        & python @Args
    } else {
        throw "Python 3 was not found. Please install Python 3.10 or newer."
    }
}

Write-Host "Preparing Codex host environment..."
if (-not (Test-Path $VenvPython)) {
    Write-Host "Creating virtual environment: $Venv"
    Invoke-BasePython -Args @("-m", "venv", $Venv)
}

Write-Host "Installing dependencies..."
& $VenvPython -m pip install --disable-pip-version-check --timeout 30 -r $Requirements
& $VenvPython -c "import tkinter, serial; print('Python UI dependencies OK')"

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
