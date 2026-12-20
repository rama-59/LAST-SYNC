param()
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$bin = Join-Path $repo 'Artifacts/GoBattle/bin/webcontrol'
New-Item -ItemType Directory -Path $bin -Force | Out-Null
foreach ($item in @(@('GoBattle','gobattle','gobattle.exe'), @('GoLobby','hklobby','hklobby.exe'), @('GoBattle','webcontrol','webcontrol.exe'))) {
    Push-Location -LiteralPath (Join-Path $repo $item[0])
    try {
        & go build -o (Join-Path $bin $item[2]) ('./cmd/' + $item[1])
        if ($LASTEXITCODE -ne 0) { throw ('Build failed: ' + $item[1]) }
    } finally { Pop-Location }
}
Write-Host 'Built local server and Web control. Run powershell.exe -NoProfile -File Tools\Launch\StartLocalServerWeb.ps1.'
