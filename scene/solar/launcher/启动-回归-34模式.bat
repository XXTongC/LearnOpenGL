@echo off
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0launchsolar.ps1" -Preset regression
if errorlevel 1 pause
