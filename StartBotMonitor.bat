@echo off
setlocal
cd /d "%~dp0"
set "BIN=%CD%\Artifacts\GoBattle\bin\botmonitor"
if not exist "%BIN%" mkdir "%BIN%"
echo Building HK Bot Monitor...
pushd GoLobby
go build -o "%BIN%\hklobby.exe" ./cmd/hklobby
if errorlevel 1 goto failed
popd
pushd GoBattle
go build -o "%BIN%\gobattle.exe" ./cmd/gobattle
if errorlevel 1 goto failed
go build -o "%BIN%\botmonitor.exe" ./cmd/botmonitor
if errorlevel 1 goto failed
popd
"%BIN%\botmonitor.exe" -open
if errorlevel 1 goto failed
exit /b 0
:failed
echo Could not start HK Bot Monitor. Check Go and port 28180.
pause
exit /b 1
