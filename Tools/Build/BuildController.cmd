@echo off
setlocal
set "VSROOT="
for /f "usebackq tokens=*" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%I"
if not defined VSROOT exit /b 1
call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
cd /d "%~dp0..\.."
"%VSROOT%\MSBuild\Current\Bin\MSBuild.exe" %* /p:Configuration=Release /p:Platform=x64 /p:MultiProcessorCompilation=false /p:UseMultiToolTask=false /p:ForceImportAfterCppTargets="%~dp0NoLinkPdb.targets" /m:1 /v:minimal /nologo
exit /b %errorlevel%
