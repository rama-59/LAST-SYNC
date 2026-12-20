param(
    [string]$Map = '',
    [string]$MaxPlayers = '3',
    [string]$ReadyPlayers = '3',
    [string]$ClientCount = '3',
    [string]$LobbyPort = '28081',
    [string]$BattlePort = '28015',
    [switch]$Presentation,
    [switch]$DemoBots
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$lobby = $null
$run = $null
$clientProcesses = @()
$exitCode = 0

function Read-Integer([string]$Value, [int]$Minimum, [int]$Maximum, [string]$Name) {
    if ($Value -notmatch '\A[0-9]+\z') { throw "$Name must be an integer." }
    $number = 0
    if (-not [int]::TryParse($Value, [ref]$number)) { throw "$Name is too large." }
    if ($number -lt $Minimum) { throw "$Name must be $Minimum..$Maximum." }
    if ($number -gt $Maximum) { throw "$Name must be $Minimum..$Maximum." }
    return $number
}

function Read-SharedLog([string]$Path) {
    $stream = [IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite')
    $reader = [IO.StreamReader]::new($stream)
    try { return $reader.ReadToEnd() }
    finally { $reader.Dispose() }
}

# 対話コンソールでEnterかQが押されたらtrueを返す。入力がリダイレクトされていればキー停止は使わない。
function Test-StopKey {
    try {
        while ([Console]::KeyAvailable) {
            $key = [Console]::ReadKey($true)
            if ($key.Key -eq 'Enter' -or $key.Key -eq 'Q') { return $true }
        }
    }
    catch { }
    return $false
}

# このランチャーが起動したゲームだけを閉じる。通常の終了を待ち、応答しないものは強制終了する。
function Stop-OwnedClients($Processes) {
    $alive = @($Processes | Where-Object { $_ -and -not $_.HasExited })
    if ($alive.Count -eq 0) { return }
    Write-Host 'Closing game windows...'
    foreach ($process in $alive) { $null = $process.CloseMainWindow() }
    foreach ($process in $alive) {
        if (-not $process.WaitForExit(10000)) {
            Write-Host "Game window $($process.Id) did not close; force-stopping it." -ForegroundColor Yellow
            $process.Kill()
            $process.WaitForExit()
        }
    }
}

# 標準入力を閉じてロビーの通常停止を待つ。ロビーは自分の戦闘ワーカーも停止する。
# 期限内に終わらなければ、このロビーとその子プロセスだけを強制終了してfalseを返す。
function Stop-OwnedLobby([Diagnostics.Process]$Process) {
    if ($Process.HasExited) { return $true }
    $children = @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($Process.Id)" -ErrorAction SilentlyContinue)
    try { $Process.StandardInput.Close() } catch { }
    if ($Process.WaitForExit(15000)) { return $true }
    foreach ($child in $children) {
        try { Stop-Process -Id $child.ProcessId -Force -ErrorAction Stop } catch { }
    }
    try { $Process.Kill() } catch { }
    $Process.WaitForExit()
    return $false
}

try {
    $capacity = Read-Integer $MaxPlayers 1 100 'MAX_PLAYERS'
    $threshold = Read-Integer $ReadyPlayers 1 $capacity 'READY_PLAYERS'
    $clients = Read-Integer $ClientCount 1 $capacity 'CLIENT_COUNT'
    $tcpPort = Read-Integer $LobbyPort 1 65535 'LOBBY_PORT'
    $udpPort = Read-Integer $BattlePort 1 65535 'BATTLE_PORT'
    $lobbyExe = Join-Path $PSScriptRoot 'bin\local-lobby\hklobby.exe'
    $serverExe = Join-Path $PSScriptRoot 'bin\controller\gobattle.exe'
    $botExe = Join-Path $root 'Artifacts\GoBattle\bin\lobbybot.exe'
    if ($Presentation -and $clients -ne 4) { throw 'Presentation requires 4 clients.' }
    $useBots = $Presentation -or $DemoBots
    if ($useBots) {
        # 既存の通常画面は接続先を変更できないため、ゲストだけが開く前に案内する。
        $mainMutex = $null
        if ([Threading.Mutex]::TryOpenExisting('Global\HKFrameWorkV2.HKClient.Main', [ref]$mainMutex)) {
            $mainMutex.Dispose()
            throw '通常クライアントが起動中です。先に終了し、もう一度このバッチを開いてください。'
        }
        if (-not [IO.File]::Exists($botExe)) { throw "Missing file: $botExe. Run Tools/Build/BuildGoBattle.ps1 first." }
    }
    $clientExe = Join-Path $root 'x64\Release\HKClient.exe'
    if (-not [IO.File]::Exists($clientExe)) { $clientExe = Join-Path $root 'HKClient\x64\Release\HKClient.exe' }
    foreach ($file in @($lobbyExe, $serverExe, $clientExe)) {
        if (-not [IO.File]::Exists($file)) { throw "Missing file: $file. Build HKClient Release x64 and run Tools/Build/BuildGoBattle.ps1 first." }
    }

    # 使用中のポートなら既存プロセスには触れず中止する。Readyまでの競合はworkerのbindでも検出する。
    $tcpProbe = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, $tcpPort)
    $tcpProbe.ExclusiveAddressUse = $true
    try { $tcpProbe.Start() } finally { $tcpProbe.Stop() }
    $udpProbe = [Net.Sockets.UdpClient]::new()
    $udpProbe.ExclusiveAddressUse = $true
    try { $udpProbe.Client.Bind([Net.IPEndPoint]::new([Net.IPAddress]::Loopback, $udpPort)) }
    finally { $udpProbe.Dispose() }

    $config = Join-Path $PSScriptRoot 'settings.local.json'
    if (-not [IO.File]::Exists($config)) {
        [IO.File]::Copy((Join-Path $PSScriptRoot 'settings.example.json'), $config, $false)
    }
    $selectedMap = 'Data/Maps/Default.hkmap'
    if ($Map -ne '') { $selectedMap = $Map }
    $sourceMap = (Resolve-Path -LiteralPath $selectedMap).ProviderPath
    $runRelative = 'Artifacts/GoBattle/traces/local-lobby-' + [Guid]::NewGuid().ToString('N')
    $run = Join-Path $root $runRelative
    [IO.Directory]::CreateDirectory($run) | Out-Null
    # C++の引数解析に空白を渡さず、全参加者が同じマップを読む。
    [IO.File]::Copy($sourceMap, (Join-Path $run 'map.hkmap'), $false)
    # 起動後に設定を編集しても、次の試合だけ違う値にならないよう今回の値を固定する。
    [IO.File]::Copy($config, (Join-Path $run 'settings.json'), $false)
    $workerArgs = @('--lobby-managed', '--port={port}', '-max-players=100',
        "-config=$runRelative/settings.json", "-map=$runRelative/map.hkmap",
        "-log-file=$runRelative/worker.log")

    # 検証専用の短命プロセスでGo本体の検証を使う。空きポート0で終了してからロビーを起動する。
    $checkArgs = @('-listen=127.0.0.1:0', '-duration=100ms', '-max-players=100', '-map-catalog=Data/Maps/server-catalog.json',
        "-config=$runRelative/settings.json", "-map=$runRelative/map.hkmap")
    $check = Start-Process -FilePath $serverExe -WorkingDirectory $root -ArgumentList $checkArgs -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $run 'check.log') -RedirectStandardError (Join-Path $run 'check-error.log')
    try {
        # Windows PowerShell 5.1では先にHandleを保持し、短命プロセスの終了コードを確実に取得する。
        $null = $check.Handle
        if (-not $check.WaitForExit(10000)) {
            $check.Kill()
            $check.WaitForExit()
            throw 'Configuration validation timed out. No lobby/clients started.'
        }
        if ($check.ExitCode -ne 0) {
            throw ('Configuration/map validation failed: ' + (Read-SharedLog (Join-Path $run 'check-error.log')))
        }
    }
    finally { $check.Dispose() }

    $lobbyArgs = @('-listen=', "-tcp-listen=127.0.0.1:$tcpPort",
        "-chat-log=$runRelative/chat.jsonl", '-replay-dir=Artifacts/GoBattle/replays', "-worker=$serverExe", "-worker-dir=$root",
        '-advertise-host=127.0.0.1', "-base-port=$udpPort", '-workers=1',
        "-capacity=$capacity", "-threshold=$threshold")
    # 100人戦に参加しないゲストがロビーで待機していてもBotの接続枠を確保する。
    if ($useBots) {
        $lobbyArgs += @("-demo-bot=$botExe", '-tcp-max-connections-per-ip=104',
            '-map-catalog=Data/Maps/server-catalog.json', "-map-policy=$runRelative/map-policy.jsonl")
    } else {
        $lobbyArgs += '-tcp-max-connections-per-ip=100'
        $workerArgs += '-map-catalog=Data/Maps/server-catalog.json'
    }
    foreach ($argument in $workerArgs) { $lobbyArgs += '-worker-arg=' + $argument }
    $log = Join-Path $run 'lobby.log'
    $lobbyArgs += "-log-file=$runRelative/lobby.log"
    $lobbyArgs += '-exit-on-stdin-close'
    # 引数を一つずつ引用し、空白を含む配布先でもGoに一つの引数として渡す。
    $quotedArgs = $lobbyArgs | ForEach-Object { '"' + $_ + '"' }
    # 非表示のプロセスにはCtrl+Cを送れないため、標準入力のパイプを停止の合図にする。
    # このウィンドウが閉じられた場合もOSがパイプを閉じ、ロビーが正しい手順で終了する。
    $startInfo = [Diagnostics.ProcessStartInfo]::new($lobbyExe, ($quotedArgs -join ' '))
    $startInfo.WorkingDirectory = $root
    $startInfo.UseShellExecute = $false
    $startInfo.RedirectStandardInput = $true
    $startInfo.CreateNoWindow = $true
    $lobby = [Diagnostics.Process]::Start($startInfo)
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    $ready = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $lobby.Refresh()
        if ($lobby.HasExited) { throw "Lobby exited. See $log" }
        if ([IO.File]::Exists($log)) {
            if ((Read-SharedLog $log).Contains("GoLobby ready TCP=127.0.0.1:$tcpPort HTTP=")) {
                $ready = $true
                break
            }
        }
        Start-Sleep -Milliseconds 100
    }
    if (-not $ready) { throw "Lobby readiness timeout. See $log" }
    $lobby.Refresh()
    if ($lobby.HasExited) { throw "Lobby stopped. See $log" }
    # scenarioを指定しない通常起動。保存済み接続先は変更せず、Playからこのロビーへ入る。
    $clientArgs = @("--lobby-url=tcp://127.0.0.1:$tcpPort", '--go-battle', '--server=127.0.0.1',
        "--port=$udpPort", "--map=$runRelative/map.hkmap")
    for ($index = 0; $index -lt $clients; $index++) {
        $seatArgs = $clientArgs
        # review-session は表示枠から通常・ゲストを決定する。--guest との併用は不可。
        if ($Presentation) { $seatArgs += @('--review-session', "--window-tile=$($index + 1)/4") }
        elseif ($index -gt 0) { $seatArgs += '--guest' }
        $client = Start-Process -FilePath $clientExe -WorkingDirectory $root -ArgumentList $seatArgs -PassThru
        if ($client) { $clientProcesses += $client }
    }
    if ($Presentation) {
        Write-Host "発表用・このPC内で対戦  |  ロビー 127.0.0.1:$tcpPort  |  戦闘 UDP $udpPort" -ForegroundColor Cyan
        Write-Host '通常1台 + ゲスト3台。各画面で同じ対戦形式を選び「マッチングに参加」を押します。'
        Write-Host '満員ならすぐにマッチング成立。20秒待っても空きがあればBotが入ります。'
        Write-Host 'プレイ中はこの画面を開いたままにしてください。終了はここで Q または Enter を押します。' -ForegroundColor Yellow
    } elseif ($DemoBots) {
        Write-Host 'Local solo play: choose 1v1 and join matchmaking. A bot fills the second seat after 20 seconds.'
        Write-Host 'Close the game to stop the local server, or press Q or Enter in this window.'
    } else {
        Write-Host "Local lobby ready. Play -> select match -> Ready. Legacy FFA: $threshold/$capacity. Clients=$clients."
        Write-Host 'Stop: press Enter in this window, or close all game windows. Keep this window open while playing.'
    }
    Write-Host "Logs: $run"
    $keepOpen = $Presentation -and -not [Console]::IsInputRedirected
    while ($true) {
        $lobby.Refresh()
        if ($lobby.HasExited) {
            Write-Host "Lobby exited by itself. See $log" -ForegroundColor Red
            $exitCode = 1
            break
        }
        if (-not $keepOpen -and @($clientProcesses | Where-Object { -not $_.HasExited }).Count -eq 0) {
            Write-Host 'All game windows closed.'
            break
        }
        if (Test-StopKey) { break }
        Start-Sleep -Milliseconds 200
    }
}
catch {
    Write-Host $_.Exception.Message -ForegroundColor Red
    if ($run) { Write-Host "Logs: $run" }
    $exitCode = 1
}
finally {
    # Ctrl+Cでスクリプトが中断された場合もここを通り、起動したものだけを片付ける。
    try { Stop-OwnedClients $clientProcesses }
    finally {
        if ($lobby) {
            Write-Host 'Stopping lobby...'
            if (Stop-OwnedLobby $lobby) {
                Write-Host 'Lobby and battle server stopped.'
            }
            else {
                Write-Host "Lobby did not stop in time and was force-stopped. See $log" -ForegroundColor Yellow
                $exitCode = 1
            }
        }
    }
}
exit $exitCode
