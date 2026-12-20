param(
    [switch]$Remote,
    [switch]$Local,
    [switch]$Help,
    [switch]$DryRun,
    [string]$SshHost,
    [string]$IdentityFile,
    [string]$KnownHostsFile,
    [string]$Controller,
    [ValidateRange(1,65535)][int]$LocalPort = 42816,
    [ValidateRange(1,65535)][int]$RemotePort = 42816,
    [ValidateSet('Standalone','Lobby')][string]$Mode = 'Standalone',
    [ValidateRange(1,20)][int]$Players = 3,
    [ValidateRange(0,20)][int]$ClientCount = 3,
    [string]$Map = 'Data/Maps/CopperYardWide.hkmap',
    [ValidateRange(1,65535)][int]$BattlePort = 42115,
    [ValidateRange(1,65535)][int]$AdminPort = 42180,
    [ValidateRange(1,65535)][int]$LobbyPort = 42181,
    [switch]$CheckOnly

)
$ErrorActionPreference = 'Stop'
if ($Help) {
    Write-Host @"
Remote Ubuntu management (default; no local server or clients):
  .\GoBattle\ControllerLauncher.ps1 -SshHost user@host -IdentityFile "C:\path\key" -KnownHostsFile "C:\path\known_hosts"
  Optional: -LocalPort 42816 -RemotePort 42816 -DryRun
  -Controller "path\GoBattleController.exe" selects a remote GUI build (default: GoBattle/bin/controller).
  Set HK_LOBBY_ADMIN_TOKEN in the launching process environment, never as an argument.
  SSH host keys must already be pinned. No credentials or settings are saved.

Local test (explicit opt-in):
  .\GoBattle\ControllerLauncher.ps1 -Local -Mode Standalone -Players 3 -ClientCount 3
  Optional: -Mode Lobby -Map path -BattlePort 42115 -AdminPort 42180 -LobbyPort 42181
  -CheckOnly performs local file/port preflight without starting processes.

-DryRun prints routing/ports only; it does not validate files, credentials or connectivity.
-Remote remains an optional alias for the default. -Local and -Remote cannot be combined.
"@
    return
}
if ($Local -and $Remote) { throw 'Choose -Local or -Remote, not both. Use -Help for examples.' }
if (-not $Local) {
    foreach ($name in @('Mode','Players','ClientCount','Map','BattlePort','AdminPort','LobbyPort','CheckOnly')) {
        if ($PSBoundParameters.ContainsKey($name)) {
            throw "-$name is for local tests only: add -Local. Remote ports use -LocalPort/-RemotePort; use -DryRun for a remote launch plan."
        }
    }
    foreach ($name in @('SshHost','IdentityFile','KnownHostsFile')) {
        if ([string]::IsNullOrWhiteSpace((Get-Variable -Name $name -ValueOnly))) {
            throw 'Remote is the default. Supply -SshHost user@host -IdentityFile "path" -KnownHostsFile "path" and HK_LOBBY_ADMIN_TOKEN in the process environment. Use -Help for examples, or -Local for a local test. No processes started.'
        }
    }
    if ($SshHost -notmatch '^[a-zA-Z0-9_.-]+@[a-zA-Z0-9_.-]+$') { throw 'SshHost must be user@host.' }
    if ($PSBoundParameters.ContainsKey('Controller') -and [string]::IsNullOrWhiteSpace($Controller)) { throw 'Controller must name a GUI executable.' }
    if ($DryRun) {
        if ($Controller) { Write-Host "Remote GUI override: $Controller" }
        Write-Host "Remote launch plan: SSH $SshHost; loopback 127.0.0.1:$LocalPort -> remote 127.0.0.1:$RemotePort. No processes started; no connectivity or credential checks performed."
        return
    }
    # Display metadata only. Authentication and HTTP routing remain unchanged.
    $previousRemoteTarget = $env:HK_CONTROLLER_REMOTE_TARGET
    try {
        $env:HK_CONTROLLER_REMOTE_TARGET = "${SshHost}:$RemotePort"
        $connectorArguments = @{ SshHost=$SshHost; IdentityFile=$IdentityFile; KnownHostsFile=$KnownHostsFile; LocalPort=$LocalPort; RemotePort=$RemotePort }
        if ($PSBoundParameters.ContainsKey('Controller')) {
            $connectorArguments.Controller = $Controller
        }
        & (Join-Path $PSScriptRoot '../Tools/Controller/ConnectGoBattleController.ps1') @connectorArguments
    }
    finally { $env:HK_CONTROLLER_REMOTE_TARGET = $previousRemoteTarget }
    return
}
foreach ($name in @('SshHost','IdentityFile','KnownHostsFile','LocalPort','RemotePort','Controller')) {
    if ($PSBoundParameters.ContainsKey($name)) { throw "-$name is for remote management only. Remove -Local or remove the remote argument." }
}
if ($DryRun) {
    Write-Host "Local test launch plan: Mode=$Mode Players=$Players ClientCount=$ClientCount UDP=127.0.0.1:$BattlePort Admin=127.0.0.1:$AdminPort Lobby=127.0.0.1:$LobbyPort. No processes started; no preflight checks performed."
    return
}
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
if ($ClientCount -gt $Players) { throw 'ClientCount must not exceed Players.' }
if ($AdminPort -eq $LobbyPort) { throw 'AdminPort and LobbyPort must differ.' }
$server = Join-Path $PSScriptRoot 'bin\controller\gobattle.exe'
$controller = Join-Path $PSScriptRoot 'bin\controller\GoBattleController.exe'
$client = Join-Path $PSScriptRoot 'bin\controller-client\HKClient.exe'
$lobby = Join-Path $PSScriptRoot 'bin\local-lobby\hklobby.exe'
$config = Join-Path $PSScriptRoot 'settings.local.json'
if (-not [IO.File]::Exists($config)) { $config = Join-Path $PSScriptRoot 'settings.example.json' }
if ($Map -eq '') { $Map = 'Data/Maps/Default.hkmap' }
$mapPath = $Map
if (-not [IO.Path]::IsPathRooted($mapPath)) { $mapPath = Join-Path $root $mapPath }
$mapPath = [IO.Path]::GetFullPath($mapPath)
foreach ($file in @($server,$controller,$config,$mapPath)) {
    if (-not [IO.File]::Exists($file)) { throw "Missing file: $file" }
}
if ($ClientCount -gt 0) {
    if (-not [IO.File]::Exists($client)) { throw "Missing client: $client" }
}
if ($Mode -eq 'Lobby') {
    if (-not [IO.File]::Exists($lobby)) { throw "Missing lobby: $lobby" }
}
# 既存プロセスには触れない。検査後に競合した場合も実プロセスのbindが失敗する。
if ($ClientCount -gt 0) {
    $image = [IO.File]::ReadAllBytes($client)
    $pe = [BitConverter]::ToInt32($image,0x3c)
    if ([BitConverter]::ToUInt16($image,$pe + 24 + 68) -ne 2) { throw 'HKClient must be a Windows GUI executable, not a console test.' }
}
$tcpPorts = @($AdminPort)
if ($Mode -eq 'Lobby') { $tcpPorts += $LobbyPort }
foreach ($port in $tcpPorts) {
    $probe = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,$port)
    $probe.ExclusiveAddressUse = $true
    try { $probe.Start() } finally { $probe.Stop() }
}
$probeUdp = [Net.Sockets.UdpClient]::new()
$probeUdp.ExclusiveAddressUse = $true
try { $probeUdp.Client.Bind([Net.IPEndPoint]::new([Net.IPAddress]::Loopback,$BattlePort)) }
finally { $probeUdp.Dispose() }
if ($CheckOnly) { Write-Host 'Preflight PASS: files, GUI client, loopback ports. No processes started.'; return }

# 起動ごとの秘密値はこのPowerShellと必要な子だけに渡す。JSON・ログ・引数には入れない。
$bytes = New-Object byte[] 32
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
$token = [BitConverter]::ToString($bytes).Replace('-','').ToLowerInvariant()
$endpoint = "127.0.0.1:$AdminPort"
$ownedProcesses = [Collections.Generic.List[Diagnostics.Process]]::new()
function Start-ControlProcess([string]$File,[string[]]$Arguments,[string]$WorkingDirectory = $root,[switch]$AdminAccess) {
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $File
    $start.WorkingDirectory = $WorkingDirectory
    $start.UseShellExecute = $false
    $start.WindowStyle = 'Hidden'
    $start.CreateNoWindow = $true
    foreach ($argument in $Arguments) {
        if ($argument.Contains('"')) { throw 'Quotation marks are not permitted in paths.' }
    }
    $start.Arguments = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $start.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_TOKEN')
    $start.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_ENDPOINT')
    $start.EnvironmentVariables.Remove('HK_CONTROLLER_REMOTE_TARGET')
    $start.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_HTTP_HOST')
    if ($AdminAccess) {
        $start.EnvironmentVariables['HK_BATTLE_ADMIN_TOKEN'] = $token
        $start.EnvironmentVariables['HK_BATTLE_ADMIN_ENDPOINT'] = $endpoint
    }
    $process = [Diagnostics.Process]::Start($start)
    $null = $process.Handle
    $ownedProcesses.Add($process)
    # 秘密や引数を残さず、今回開始したプロセスの同一性だけをcleanup用に記録する。
    $identity = [ordered]@{ pid=$process.Id; parent_pid=$PID; path=$File; created_utc=$process.StartTime.ToUniversalTime().ToString('o') }
    Add-Content -LiteralPath (Join-Path $run 'owned-processes.jsonl') -Value ($identity | ConvertTo-Json -Compress) -Encoding UTF8
    return $process
}
$run = Join-Path $PSScriptRoot ('controller-runs\' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss') + '-' + [Guid]::NewGuid().ToString('N').Substring(0,8))
New-Item -ItemType Directory -Path $run | Out-Null
# ゲームとImGuiの保存先を分離する。元のプロフィール・画面配置へ書き戻させない。
$clientRoot = $run
# DataPathResolverはexeの隣のDataを優先するため、通常clientも専用Dataと同じ場所へ置く。
if ($ClientCount -gt 0) {
    Copy-Item -LiteralPath $client -Destination (Join-Path $clientRoot 'HKClient.exe')
    $client = Join-Path $clientRoot 'HKClient.exe'
}
$drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($clientRoot))
if ($drive.AvailableFreeSpace -lt 1000000000) { throw 'Need 1 GB free for isolated development assets.' }
New-Item -ItemType Directory -Path (Join-Path $clientRoot 'Data\Settings') | Out-Null
foreach ($folder in @('Maps','Models','Shaders','Sounds','UI')) {
    Copy-Item -LiteralPath (Join-Path $root "Data\$folder") -Destination (Join-Path $clientRoot 'Data') -Recurse
}
Copy-Item -LiteralPath (Join-Path $root 'Data\Settings\PlayerBody.hksettings') -Destination (Join-Path $clientRoot 'Data\Settings')
$utf8 = [Text.UTF8Encoding]::new($false)
[IO.File]::WriteAllText((Join-Path $clientRoot 'Data\Settings\ClientSettings.hksettings'), "HKCLIENT_SETTINGS 2`nselect_profile 2`nprofile 2`nlobby_url `"tcp://127.0.0.1:$LobbyPort`"`nserver_address `"127.0.0.1`"`nserver_port $BattlePort`nend_profile`n", $utf8)
[IO.File]::WriteAllText((Join-Path $clientRoot 'Data\Settings\ClientProfile.hkprofile'), "HKCLIENT_PROFILE 1`nuser_id `"$([Guid]::NewGuid())`"`nuser_name `"ControllerTest`"`n", $utf8)
try {
$worker = @("-config=$config","-map=$mapPath","-admin-listen=$endpoint","-log-file=$(Join-Path $run 'worker.log')")
if ($Mode -eq 'Standalone') {
    $owner = Start-ControlProcess $server (@("-listen=127.0.0.1:$BattlePort","-auto-start=$Players","-max-players=$Players") + $worker) -AdminAccess
}
else {
    # 一つのworkerだけに限定し、固定管理ポートが別workerを指す構成を作らない。
    $arguments = @('-listen=',"-tcp-listen=127.0.0.1:$LobbyPort","-worker=$server","-worker-dir=$root",
        '-advertise-host=127.0.0.1',"-base-port=$BattlePort",'-workers=1',"-capacity=$Players","-threshold=$Players",
        "-chat-log=$(Join-Path $run 'chat.jsonl')",'-worker-arg=--lobby-managed','-worker-arg=--port={port}',
        '-worker-arg=-map-catalog=Data/Maps/server-catalog.json','-worker-arg=-max-players=100','-tcp-max-connections-per-ip=100')
    foreach ($argument in $worker) { $arguments += '-worker-arg=' + $argument }
    $owner = Start-ControlProcess $lobby $arguments -AdminAccess
}
# 起動失敗を成功表示しない。managedはReady前にはworkerがないためロビーTCPを確認する。
$ready = $false
$deadline = [DateTime]::UtcNow.AddSeconds(10)
while ([DateTime]::UtcNow -lt $deadline) {
    $owner.Refresh()
    if ($owner.HasExited) { throw 'Server/lobby failed to start. See its console and controller-runs logs.' }
    $tcp = [Net.Sockets.TcpClient]::new()
    try {
        $port = $AdminPort
        if ($Mode -eq 'Lobby') { $port = $LobbyPort }
        if ($Mode -eq 'Lobby') { $tcp.Connect('127.0.0.1',$port) }
        if ($Mode -eq 'Standalone') {
            # bindだけで成功にしない。認証済みの固定更新応答とゲーム待受まで確認する。
            $request = [Net.WebRequest]::Create("http://$endpoint/v1/state")
            $request.Proxy = $null
            $request.Timeout = 1000
            $request.Headers['Authorization'] = 'Bearer ' + $token
            $response = $null
            $reader = $null
            try {
                $response = $request.GetResponse()
                $reader = [IO.StreamReader]::new($response.GetResponseStream())
                $state = $reader.ReadToEnd() | ConvertFrom-Json
                if ($state.mode -ne 'standalone') { throw 'Unexpected server mode.' }
                if ($state.udp -ne "127.0.0.1:$BattlePort") { throw 'Unexpected battle endpoint.' }
                if ($state.instance_id -notmatch '\A[0-9a-f]{32}\z') { throw 'Invalid server identity.' }
            }
            finally {
                if ($null -ne $reader) { $reader.Dispose() }
                if ($null -ne $response) { $response.Dispose() }
            }
        }
        $ready = $true
        break
    }
    catch { Start-Sleep -Milliseconds 100 }
    finally { $tcp.Dispose() }
}
if (-not $ready) { throw 'Startup not confirmed. No GUI started. Inspect the owned server console.' }
for ($index=0;$index -lt $ClientCount;$index++) {
    $arguments = @("--map=$mapPath",'--go-battle', '--server=127.0.0.1',"--port=$BattlePort")
    if ($Mode -eq 'Standalone') { $arguments += '--scenario=connect-rtt' }
    else { $arguments += "--lobby-url=tcp://127.0.0.1:$LobbyPort" }
    Start-ControlProcess -File $client -Arguments $arguments -WorkingDirectory $clientRoot | Out-Null
}
$gui = Start-ControlProcess -File $controller -Arguments @() -WorkingDirectory $clientRoot -AdminAccess

} catch {
    foreach ($process in $ownedProcesses) {
        if (!$process.HasExited) { $process.Kill() }
        $process.WaitForExit()
        $process.Dispose()
    }
    $token = $null
    throw
}
Write-Host "Runtime settings only. Mode=$Mode UDP=127.0.0.1:$BattlePort Admin=$endpoint"
Write-Host 'Lobby mode: Play -> Ready in all clients, then reconnect the controller.'
if ($Mode -eq 'Lobby') { Write-Host 'Only the lobby listener is ready now. The worker/admin endpoint starts after Ready.' }
Write-Host "Owned $Mode PID=$($owner.Id). Closing the controller or launcher keeps it running."
Write-Host 'This launcher retains the temporary credential in memory. C=reopen controller, Q=close launcher (server continues).'
try {
    while ($true) {
        $choice = Read-Host 'C / Q'
        if ($choice -eq 'Q') { break }
        if ($choice -eq 'C') {
            $owner.Refresh()
            if ($owner.HasExited) { Write-Host 'Owner exited. Start a new session.'; break }
            $gui.Refresh()
            if (-not $gui.HasExited) { Write-Host 'Controller is already open.'; continue }
            $gui = Start-ControlProcess -File $controller -Arguments @() -WorkingDirectory $clientRoot -AdminAccess
        }
    }
}
finally { $token = $null; [Array]::Clear($bytes,0,$bytes.Length) }

