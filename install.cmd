@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\install-shell.ps1"
echo.
choice /m "Also install fast file search for the launcher (needs administrator)"
if errorlevel 2 goto done
powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -Wait -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File \"%~dp0tools\install.ps1\"'"
:done
echo.
pause
