@echo off
setlocal
cd /d "%~dp0"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File GoBattle\LocalLobbyLauncher.ps1 -DemoBots -ClientCount 1 -MaxPlayers 2 -ReadyPlayers 2
if errorlevel 1 pause
