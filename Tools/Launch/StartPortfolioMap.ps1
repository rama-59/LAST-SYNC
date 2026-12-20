param(
    [ValidateSet('CopperYard','SolsticeCourt','CopperYardWide','SolsticeCourtWide','MeridianResearch','CrosswindTerminal','CopperBasin100','EmberRavine','TidalTerrace','ShaleDelta100')][string]$Map = 'CopperYard',
    [ValidateSet('Local','Server','Client','Editor')][string]$Mode = 'Local',
    [ValidateRange(1,3)][int]$Players = 2,
    [string]$Server = '127.0.0.1',
    [ValidateRange(1,65535)][int]$Port = 54000,
    [ValidateSet('Debug','Release')][string]$Configuration = 'Debug'
)
$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$mapArgument = "--map=Data/Maps/$Map.hkmap"
$binaryRoot = Join-Path $repoRoot "x64/$Configuration"
$serverExecutable = Join-Path $repoRoot 'GoBattle/bin/controller/gobattle.exe'
$clientExecutable = Join-Path $binaryRoot 'HKClient.exe'
$editorExecutable = Join-Path $repoRoot "HKGame/x64/$Configuration/HKGame.exe"
if (!(Test-Path -LiteralPath $editorExecutable)) { $editorExecutable = Join-Path $binaryRoot 'HKGame.exe' }
$required = switch ($Mode) {
    'Local' { $clientExecutable }
    'Server' { }
    'Client' { $clientExecutable }
    'Editor' { $editorExecutable }
}
foreach ($executable in $required) {
    if (!(Test-Path -LiteralPath $executable)) {
        throw "Build $Configuration x64 first: $executable is missing."
    }
}
if (!(Test-Path -LiteralPath (Join-Path $repoRoot "Data/Maps/$Map.hkmap"))) {
    throw 'Map is missing.'
}
if ($Mode -in @('Local','Server')) {
    if (!(Test-Path -LiteralPath $serverExecutable)) {
        throw 'Build the local server first: pwsh -File Tools/Build/BuildGoBattle.ps1'
    }
    $listenHost = if ($Mode -eq 'Local') { '127.0.0.1' } else { $Server }
    $runRelative = 'Artifacts/GoBattle/traces/portfolio-' + [Guid]::NewGuid().ToString('N')
    $run = Join-Path $repoRoot $runRelative
    New-Item -ItemType Directory -Path $run -Force | Out-Null
    $log = Join-Path $run 'server.log'
    $process = $null
    try {
        $arguments = @("-map=Data/Maps/$Map.hkmap", "-listen=${listenHost}:$Port", "-auto-start=$Players", "-log-file=$runRelative/server.log")
        $process = Start-Process -FilePath $serverExecutable -WorkingDirectory $repoRoot -ArgumentList $arguments -WindowStyle Hidden -PassThru
        [IO.File]::WriteAllText((Join-Path $run 'server.pid'), [string]$process.Id)
        $deadline = [DateTime]::UtcNow.AddSeconds(15)
        $ready = $false
        while ([DateTime]::UtcNow -lt $deadline) {
            $process.Refresh()
            if ($process.HasExited) { throw "GoBattle exited before readiness. See $log" }
            if (Test-Path -LiteralPath $log) {
                # The server keeps this log open for append. Permit its active write handle.
                $stream = [IO.File]::Open($log, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
                $reader = [IO.StreamReader]::new($stream)
                try { $text = $reader.ReadToEnd() }
                finally { $reader.Dispose() }
                if ($text.Contains("GoBattle development UDP=${listenHost}:$Port ")) { $ready = $true; break }
            }
            Start-Sleep -Milliseconds 100
        }
        if (!$ready) { throw "GoBattle startup timed out. See $log" }
        $process.Refresh()
        if ($process.HasExited) { throw "GoBattle stopped before client launch. See $log" }
        Write-Host "GoBattle PID=$($process.Id), log=$log. Stop this server with: Stop-Process -Id $($process.Id)"
    }
    catch {
        if ($process -and !$process.HasExited) { $process.Kill() }
        throw
    }
}
if ($Mode -in @('Local','Client')) {
    $connectionServer = $Server
    $connectionPort = $Port
    if ($Mode -eq 'Local') {
        $connectionServer = '127.0.0.1'

    }
    if ($Mode -eq 'Local') {
        $count = $Players
    }
    else {
        $count = 1
    }
    try {
        for ($i = 0; $i -lt $count; $i++) {
            Start-Process -FilePath $clientExecutable -WorkingDirectory $repoRoot -ArgumentList @($mapArgument,"--go-battle","--server=$connectionServer","--port=$connectionPort") -WindowStyle Normal
        }
    }
    catch {
        if ($Mode -eq 'Local' -and $process -and !$process.HasExited) { $process.Kill() }
        throw
    }
    Write-Host 'Join from each client; the GoBattle match starts automatically when the requested player count joins. WASD: move; mouse: look/fire; Space: jump; R: reload; Esc: pause.'
}
if ($Mode -eq 'Editor') {
    Start-Process -FilePath $editorExecutable -WorkingDirectory $repoRoot -ArgumentList $mapArgument -WindowStyle Normal
}
