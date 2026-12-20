@echo off
setlocal EnableExtensions DisableDelayedExpansion
if not "%~1"=="" (
    echo Usage: %~nx0
    exit /b 1
)
title HK Presentation - Local Lobby - Q or Enter to stop
powershell.exe -NoProfile -File "%~dp0..\GoBattle\LocalLobbyLauncher.ps1" -Presentation -MaxPlayers 4 -ReadyPlayers 4 -ClientCount 4
if errorlevel 1 (
    echo Launch or shutdown failed. Read the error above.
    pause
    exit /b 1
)
exit /b 0
