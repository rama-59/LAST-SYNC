@echo off
setlocal EnableExtensions DisableDelayedExpansion
if not "%~1"=="" (
    echo Usage: %~nx0
    exit /b 1
)
if defined HK_REMOTE_LOBBY_URL set "HK_LOBBY_URL=%HK_REMOTE_LOBBY_URL%"
if not defined HK_LOBBY_URL set "HK_LOBBY_URL=tcp://127.0.0.1:28081"
set "CLIENT_EXE=%~dp0..\x64\Release\HKClient.exe"
if defined HK_CLIENT_EXE set "CLIENT_EXE=%HK_CLIENT_EXE%"
if not exist "%CLIENT_EXE%" (
    echo Client not found: "%CLIENT_EXE%". Build HKClient Release x64 first.
    pause
    exit /b 1
)
for /l %%I in (1,1,4) do (
    start "" /D "%~dp0.." "%CLIENT_EXE%" "--lobby-url=%HK_LOBBY_URL%" --review-session "--window-tile=%%I/4"
    if errorlevel 1 exit /b 1
)
exit /b 0
