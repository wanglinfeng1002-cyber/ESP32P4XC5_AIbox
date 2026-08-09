@echo off
setlocal
cd /d "%~dp0"

fltmc >nul 2>&1
if errorlevel 1 (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

pnputil.exe /add-driver "%~dp0xfz1986_usb_graphic.inf" /install
set "driver_exit=%errorlevel%"
echo.
if "%driver_exit%"=="0" (
    echo Driver installation completed.
) else (
    echo Driver installation failed with exit code %driver_exit%.
)
pause
exit /b %driver_exit%
