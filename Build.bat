@echo off
setlocal
cd /d "%~dp0"
for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%I"
if not defined VSROOT (echo Install Visual Studio with Desktop development with C++ & exit /b 1)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File Tools\Build\BuildGoBattle.ps1 || exit /b 1
"%VSROOT%\MSBuild\Current\Bin\MSBuild.exe" HKClient\HKClient.vcxproj /m:2 /p:Configuration=Release /p:Platform=x64 /p:MultiProcessorCompilation=true /p:CL_MPCount=4 /v:minimal /nologo || exit /b 1
echo Build complete. Run StartLocal.bat
