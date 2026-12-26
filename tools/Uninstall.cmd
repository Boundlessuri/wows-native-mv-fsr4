@echo off
rem Uninstall native MV feed and restore backup
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\scripts\uninstall.ps1" %*
pause
