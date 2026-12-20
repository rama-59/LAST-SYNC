param(
    [Parameter(Position = 0)][string]$Map = '',
    [string]$Port = '54000',
    [string]$MaxPlayers = '2',
    [string]$AutoStart = '2',
    [string]$ClientCount = '2',
    [switch]$EditSettings
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$config = Join-Path $PSScriptRoot 'settings.local.json'
$server = $null

function Read-Integer([string]$Value, [int]$Minimum, [int]$Maximum, [string]$Name) {
    # PowerShell の int 変換は小数を丸めるため、先に整数の書式を確認する。
    if ($Value -notmatch '\A[0-9]+\z') {
        throw "$Name must be an integer ($Minimum..$Maximum)."
    }
    $number = 0
    if (-not [int]::TryParse($Value, [ref]$number)) {
        throw "$Name is too large."
    }
    if ($number -lt $Minimum) { throw "$Name must be $Minimum..$Maximum." }
    if ($number -gt $Maximum) { throw "$Name must be $Minimum..$Maximum." }
    return $number
}

function Read-ServerLog([string]$Path) {
    # Go が書込み中でも読めるように、読取り側も共有書込みを許可する。
    $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    $reader = [IO.StreamReader]::new($stream)
    try { return $reader.ReadToEnd() }
    finally { $reader.Dispose() }
}

try {
    $listenPort = Read-Integer $Port 1 65535 'PORT'
    $maximumPlayers = Read-Integer $MaxPlayers 1 20 'MAX_PLAYERS'
    $startCount = Read-Integer $AutoStart 0 $maximumPlayers 'AUTO_START'
    $clients = Read-Integer $ClientCount 1 $maximumPlayers 'CLIENT_COUNT'
    # 初回だけ作る。確認後に他の処理が作成した場合も上書きしない。
    if (-not [IO.File]::Exists($config)) {
        [IO.File]::Copy((Join-Path $PSScriptRoot 'settings.example.json'), $config, $false)
    }
    if ($EditSettings) {
        Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $config + '"')
        Write-Host 'Save the JSON, then restart the server to apply it.'
        exit 0
    }

    $serverExe = Join-Path $PSScriptRoot 'bin\settings\gobattle-windows-amd64.exe'
    $clientExe = Join-Path $PSScriptRoot 'bin\f3-focus-gui\HKClient.exe'
    foreach ($required in @($serverExe, $clientExe)) {
        if (-not [IO.File]::Exists($required)) { throw "Missing file: $required" }
    }

    # 毎回別ログにして、以前の起動成功を今回の成功と誤認しない。
    $runRelative = 'GoBattle/launcher-runs/' + [Guid]::NewGuid().ToString('N')
    $run = Join-Path $root $runRelative
    [IO.Directory]::CreateDirectory($run) | Out-Null
    $mapArgument = 'Data/Maps/Default.hkmap'
    if ($Map -ne '') {
        $sourceMap = (Resolve-Path -LiteralPath $Map).ProviderPath
        # C++ の CLI は空白で区切るため、明示指定は同じ内容を空白なしの相対パスへ置く。
        $mapArgument = "$runRelative/map.hkmap"
        [IO.File]::Copy($sourceMap, (Join-Path $root $mapArgument), $false)
    }
    $log = Join-Path $run 'server.log'
    $serverArgs = @("-listen=127.0.0.1:$listenPort", "-max-players=$maximumPlayers", "-auto-start=$startCount",
        '-config=GoBattle/settings.local.json', "-map=$mapArgument", "-log-file=$runRelative/server.log")
    # サーバー窓は利用者が Ctrl+C で停止する。既存プロセスは探さず、終了もしない。
    $server = Start-Process -FilePath $serverExe -WorkingDirectory $root -ArgumentList $serverArgs -WindowStyle Hidden -PassThru
    [IO.File]::WriteAllText((Join-Path $run 'server.pid'), [string]$server.Id)
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    $ready = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $server.Refresh()
        if ($server.HasExited) { throw "Server exited before readiness. See $log" }
        if ([IO.File]::Exists($log)) {
            # この起動行は設定・マップ検証と UDP bind に成功した後だけ出力される。
            $text = Read-ServerLog $log
            $prefix = "GoBattle development UDP=127.0.0.1:$listenPort "
            if ($text.StartsWith($prefix, [StringComparison]::Ordinal)) { $ready = $true; break }
        }
        Start-Sleep -Milliseconds 100
    }
    if (-not $ready) { throw "Startup timed out. Check the server window and $log. No clients started." }
    $server.Refresh()
    if ($server.HasExited) { throw "Server stopped before clients could start. See $log" }

    $clientArgs = @('--scenario=connect-rtt', '--go-battle', '--server=127.0.0.1', "--port=$listenPort", "--map=$mapArgument")
    for ($index = 0; $index -lt $clients; $index++) {
        $seatArgs = $clientArgs
        if ($index -gt 0) { $seatArgs += '--guest' }
        Start-Process -FilePath $clientExe -WorkingDirectory $root -ArgumentList $seatArgs
    }
    Write-Host "Started server (capacity=$maximumPlayers, auto-start=$startCount) and $clients clients. Log: $log"
    Write-Host "Stop this server with: Stop-Process -Id $($server.Id). Then close the game windows."
    exit 0
}
catch {
    Write-Host $_.Exception.Message -ForegroundColor Red
    if ($log) {
        if ([IO.File]::Exists($log)) { Write-Host (Read-ServerLog $log) }
    }
    if ($server -and -not $server.HasExited) { $server.Kill() }
    exit 1
}
