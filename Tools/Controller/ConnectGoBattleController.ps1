param(
    [Parameter(Mandatory=$true)][ValidatePattern('^[a-zA-Z0-9_.-]+@[a-zA-Z0-9_.-]+$')][string]$SshHost,
    [Parameter(Mandatory=$true)][string]$IdentityFile,
    [Parameter(Mandatory=$true)][string]$KnownHostsFile,
    [ValidateRange(1,65535)][int]$LocalPort=42816,
    [ValidateRange(1,65535)][int]$RemotePort=42816,
    [string]$Controller=(Join-Path $PSScriptRoot '../../GoBattle/bin/controller/GoBattleController.exe')
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$token=$env:HK_LOBBY_ADMIN_TOKEN
if ($token -cnotmatch '^[0-9a-f]{64}$') { throw 'Set HK_LOBBY_ADMIN_TOKEN to the separate host admin credential.' }
foreach ($path in @($IdentityFile,$KnownHostsFile,$Controller)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {throw 'Required local file does not exist.'}
    if ($path.Contains('"')) {throw 'Quotation marks are not supported in paths.'}
}
$IdentityFile=(Resolve-Path -LiteralPath $IdentityFile).Path
$KnownHostsFile=(Resolve-Path -LiteralPath $KnownHostsFile).Path
$Controller=(Resolve-Path -LiteralPath $Controller).Path
# 既存のローカル転送へ誤接続しないよう、起動前にポート占有を確認する。
$probe=[Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,$LocalPort)
try {$probe.Start()} finally {$probe.Stop()}
function Start-Owned([string]$File,[string[]]$Arguments,[bool]$AdminAccess) {
    $info=[Diagnostics.ProcessStartInfo]::new()
    $info.FileName=$File
    $info.UseShellExecute=$false
    $info.CreateNoWindow=$true
    $info.WindowStyle='Hidden'
    $info.Arguments=($Arguments | ForEach-Object {'"'+$_+'"'}) -join ' '
    $info.EnvironmentVariables.Remove('HK_LOBBY_ADMIN_TOKEN')
    $info.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_TOKEN')
    $info.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_ENDPOINT')
    $info.EnvironmentVariables.Remove('HK_BATTLE_ADMIN_HTTP_HOST')
    $info.EnvironmentVariables.Remove('HK_CONTROLLER_REMOTE_TARGET')
    if ($AdminAccess) {
        $info.EnvironmentVariables['HK_BATTLE_ADMIN_TOKEN']=$token
        $info.EnvironmentVariables['HK_BATTLE_ADMIN_ENDPOINT']='127.0.0.1:'+ $LocalPort
        $info.EnvironmentVariables['HK_BATTLE_ADMIN_HTTP_HOST']='127.0.0.1:'+ $RemotePort
        $info.EnvironmentVariables['HK_CONTROLLER_REMOTE_TARGET']="${SshHost}:$RemotePort"
    }
    return [Diagnostics.Process]::Start($info)
}
$tunnel=$null
$gui=$null
try {
    $ssh=(Get-Command ssh.exe -ErrorAction Stop).Source
    $arguments=@('-N','-T','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes',
        '-o',('UserKnownHostsFile='+$KnownHostsFile),'-o','ExitOnForwardFailure=yes',
        '-o','ConnectTimeout=10','-o','ServerAliveInterval=5','-o','ServerAliveCountMax=2',
        '-i',$IdentityFile,'-L',("127.0.0.1:{0}:127.0.0.1:{1}" -f $LocalPort,$RemotePort),$SshHost)
    $tunnel=Start-Owned $ssh $arguments $false
    $deadline=[DateTime]::UtcNow.AddSeconds(15)
    $isReady=$false
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($tunnel.HasExited) {throw 'SSH tunnel failed: verify pinned host key, key authentication and forwarding permissions.'}
        $client=[Net.Sockets.TcpClient]::new()
        try {$client.Connect('127.0.0.1',$LocalPort);$isReady=$true} catch {} finally {$client.Dispose()}
        if ($isReady) {break}
        Start-Sleep -Milliseconds 100
    }
    if (-not $isReady) {throw 'SSH local forwarding did not become ready.'}
    $gui=Start-Owned $Controller @() $true
    while (-not $gui.WaitForExit(250)) {
        if ($tunnel.HasExited) {throw 'SSH disconnected. Controller values may be stale; close it and reconnect.'}
    }
}
finally {
    # 今回開始したプロセスだけを回収する。既存のSSHやゲームサービスには触れない。
    if ($tunnel) {
        if (-not $tunnel.HasExited) {$tunnel.Kill();$tunnel.WaitForExit()}
        $tunnel.Dispose()
    }
    if ($gui) {$gui.Dispose()}
}
