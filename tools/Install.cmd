@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\scripts\install.ps1" %*
pause
