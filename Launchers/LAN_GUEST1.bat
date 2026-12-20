@echo off
setlocal EnableExtensions DisableDelayedExpansion
if not "%~1"=="" (
    echo Usage: %~nx0
    exit /b 1
)
set "LAN_SERVER=127.0.0.1"
if defined HK_LOBBY_ROUTE_HOST set "LAN_SERVER=%HK_LOBBY_ROUTE_HOST%"
if defined HK_LAN_SERVER set "LAN_SERVER=%HK_LAN_SERVER%"
set "HK_LOBBY_URL=tcp://127.0.0.1:28081"
if defined HK_LAN_LOBBY_URL set "HK_LOBBY_URL=%HK_LAN_LOBBY_URL%"
set "CLIENT_EXE=%~dp0..\x64\Release\HKClient.exe"
if defined HK_CLIENT_EXE set "CLIENT_EXE=%HK_CLIENT_EXE%"
if not exist "%CLIENT_EXE%" (
    echo Client not found: "%CLIENT_EXE%". Build HKClient Release x64 first.
    pause
    exit /b 1
)
start "" /D "%~dp0.." "%CLIENT_EXE%" "--lobby-url=%HK_LOBBY_URL%" "--lan-host=%LAN_SERVER%" --guest
if errorlevel 1 exit /b 1
exit /b 0
