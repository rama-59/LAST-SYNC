param([switch]$Test)
$ErrorActionPreference='Stop'
$repo=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$project=Join-Path $repo 'GoBattle/controller-wpf/GoBattleControl.csproj'
dotnet build $project -c Release --nologo
if($LASTEXITCODE -ne 0){throw 'WPF build failed.'}
$exe=Join-Path $repo 'Artifacts/GoBattle/bin/wpf/Release/net10.0-windows/GoBattleControl.exe'
if($Test){
 $dir=Join-Path $repo 'Artifacts/GoBattle/measurements/wpf'
 New-Item -ItemType Directory -Force $dir | Out-Null
 $report=Join-Path $dir 'self-test.txt'
 $p=Start-Process -FilePath $exe -ArgumentList @('--self-test','--report',('"'+$report+'"')) -Wait -PassThru -WindowStyle Hidden
 Get-Content -LiteralPath $report
 if($p.ExitCode -ne 0){throw 'WPF self-tests failed.'}
}
Write-Host "Executable: $exe"
