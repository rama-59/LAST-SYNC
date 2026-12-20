# 接続先の上書きとPC内版の起動経路を、ゲームやサーバーに接続せず検証する。
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$fixture = Join-Path $root ('Artifacts/GoBattle/measurements/launcher-routing-' + [guid]::NewGuid().ToString('N') + '/space in path')
$null = New-Item -ItemType Directory -Path "$fixture/Launchers", "$fixture/GoBattle", "$fixture/x64/Release" -Force

# 条件が成立しない場合は検証を停止する。
function Assert($Condition, $Message) { if (!$Condition) { throw $Message } }

$expected = @('LAN_MAIN1.bat','LAN_GUEST1.bat','LAN_MAIN1_GEST3.bat','WAN_MAIN1.bat','WAN_GUEST1.bat','WAN_MAIN1_GEST3.bat')
$actual = @(Get-ChildItem "$root/Launchers" -Filter *.bat -Recurse | ForEach-Object Name)
Assert (!(Compare-Object $expected $actual)) 'Expected exactly six launchers.'
[IO.File]::WriteAllText("$fixture/x64/Release/HKClient.exe", 'record only')
$record = "`r`n:Record`r`necho %*>>`"%LAUNCHER_TEST_LOG%`"`r`nexit /b 0`r`n"
$names = @('HK_CLIENT_EXE', 'HK_LOBBY_URL', 'HK_REMOTE_LOBBY_URL', 'HK_LAN_SERVER', 'HK_LAN_LOBBY_URL', 'LAUNCHER_TEST_LOG')
$saved = @{}
foreach ($name in $names) { $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
try {
    $env:HK_CLIENT_EXE = ''
    $env:HK_LOBBY_URL = 'tls://fallback.test:8081'
    $env:HK_REMOTE_LOBBY_URL = 'tls://remote.test:8443'
    $env:HK_LAN_LOBBY_URL = 'tls://lan.test:9443'
    $env:HK_LAN_SERVER = '192.168.0.20'
    foreach ($launcher in $expected) {
        $source = [IO.File]::ReadAllText("$root/Launchers/$launcher")
        Assert ($source -notmatch '[^\x00-\x7f]|(?<!\r)\n') "Use ASCII and CRLF in $launcher"
        $local = $launcher -eq 'LAN_MAIN1_GEST3.bat'
        if ($local) {
            # 実バッチの相対パスを検証し、ロビー起動の代わりに渡された引数だけを記録する。
            [IO.File]::WriteAllText("$fixture/GoBattle/LocalLobbyLauncher.ps1", '[IO.File]::WriteAllText($env:LAUNCHER_TEST_LOG, ($args -join " "))')
        } else {
            Assert (!$source.Contains('LocalLobbyLauncher')) "Unexpected server launch from $launcher"
            $source = $source.Replace('start "" /D', 'call :Record /D') + $record
        }
        [IO.File]::WriteAllText("$fixture/Launchers/$launcher", $source)
        $env:LAUNCHER_TEST_LOG = "$fixture/$launcher.log"
        $null = '' | & cmd.exe /d /c "`"$fixture/Launchers/$launcher`""
        Assert ($LASTEXITCODE -eq 0) "Failed to start $launcher"
        $lines = @(Get-Content -LiteralPath $env:LAUNCHER_TEST_LOG)
        if ($local) {
            Assert ($lines.Count -eq 1 -and $lines[0] -eq '-Presentation -MaxPlayers 4 -ReadyPlayers 4 -ClientCount 4') 'Unexpected local presentation settings.'
            continue
        }
        $count = if ($launcher -eq 'WAN_MAIN1_GEST3.bat') { 4 } else { 1 }
        Assert ($lines.Count -eq $count) "Wrong count for $launcher"
        foreach ($line in $lines) {
            Assert ($line.Contains('x64\Release\HKClient.exe"')) 'Incorrect executable.'
            if ($launcher.StartsWith('LAN_')) {
                Assert ($line.Contains('--lobby-url=tls://lan.test:9443') -and $line.Contains('--lan-host=192.168.0.20')) 'Incorrect LAN routing.'
            } else {
                Assert ($line.Contains('--lobby-url=tls://remote.test:8443') -and !$line.Contains('--lan-host')) 'Incorrect WAN routing.'
            }
        }
    }
    $env:HK_CLIENT_EXE = "$fixture/missing.exe"
    $null = '' | & cmd.exe /d /c "`"$fixture/Launchers/WAN_MAIN1.bat`""
    Assert ($LASTEXITCODE -eq 1) 'Missing client must fail.'
    $tokens = $null; $errors = $null
    $null = [Management.Automation.Language.Parser]::ParseFile("$root/GoBattle/LocalLobbyLauncher.ps1", [ref]$tokens, [ref]$errors)
    Assert ($errors.Count -eq 0) 'PowerShell parser errors.'
    Write-Host 'PASS: six launchers, LAN/WAN overrides, same-PC presentation, missing client, spaced paths, PowerShell parsing.'
}
finally {
    foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
}
