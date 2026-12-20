"""Prepare a separate moved runtime, then exercise the real bat/helper with owned processes."""
from pathlib import Path
import argparse
import json
import os
import re
import shutil
import socket
import subprocess

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('--package', required=True)
parser.add_argument('--destination', required=True)
parser.add_argument('--mode', choices=['gui', 'headless'], required=True)
args = parser.parse_args()
package = Path(args.package).resolve()
work = Path(args.destination).resolve()
if not work.exists():
    shutil.copytree(package, work)
else:
    assert (work/'portable-test-marker').is_file(), 'Do not modify an unrelated existing folder.'
(work/'portable-test-marker').write_text('Owned relocation test only. Not the clean delivery.')

def port(kind):
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]

tcp, udp = port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM)
if args.mode == 'headless':
    target = work/'GoBattle/server/testdata/Combat.hkmap'
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(root/'GoBattle/server/testdata/Combat.hkmap', target)
    shutil.copy2(root/'GoBattle/bin/settings/GoBattleClient.exe', work/'GoBattle/bin/f3-focus-gui/GoBattleClient.exe')

wrapper = r'''
param([string]$Map, [string]$MaxPlayers, [string]$ReadyPlayers,
      [string]$ClientCount, [string]$LobbyPort, [string]$BattlePort)
$ErrorActionPreference='Stop'
$script:OwnedLobby=$null
$script:OwnedClient=$null
$testMode='MODE'
function Start-Process {
    param($FilePath, $WorkingDirectory, $ArgumentList, $WindowStyle, [switch]$PassThru,
          $RedirectStandardOutput, $RedirectStandardError)
    $isGui = [IO.Path]::GetFileName($FilePath) -eq 'HKClient.exe'
    if ($isGui) {
        if ($testMode -eq 'headless') {
            $FilePath=Join-Path (Split-Path $FilePath) 'GoBattleClient.exe'
            $url=($ArgumentList | Where-Object { $_.StartsWith('--lobby-url=') }).Substring(12)
            $ArgumentList=@('--lobby', $url)
            $RedirectStandardOutput=Join-Path $PSScriptRoot 'headless-result.log'
            $RedirectStandardError=Join-Path $PSScriptRoot 'headless-error.log'
        }
    }
    $options=@{FilePath=$FilePath; WorkingDirectory=$WorkingDirectory; ArgumentList=$ArgumentList; WindowStyle='Hidden'; PassThru=$true}
    if ($isGui) {
        if ($testMode -eq 'gui') { $options.WindowStyle='Normal' }
    }
    if ($RedirectStandardOutput) { $options.RedirectStandardOutput=$RedirectStandardOutput }
    if ($RedirectStandardError) { $options.RedirectStandardError=$RedirectStandardError }
    $p=Microsoft.PowerShell.Management\Start-Process @options
    $null=$p.Handle
    if ($isGui) { $script:OwnedClient=$p; return }
    if ([IO.Path]::GetFileName($FilePath) -eq 'hklobby.exe') { $script:OwnedLobby=$p }
    return $p
}
try {
    . (Join-Path $PSScriptRoot 'GoBattle/LocalLobbyLauncher.ps1') -Map $Map -MaxPlayers $MaxPlayers -ReadyPlayers $ReadyPlayers -ClientCount $ClientCount -LobbyPort $LobbyPort -BattlePort $BattlePort
}
finally {
    try {
        if ($script:OwnedClient) {
            @{client_pid=$script:OwnedClient.Id; lobby_pid=$script:OwnedLobby.Id; tcp=$LobbyPort; udp=$BattlePort; mode=$testMode} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $PSScriptRoot ($testMode+'-session.json'))
            if ($testMode -eq 'headless') {
                if (-not $script:OwnedClient.WaitForExit(360000)) { throw 'Headless full match timed out.' }
                if ($script:OwnedClient.ExitCode -ne 0) { throw 'Headless full match failed. Read logs.' }
            } else {
                $deadline=[DateTime]::UtcNow.AddMinutes(12)
                while ([DateTime]::UtcNow -lt $deadline) {
                    if ($script:OwnedClient.HasExited) { break }
                    if ([IO.File]::Exists((Join-Path $PSScriptRoot 'stop-gui'))) { break }
                    Start-Sleep -Milliseconds 250
                }
            }
        }
    }
    finally {
        foreach ($p in @($script:OwnedClient, $script:OwnedLobby)) {
            if ($p) {
                if (-not $p.HasExited) { $p.Kill() }
                $p.WaitForExit()
                $p.Dispose()
            }
        }
    }
}
exit $LASTEXITCODE
'''.replace('MODE', args.mode)
(work/f'{args.mode}-test.ps1').write_text(wrapper, encoding='utf-8-sig')
batch = (work/'Launchers/StartLocalLobby.bat').read_text()
values = {'MAX_PLAYERS':2 if args.mode == 'headless' else 1,
          'READY_PLAYERS':2 if args.mode == 'headless' else 1, 'CLIENT_COUNT':1,
          'LOBBY_PORT':tcp, 'BATTLE_PORT':udp}
for key, value in values.items():
    batch = re.sub(rf'(?m)^set "{key}=[^\r\n]*"$', lambda _:f'set "{key}={value}"', batch)
if args.mode == 'headless':
    batch = re.sub(r'(?m)^set "MAP=[^\r\n]*"$', 'set "MAP=GoBattle/server/testdata/Combat.hkmap"', batch)
batch = batch.replace('GoBattle\\LocalLobbyLauncher.ps1', f'{args.mode}-test.ps1')
(work/f'Launchers/{args.mode}-test.bat').write_text(batch, encoding='ascii')
command = f'"{os.environ["COMSPEC"]}" /d /s /c "call "{work / "Launchers" / (args.mode+"-test.bat")}""'
print(json.dumps({'work':str(work), 'mode':args.mode, 'tcp':tcp, 'udp':udp}), flush=True)
result = subprocess.run(command, cwd=work.parent, input=b'\r\n', timeout=780)
assert result.returncode == 0, 'Owned portable launcher test failed.'
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
    probe.bind(('127.0.0.1', udp))
print('PASS moved bat, owned client/lobby stopped and UDP worker port released', flush=True)
