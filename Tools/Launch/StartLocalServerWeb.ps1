param(
    [ValidateRange(1,100)][int]$Capacity = 100,
    [ValidateRange(1,100)][int]$ReadyPlayers = 1,
    [ValidateRange(1,65535)][int]$LobbyPort = 28081,
    [ValidateRange(1,65535)][int]$BattlePort = 28015,
    [ValidateRange(1,65535)][int]$AdminPort = 42816,
    [ValidateRange(1,65535)][int]$WebPort = 42817
)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$owned = @()
$lobby = $null
$web = $null
function New-AccessKey {
    $bytes = New-Object byte[] 32
    $rng = [Security.Cryptography.RandomNumberGenerator]::Create()
    try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
    return ([BitConverter]::ToString($bytes)).Replace('-','').ToLowerInvariant()
}
function Start-Owned([string]$File, [string[]]$Arguments, [hashtable]$Secrets) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $File
    $info.WorkingDirectory = $repo
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    foreach ($argument in $Arguments) {
        if ($argument.Contains('"')) { throw 'Quotation marks are not supported in configured paths.' }
    }
    $info.Arguments = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    # Windows PowerShell 5.1 has no ArgumentList property. These arguments are
    # trusted fixed flags, bounded integers and local paths, never Web input.
    foreach ($key in @('HK_LOBBY_ADMIN_TOKEN','HK_BATTLE_ADMIN_TOKEN','HK_WEB_OPERATOR_TOKEN','HK_WEB_VIEWER_TOKEN','HK_WEB_TERMINAL_TOKEN')) {
        $info.EnvironmentVariables.Remove($key)
    }
    foreach ($key in $Secrets.Keys) { $info.EnvironmentVariables[$key] = $Secrets[$key] }
    return [Diagnostics.Process]::Start($info)
}
try {
    if ($ReadyPlayers -gt $Capacity) { throw 'ReadyPlayers must not exceed Capacity.' }
    if (@(@($LobbyPort,$AdminPort,$WebPort) | Select-Object -Unique).Count -ne 3 -or $AdminPort -eq 8080) { throw 'Lobby/Admin/Web TCP ports must differ; admin cannot use 8080.' }
    $bin = Join-Path $repo 'Artifacts/GoBattle/bin/webcontrol'
    foreach ($name in @('gobattle.exe','hklobby.exe','webcontrol.exe')) {
        if (!(Test-Path -LiteralPath (Join-Path $bin $name) -PathType Leaf)) { throw 'Run powershell.exe -NoProfile -File Tools\Build\BuildServerWeb.ps1 first (Go SDK required).' }
    }
    foreach ($port in @($LobbyPort,$AdminPort,$WebPort)) {
        $probe = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,$port)
        $probe.ExclusiveAddressUse = $true
        try { $probe.Start() } finally { $probe.Stop() }
    }
    $udp = [Net.Sockets.UdpClient]::new()
    $udp.ExclusiveAddressUse = $true
    try { $udp.Client.Bind([Net.IPEndPoint]::new([Net.IPAddress]::Any,$BattlePort)) } finally { $udp.Dispose() }
    $runRelative = 'Artifacts/GoBattle/measurements/local-web-' + [Guid]::NewGuid().ToString('N')
    $run = Join-Path $repo $runRelative
    New-Item -ItemType Directory -Path $run | Out-Null
    $networkState = Join-Path $repo 'Artifacts/GoBattle/state/local-web'
    New-Item -ItemType Directory -Path $networkState -Force | Out-Null
    $adminKey = New-AccessKey
    $webKey = New-AccessKey
    $catalog = Join-Path $repo 'Data/Maps/server-catalog.json'
    $worker = Join-Path $bin 'gobattle.exe'
    # loopback UDP is explicit. No clients, VM, SSH, firewall or production
    # settings are changed. The existing launchers remain independent.
    $arguments = @('-listen=',"-tcp-listen=127.0.0.1:$LobbyPort", '-tcp-max-connections-per-ip=100', "-admin-listen=127.0.0.1:$AdminPort",
        "-worker=$worker", "-worker-dir=$repo", '-advertise-host=127.0.0.1', "-base-port=$BattlePort", '-workers=1',
        "-capacity=$Capacity", "-threshold=$ReadyPlayers", "-map-catalog=$catalog",
        "-map-policy=$networkState/maps.jsonl", "-match-policy=$runRelative/match.jsonl", "-network-policy=$networkState/network-policy.jsonl", "-traffic-dir=$networkState/traffic",
        "-admin-audit=$runRelative/audit.jsonl", "-chat-log=$runRelative/chat.jsonl",
        '-worker-arg=--lobby-managed', '-worker-arg=--port={port}', '-worker-arg=-max-players=100')
    $lobby = Start-Owned (Join-Path $bin 'hklobby.exe') $arguments @{HK_LOBBY_ADMIN_TOKEN=$adminKey}
    $owned += $lobby
    $web = Start-Owned (Join-Path $bin 'webcontrol.exe') @("-listen=127.0.0.1:$WebPort", "-origin=http://127.0.0.1:$WebPort", "-admin-endpoint=127.0.0.1:$AdminPort", "-admin-http-host=127.0.0.1:$AdminPort", '-label=LOCAL Windows server', "-bot-lobby-url=tcp://127.0.0.1:$LobbyPort", '-max-bots=100') @{HK_LOBBY_ADMIN_TOKEN=$adminKey;HK_WEB_OPERATOR_TOKEN=$webKey}
    $owned += $web
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    $ready = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($lobby.HasExited -or $web.HasExited) { throw 'A new local process exited during startup.' }
        $connection = [Net.Sockets.TcpClient]::new()
        try { $connection.Connect('127.0.0.1',$WebPort); $ready = $true } catch {} finally { $connection.Dispose() }
        if ($ready) { break }
        Start-Sleep -Milliseconds 100
    }
    if (!$ready) { throw 'Local Web readiness timed out.' }
    Write-Host 'LOCAL Windows server only. This does not connect to or change Ubuntu.'
    Write-Host "Page: http://127.0.0.1:$WebPort"
    Write-Host "Web access key for this run: $webKey"
    Write-Host "Game lobby: tcp://127.0.0.1:$LobbyPort (Go client Play -> Ready creates the first waiting match)."
    Write-Host 'Capacity setting is 100, not a 100-player verification. Match changes cannot exceed this worker ceiling.'
    Write-Host "Isolated runtime journals: $run"
    Start-Process "http://127.0.0.1:$WebPort"
    Write-Host 'Press Enter here to stop only this launcher''s Web/lobby/worker processes.'
    while (![Console]::KeyAvailable) {
        if ($lobby.HasExited -or $web.HasExited) { throw 'A local process exited. Remaining owned processes will stop.' }
        Start-Sleep -Milliseconds 250
    }
    $null = [Console]::ReadLine()
}
finally {
    # Terminate these exact owned process trees, including the lazy worker. Never
    # kill by executable name, port, VM identity or unrelated PID.
    foreach ($process in $owned) {
        if (!$process.HasExited) { & taskkill.exe /PID $process.Id /T /F | Out-Null }
        $process.Dispose()
    }
    $adminKey = $null; $webKey = $null
}
