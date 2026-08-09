@echo off
chcp 65001 >nul
set SCRIPT_DIR=%~dp0
powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%install_windows.ps1" -Run -Debug
if errorlevel 1 (
    echo.
    echo Codex host debug UI failed to start. Please send the error above to the developer.
    pause
)
