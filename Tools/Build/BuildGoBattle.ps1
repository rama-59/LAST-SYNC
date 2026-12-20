param(
    [string]$GoExe = 'go',
    [ValidateSet('windows', 'linux')][string]$TargetOS = 'windows'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
# 指定された Go だけを使用する。未導入時に別ツールのビルドへ進まず、必要な指定を案内する。
$goCommand = Get-Command -Name $GoExe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($null -eq $goCommand) {
    throw 'Go was not found. Install Go 1.22+ or pass -GoExe with the full path to go.exe.'
}
$goPath = $goCommand.Source
$savedEnvironment = @{}
foreach ($name in @('GOOS', 'GOARCH', 'CGO_ENABLED')) {
    $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}

Push-Location -LiteralPath $root
$stagingID = [Guid]::NewGuid().ToString('N')
$stagingRoot = Join-Path $root 'Artifacts/GoBattle/bin'
New-Item -ItemType Directory -Path $stagingRoot -Force | Out-Null
$stagedBattle = Join-Path $stagingRoot "hk-gobattle-$stagingID.tmp"
$stagedLobby = Join-Path $stagingRoot "hk-golobby-$stagingID.tmp"
$stagedLoadBot = Join-Path $stagingRoot "hk-loadbot-$stagingID.tmp"
$stagedLobbyBot = Join-Path $stagingRoot "hk-lobbybot-$stagingID.tmp"
try {
    # 配布先は明示した OS の amd64。Windows版ではBotも同じ通信版でビルドします。
    $env:GOOS = $TargetOS
    $env:GOARCH = 'amd64'
    $env:CGO_ENABLED = '0'
    if ($TargetOS -eq 'windows') {
        $battleOutput = Join-Path $root 'GoBattle/bin/controller/gobattle.exe'
        $lobbyOutput = Join-Path $root 'GoBattle/bin/local-lobby/hklobby.exe'
    } else {
        $battleOutput = Join-Path $root 'build-lobby/gobattle-linux-amd64'
        $lobbyOutput = Join-Path $root 'build-lobby/hklobby-linux-amd64'
    }
    foreach ($path in @($battleOutput, $lobbyOutput)) {
        New-Item -ItemType Directory -Path (Split-Path -Parent $path) -Force | Out-Null
    }
    # 両方のコンパイルが成功するまで既存のサーバー実行ファイルを置き換えない。
    & $goPath -C (Join-Path $root 'GoBattle') build -trimpath -o $stagedBattle ./cmd/gobattle
    if ($LASTEXITCODE -ne 0) { throw 'GoBattle build failed.' }
    & $goPath -C (Join-Path $root 'GoLobby') build -trimpath -o $stagedLobby ./cmd/hklobby
    if ($LASTEXITCODE -ne 0) { throw 'GoLobby build failed.' }
    if ($TargetOS -eq 'windows') {
        & $goPath -C (Join-Path $root 'GoBattle') build -trimpath -o $stagedLoadBot ./cmd/loadbot
        if ($LASTEXITCODE -ne 0) { throw 'LoadBot build failed.' }
        & $goPath -C (Join-Path $root 'GoBattle') build -trimpath -o $stagedLobbyBot ./cmd/lobbybot
        if ($LASTEXITCODE -ne 0) { throw 'LobbyBot build failed.' }
    }
    $outputs = @($battleOutput, $lobbyOutput)
    if ($TargetOS -eq 'windows') {
        $settingsDirectory = Join-Path $root 'GoBattle/bin/settings'
        New-Item -ItemType Directory -Path $settingsDirectory -Force | Out-Null
        $outputs += @((Join-Path $settingsDirectory 'gobattle-windows-amd64.exe'),
            (Join-Path $stagingRoot 'loadbot.exe'), (Join-Path $stagingRoot 'lobbybot.exe'))
    }
    # 起動中のBot等で配置が失敗する場合は、サーバーを更新する前に停止します。
    $outputLocks = @()
    try {
        foreach ($output in $outputs) {
            if ([IO.File]::Exists($output)) {
                $outputLocks += [IO.File]::Open($output, 'Open', 'ReadWrite', 'None')
            }
        }
    } finally {
        foreach ($outputLock in $outputLocks) { $outputLock.Dispose() }
    }
    if ($TargetOS -eq 'windows') {
        Copy-Item -LiteralPath $stagedLoadBot -Destination (Join-Path $stagingRoot 'loadbot.exe')
        Copy-Item -LiteralPath $stagedLobbyBot -Destination (Join-Path $stagingRoot 'lobbybot.exe')
    }
    Copy-Item -LiteralPath $stagedBattle -Destination $battleOutput
    Copy-Item -LiteralPath $stagedLobby -Destination $lobbyOutput
    if ($TargetOS -eq 'windows') {
        # 既存の持ち出しスクリプトが参照する出力名にも同じ GoBattle を配置する。
        Copy-Item -LiteralPath $stagedBattle -Destination (Join-Path $settingsDirectory 'gobattle-windows-amd64.exe')
        Write-Host "Built LoadBot/LobbyBot: $stagingRoot"
    }
    Write-Host "Built GoBattle: $battleOutput"
    Write-Host "Built GoLobby: $lobbyOutput"
} finally {
    Remove-Item -LiteralPath $stagedBattle, $stagedLobby, $stagedLoadBot, $stagedLobbyBot -Force -ErrorAction SilentlyContinue
    Pop-Location
    foreach ($name in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
}
