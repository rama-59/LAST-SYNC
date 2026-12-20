# バッチを直接起動・call起動し、実際のstartによる起動数を検証します。
# クライアントの代わりに記録専用EXEを使うため、ゲーム・サーバー・通信は起動しません。
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$fixture = Join-Path $root ('Artifacts/HKClientRuntime/measurements/remote-client-launch-' + [guid]::NewGuid().ToString('N') + '/space in path')
$null = New-Item -ItemType Directory -Path "$fixture/Launchers", "$fixture/x64/Release" -Force
$compiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw "Missing .NET Framework C# compiler: $compiler" }
$source = @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
class ClientLaunchRecorder
{
    // 起動引数[In]と作業ディレクトリをプロセスごとのファイルに保存します。戻り値はありません。
    static void Main(string[] arguments)
    {
        var lines = new List<string>(arguments);
        lines.Insert(0, Environment.CurrentDirectory);
        var directory = Environment.GetEnvironmentVariable("HK_LAUNCH_TEST_RECORDS");
        var path = Path.Combine(directory, Process.GetCurrentProcess().Id + ".txt");
        File.WriteAllLines(path + ".tmp", lines);
        File.Move(path + ".tmp", path);
    }
}
'@
$recorderSource = [IO.Path]::GetFullPath("$fixture/ClientLaunchRecorder.cs")
$recorderExe = [IO.Path]::GetFullPath("$fixture/x64/Release/HKClient.exe")
[IO.File]::WriteAllText($recorderSource, $source, [Text.UTF8Encoding]::new($true))
& $compiler /nologo /target:winexe "/out:$recorderExe" $recorderSource
if ($LASTEXITCODE -ne 0) { throw 'Recorder compilation failed.' }
$launchers = @('WAN_MAIN1.bat', 'WAN_GUEST1.bat', 'WAN_MAIN1_GEST3.bat', 'LAN_MAIN1.bat', 'LAN_GUEST1.bat')
foreach ($launcher in $launchers) {
    # 文字コード・改行・startを置換せず、実ファイルと同じバイト列を使います。
    [IO.File]::Copy("$root/Launchers/$launcher", "$fixture/Launchers/$launcher")
}
$environmentNames = @('HK_CLIENT_EXE', 'HK_LOBBY_URL', 'HK_REMOTE_LOBBY_URL', 'HK_LAN_SERVER', 'HK_LOBBY_ROUTE_HOST', 'HK_LAN_LOBBY_URL', 'HK_LAUNCH_TEST_RECORDS', 'HK_TEST_LAUNCHER')
$savedEnvironment = @{}
foreach ($name in $environmentNames) {
    $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $null, 'Process')
}
$originalCodePage = [regex]::Match((& cmd.exe /d /c chcp | Out-String), '\d+').Value
try {
    foreach ($codePage in @(932, 65001)) {
        foreach ($launcher in $launchers) {
            $count = if ($launcher -eq 'WAN_MAIN1_GEST3.bat') { 4 } else { 1 }
            foreach ($entryMode in @('Direct', 'Call')) {
                $env:HK_LAUNCH_TEST_RECORDS = Join-Path $fixture "$entryMode-$codePage-$launcher"
                $null = New-Item -ItemType Directory -Path $env:HK_LAUNCH_TEST_RECORDS
                $runner = Join-Path $fixture 'RunLauncher.bat'
                $env:HK_TEST_LAUNCHER = "$fixture/Launchers/$launcher"
                $commands = "@echo off`r`ncall `"%HK_TEST_LAUNCHER%`" %*`r`nexit /b %errorlevel%`r`n"
                [IO.File]::WriteAllText($runner, $commands)
                # コードページを親コンソールで設定してから、別のcmdで実ファイルに入ります。
                # callは再解析を行うため、call経由だけではダブルクリック時の回帰を検出できません。
                & cmd.exe /d /c "chcp $codePage >nul"
                $entryPath = if ($entryMode -eq 'Direct') { "$fixture/Launchers/$launcher" } else { $runner }
                # 回帰したときもpauseで待ち続けず、起動数と終了コードを検査します。
                $output = '' | & cmd.exe /d /c "`"$entryPath`"" 2>&1
                $batchExit = $LASTEXITCODE
                $deadline = [DateTime]::UtcNow.AddSeconds(10)
                do {
                    $records = @(Get-ChildItem -LiteralPath $env:HK_LAUNCH_TEST_RECORDS -Filter *.txt)
                    if ($records.Count -ge $count) { break }
                    Start-Sleep -Milliseconds 50
                } while ([DateTime]::UtcNow -lt $deadline)
                if ($batchExit -ne 0 -or $records.Count -ne $count) {
                    throw "$launcher $entryMode CP=$codePage Exit=$batchExit Clients=$($records.Count)`n$($output -join "`n")"
                }
                if (($output -join "`n") -match 'not recognized|Client launch failed') { throw 'Batch reported an execution error.' }
                $tileArguments = @()
                foreach ($record in $records) {
                    $lines = @(Get-Content -LiteralPath $record.FullName)
                    if ([IO.Path]::GetFullPath($lines[0]) -ne [IO.Path]::GetFullPath($fixture)) { throw 'Incorrect client working directory.' }
                    $expected = @('--lobby-url=tls://203.0.113.22:8081')
                    if ($launcher.StartsWith('LAN_')) { $expected += '--lan-host=192.168.0.14' }
                    if ($launcher.EndsWith('_GUEST1.bat')) { $expected += '--guest' }
                    if ($count -eq 4) {
                        $expected += '--review-session'
                        $tile = $lines[-1]
                        if ($tile -notmatch '^--window-tile=[1-4]/4$') { throw 'Missing or invalid window tile.' }
                        $tileArguments += $tile
                        $expected += $tile
                    }
                    if (($lines[1..($lines.Count - 1)] -join '|') -ne ($expected -join '|')) { throw 'Incorrect client arguments.' }
                }
                if ($count -eq 4 -and (($tileArguments | Sort-Object -Unique) -join '|') -ne '--window-tile=1/4|--window-tile=2/4|--window-tile=3/4|--window-tile=4/4') { throw 'Client window slots must be distinct.' }
                # 入力エラー時には一つも起動せず、Usageを表示して終了することも確認します。
                & cmd.exe /d /c "chcp $codePage >nul"
                $output = '' | & cmd.exe /d /c "`"$entryPath`" 0" 2>&1
                if ($LASTEXITCODE -ne 1 -or ($output -join "`n") -notmatch 'Usage:') { throw 'Invalid count must show Usage and fail.' }
                if (@(Get-ChildItem -LiteralPath $env:HK_LAUNCH_TEST_RECORDS -Filter *.txt).Count -ne $count) { throw 'Invalid count launched a client.' }
                Write-Host "PASS: $launcher, $entryMode, inherited CP=$codePage, $count actual starts, arguments, working directory, invalid count."
            }
        }
    }
    Write-Host "Fixture: $fixture"
}
finally {
    foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process') }
    if ($originalCodePage) { & cmd.exe /d /c "chcp $originalCodePage >nul" }
}
