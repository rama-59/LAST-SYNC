param([switch]$Controller, [switch]$NoClients, [int]$RunSeconds = 0)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$owned = [Collections.Generic.List[Diagnostics.Process]]::new()
$run = $null

function Start-Owned([string]$Relative, [string[]]$Arguments, [switch]$Admin) {
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = Join-Path $root $Relative
    $start.WorkingDirectory = $root
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = 'Hidden'
    # These arguments come from validated settings and our own relative paths.
    $start.Arguments = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $start.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_TOKEN')
    $start.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_ENDPOINT')
    if ($Admin) {
        $start.EnvironmentVariables['HK_BATTLE_ADMIN_TOKEN'] = $script:token
        $start.EnvironmentVariables['HK_BATTLE_ADMIN_ENDPOINT'] = "127.0.0.1:$($script:config.admin_port)"
    }
    $process = [Diagnostics.Process]::Start($start)
    $null = $process.Handle
    $owned.Add($process)
    return $process
}

try {
    $script:config = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'PortableSettings.json') -Raw | ConvertFrom-Json
    foreach ($key in @('players', 'ready_players', 'clients', 'lobby_port', 'battle_port', 'admin_port')) {
        $value = $config.$key
        if ($value -isnot [int]) { throw "$key must be an integer." }
        if ($value -lt 1) { throw "$key must be positive." }
    }
    if ($config.players -gt 100) { throw 'GoBattle supports at most 100 players.' }
    if ($config.ready_players -gt $config.players) { throw 'ready_players exceeds players.' }
    if ($config.clients -gt $config.players) { throw 'clients exceeds players.' }
    foreach ($key in @('lobby_port', 'battle_port', 'admin_port')) {
        if ($config.$key -gt 65535) { throw "$key exceeds 65535." }
    }
    if ($config.lobby_port -eq $config.admin_port) { throw 'Lobby and admin TCP ports must differ.' }
    if ($config.map -notmatch '^Data[\\/]Maps[\\/][A-Za-z0-9_-]+\.hkmap$') { throw 'map must name a file under Data/Maps.' }
    $map = Join-Path $root $config.map
    if (!(Test-Path -LiteralPath $map -PathType Leaf)) { throw "Missing map: $map" }
    foreach ($port in @($config.lobby_port, $config.admin_port)) {
        $probe = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, $port)
        $probe.ExclusiveAddressUse = $true
        try { $probe.Start() } finally { $probe.Stop() }
    }
    $probe = [Net.Sockets.UdpClient]::new()
    $probe.ExclusiveAddressUse = $true
    try { $probe.Client.Bind([Net.IPEndPoint]::new([Net.IPAddress]::Loopback, $config.battle_port)) }
    finally { $probe.Dispose() }

    $runRelative = 'GoBattle/launcher-runs/portable-' + [Guid]::NewGuid().ToString('N')
    $run = Join-Path $root $runRelative
    [IO.Directory]::CreateDirectory($run) | Out-Null
    $settings = Join-Path $PSScriptRoot 'settings.local.json'
    if (!(Test-Path -LiteralPath $settings)) { $settings = Join-Path $PSScriptRoot 'settings.example.json' }
    Copy-Item -LiteralPath $settings -Destination (Join-Path $run 'settings.json')
    Copy-Item -LiteralPath $map -Destination (Join-Path $run 'map.hkmap')
    $random = [Security.Cryptography.RandomNumberGenerator]::Create()
    $bytes = New-Object byte[] 32
    $random.GetBytes($bytes)
    $random.Dispose()
    $script:token = ([BitConverter]::ToString($bytes)).Replace('-', '').ToLowerInvariant()
    $server = 'GoBattle/bin/settings/gobattle-windows-amd64.exe'
    $check = Start-Owned $server @('-listen=127.0.0.1:0', '-duration=100ms', "-max-players=$($config.players)", "-config=$runRelative/settings.json", "-map=$runRelative/map.hkmap")
    if (!$check.WaitForExit(10000)) { throw 'Server configuration validation timed out.' }
    if ($check.ExitCode -ne 0) { throw 'Server configuration validation failed.' }

    $worker = @('--lobby-managed', '--port={port}', '-max-players=100', '-map-catalog=Data/Maps/server-catalog.json', "-config=$runRelative/settings.json", "-map=$runRelative/map.hkmap", "-log-file=$runRelative/worker.log", "-admin-listen=127.0.0.1:$($config.admin_port)")
    $arguments = @('-listen=', "-tcp-listen=127.0.0.1:$($config.lobby_port)", "-chat-log=$runRelative/chat.jsonl", "-worker=$server", "-worker-dir=$root", '-advertise-host=127.0.0.1', "-base-port=$($config.battle_port)", '-workers=1', '-tcp-max-connections-per-ip=100', "-capacity=$($config.players)", "-threshold=$($config.ready_players)")
    $arguments += '-replay-dir=GoBattle/lobby-replays'
    foreach ($argument in $worker) { $arguments += '-worker-arg=' + $argument }
    $lobby = Start-Owned 'GoBattle/bin/local-lobby/hklobby.exe' $arguments -Admin
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    do {
        if ($lobby.HasExited) { throw 'Lobby exited before becoming ready.' }
        $ready = $false
        $connection = [Net.Sockets.TcpClient]::new()
        try { $connection.Connect('127.0.0.1', $config.lobby_port); $ready = $true } catch { Start-Sleep -Milliseconds 100 }
        finally { $connection.Dispose() }
    } while (!$ready -and [DateTime]::UtcNow -lt $deadline)
    if (!$ready) { throw 'Lobby readiness timeout.' }
    if (!$NoClients) {
        for ($index = 0; $index -lt $config.clients; $index++) {
            $clientArgs = @('--go-battle', "--lobby-url=tcp://127.0.0.1:$($config.lobby_port)", '--server=127.0.0.1', "--port=$($config.battle_port)", "--map=$runRelative/map.hkmap")
            if ($index -gt 0) { $clientArgs += '--guest' }
            $null = Start-Owned 'GoBattle/bin/f3-focus-gui/HKClient.exe' $clientArgs
        }
    }
    if ($Controller) { $null = Start-Owned 'GoBattle/bin/controller/GoBattleController.exe' @() -Admin }
    Write-Host "Ready: Play -> select match -> Ready. Legacy FFA starts with $($config.ready_players) clients."
    Write-Host "Logs: $run"
    Write-Host 'Admin GUI connects after all players are Ready and the battle worker starts.'
    if ($RunSeconds -gt 0) { Start-Sleep -Seconds $RunSeconds }
    else { $null = Read-Host 'Press ENTER here to stop this session (or use Ctrl+C)' }
}
finally {
    $cleanupErrors = @()
    # Reverse order closes our clients and controller before their lobby. Its pipe EOF stops GoBattle.
    for ($index = $owned.Count - 1; $index -ge 0; $index--) {
        $process = $owned[$index]
        try {
            if (!$process.HasExited) {
                try { $process.Kill() }
                catch [InvalidOperationException] {
                    if (!$process.HasExited) { throw }
                }
            }
            if (!$process.WaitForExit(10000)) { throw "Process $($process.Id) did not exit." }
        } catch { $cleanupErrors += $_.Exception.Message }
        finally { $process.Dispose() }
    }
    $script:token = $null
    if ($cleanupErrors.Count -gt 0) { throw ($cleanupErrors -join '; ') }
}
