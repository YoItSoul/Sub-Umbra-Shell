@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\install-shell.ps1" -Uninstall
sc.exe query UmbraIndex >nul 2>&1
if errorlevel 1 goto done
echo Removing the file search (asks for administrator).
powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -Wait -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File \"%~dp0tools\install.ps1\" -Uninstall'"
:done
echo.
pause
