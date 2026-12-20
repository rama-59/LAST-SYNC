# Rebuild the TLS GUI without replacing the executable used by existing clients.
param(
    [string]$_msBuild = 'C:/Program Files/Microsoft Visual Studio/18/Enterprise/MSBuild/Current/Bin/MSBuild.exe'
)

$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$taskProperties = Join-Path $PSScriptRoot 'NginxLobbyClient.props'
$taskProject = Join-Path $taskRoot 'HKClient/HKClient.vcxproj'
$taskLog = Join-Path $taskRoot 'Artifacts/Tests/NginxDeploymentClientBuild.log'

if (-not (Test-Path -LiteralPath $_msBuild -PathType Leaf)) {
    # A missing compiler is an environment blocker; do not install tools implicitly.
    throw 'The configured native MSBuild executable does not exist.'
}

New-Item -ItemType Directory -Path (Split-Path -Parent $taskLog) -Force | Out-Null

& $_msBuild $taskProject /p:Configuration=Release /p:Platform=x64 /p:BuildInParallel=false `
    "/p:ForceImportAfterCppProps=$taskProperties" /p:LinkIncremental=false /m:1 /nologo /v:minimal `
    /fl "/flp:verbosity=normal;logfile=$taskLog"

if ($LASTEXITCODE -ne 0) {
    # A failed link must not be reported as a usable deployment client.
    throw "Isolated TLS client build failed: $LASTEXITCODE"
}
