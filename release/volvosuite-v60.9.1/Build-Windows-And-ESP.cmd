@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"

echo Running VolvoSuite v58 Windows + ESP32-S3 Builder...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Build-Windows-And-ESP.ps1" %*
set "EXIT_CODE=!ERRORLEVEL!"

if not "!EXIT_CODE!"=="0" (
    echo.
    echo [ERROR] Build failed with exit code !EXIT_CODE!.
    pause
    exit /b !EXIT_CODE!
)

echo.
echo [SUCCESS] Build completed cleanly.
echo %CMDCMDLINE% | find /i "/c" >nul
if "!ERRORLEVEL!"=="0" pause
exit /b 0
