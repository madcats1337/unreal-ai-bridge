@echo off
rem Installs Unreal AI Bridge into an Unreal Engine project. Double-click to run.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-UnrealAIBridge.ps1" %*
echo.
pause
