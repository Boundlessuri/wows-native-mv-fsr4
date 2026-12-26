@echo off
rem Install native MV feed (pass extra args like -GameBin64 or -ForceConfig)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\scripts\install.ps1" %*
pause
