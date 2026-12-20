"""Owned loopback processes only. Record GUI launches rather than opening game windows."""
from pathlib import Path
import json
import os
import shutil
import socket
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
shell = Path(os.environ['SystemRoot'])/'System32/WindowsPowerShell/v1.0/powershell.exe'
bootstrap = r'''
param([string]$Map='', [string]$MaxPlayers='3', [string]$ReadyPlayers='3',
      [string]$ClientCount='3', [string]$LobbyPort, [string]$BattlePort, [switch]$Presentation)
$script:OwnedLobby = $null
function Start-Process {
    param($FilePath, $WorkingDirectory, $ArgumentList, $WindowStyle, [switch]$PassThru,
          $RedirectStandardOutput, $RedirectStandardError)
    $record = @{file=$FilePath; cwd=$WorkingDirectory; arguments=$ArgumentList}
    if ([IO.Path]::GetFileName($FilePath) -eq 'HKClient.exe') {
        $record | ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $PSScriptRoot 'clients.jsonl')
        return
    }
    $options = @{FilePath=$FilePath; WorkingDirectory=$WorkingDirectory; ArgumentList=$ArgumentList;
                 WindowStyle='Hidden'; PassThru=$true}
    if ($RedirectStandardOutput) { $options.RedirectStandardOutput=$RedirectStandardOutput }
    if ($RedirectStandardError) { $options.RedirectStandardError=$RedirectStandardError }
    $process = Microsoft.PowerShell.Management\Start-Process @options
    if ([IO.Path]::GetFileName($FilePath) -eq 'hklobby.exe') { $script:OwnedLobby=$process }
    return $process
}
try {
    . (Join-Path $PSScriptRoot 'GoBattle/LocalLobbyLauncher.ps1') -Map $Map -MaxPlayers $MaxPlayers -ReadyPlayers $ReadyPlayers -ClientCount $ClientCount -LobbyPort $LobbyPort -BattlePort $BattlePort -Presentation:$Presentation
}
finally {
    if ($script:OwnedLobby) {
        if (-not $script:OwnedLobby.HasExited) { $script:OwnedLobby.Kill() }
        if (-not $script:OwnedLobby.WaitForExit(5000)) { throw 'Owned lobby did not stop.' }
        $script:OwnedLobby.Dispose()
    }
}
exit $LASTEXITCODE
'''

def free_port(kind):
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]

artifact_root = root/'Artifacts/GoBattle/measurements'
artifact_root.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix='lobby launcher space ', dir=artifact_root) as temporary:
    work = Path(temporary)
    files = ['GoBattle/LocalLobbyLauncher.ps1', 'GoBattle/settings.example.json',
             'GoBattle/bin/local-lobby/hklobby.exe', 'GoBattle/bin/controller/gobattle.exe',
             'Data/Maps/Default.hkmap', 'Data/Settings/PlayerBody.hksettings']
    files.extend(str(p.relative_to(root)) for p in (root/'Data/Maps').glob('*.hkmap'))
    files.append('Data/Maps/server-catalog.json')
    for name in files:
        destination = work/name
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(root/name, destination)
    gui = work/'x64/Release'
    gui.mkdir(parents=True)
    (gui/'HKClient.exe').touch()
    (work/'test.ps1').write_text(bootstrap, encoding='utf-8-sig')
    config = work/'GoBattle/settings.local.json'
    calls_file = work/'clients.jsonl'

    def launch(expected=0, *, tcp=None, udp=None, extra=()):
        calls_file.unlink(missing_ok=True)
        tcp = tcp or free_port(socket.SOCK_STREAM)
        udp = udp or free_port(socket.SOCK_DGRAM)
        command = [str(shell), '-NoProfile', '-File', str(work/'test.ps1'),
                   '-LobbyPort', str(tcp), '-BattlePort', str(udp), *extra]
        result = subprocess.run(command, cwd=work.parent, capture_output=True, timeout=30,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        assert result.returncode == expected, (result.stdout+result.stderr).decode(errors='replace')
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.bind(('127.0.0.1', tcp))
        calls = [json.loads(line) for line in calls_file.read_text().splitlines()] if calls_file.exists() else []
        if expected == 0:
            assert calls, (result.stdout+result.stderr).decode(errors='replace')
        return calls

    calls = launch()
    assert len(calls) == 3
    assert config.read_bytes() == (work/'GoBattle/settings.example.json').read_bytes()
    assert all('--scenario=connect-rtt' not in c['arguments'] for c in calls)
    assert all(c['cwd'] == str(work) for c in calls)
    assert all(Path(c['file']) == gui/'HKClient.exe' for c in calls)
    assert all(any(a.startswith('--lobby-url=tcp://127.0.0.1:') for a in c['arguments']) for c in calls)
    assert ['--guest' in c['arguments'] for c in calls] == [False, True, True]
    run_map = next(a[6:] for a in calls[0]['arguments'] if a.startswith('--map='))
    lobby_log = (work/run_map).with_name('lobby.log').read_text(encoding='utf-8', errors='replace')
    # The launcher owns the lobby: closing its stdin must take the normal shutdown path, not a kill.
    assert 'GoLobby stdin closed; shutting down' in lobby_log, lobby_log
    assert 'GoLobby stopped' in lobby_log, lobby_log
    print('PASS launcher stopped its lobby through stdin close; ports released', flush=True)
    print('PASS default map, initialize missing config, normal GUI x3 after real lobby bind, spaced root', flush=True)

    # 発表用の4枠だけは通常起動のゲスト指定と併用しない。
    demo = ['-Presentation', '-MaxPlayers', '4', '-ReadyPlayers', '4', '-ClientCount', '4']
    assert launch(1, extra=demo) == []
    bot = Path('Artifacts/GoBattle/bin/lobbybot.exe')
    (work/bot).parent.mkdir(parents=True)
    shutil.copy2(root/bot, work/bot)
    calls = launch(extra=demo)
    assert len(calls) == 4
    for seat, call in enumerate(calls, 1):
        assert call['arguments'][-2:] == ['--review-session', f'--window-tile={seat}/4']
        assert '--guest' not in call['arguments']
    print('PASS presentation: missing bot blocked, 1 main + 3 guest tiles, real lobby shutdown', flush=True)

    selected = b'{"snapshot_interval_ticks":6}'
    config.write_bytes(selected)
    map_file = work/'selected map.hkmap'
    shutil.copy2(work/'Data/Maps/Default.hkmap', map_file)
    calls = launch(extra=['-Map', str(map_file), '-MaxPlayers', '4', '-ReadyPlayers', '2', '-ClientCount', '1'])
    assert len(calls) == 1
    copied_map = next(a[6:] for a in calls[0]['arguments'] if a.startswith('--map='))
    assert copied_map.startswith('Artifacts/GoBattle/traces/')
    assert (work/copied_map).read_bytes() == map_file.read_bytes()
    assert config.read_bytes() == selected
    assert (work/copied_map).with_name('settings.json').read_bytes() == selected
    print('PASS map with spaces, partial config preserved and frozen, independent capacity/Ready/client count', flush=True)

    for bad in ['{"unknown":1}', '{"max_rewind_ms":999}', '{invalid']:
        config.write_text(bad)
        assert launch(1) == []
    config.write_bytes(selected)
    assert launch(1, extra=['-Map', str(work/'missing.hkmap')]) == []
    for args in [('-MaxPlayers','101'), ('-ReadyPlayers','0'), ('-ReadyPlayers','4'),
                 ('-ClientCount','4'), ('-ClientCount','1.5')]:
        assert launch(1, extra=args) == []
    print('PASS invalid config/map/numbers: no lobby GUI launches', flush=True)

    for kind, key in [(socket.SOCK_STREAM, 'tcp'), (socket.SOCK_DGRAM, 'udp')]:
        with socket.socket(socket.AF_INET, kind) as blocker:
            blocker.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            blocker.bind(('127.0.0.1', 0))
            if kind == socket.SOCK_STREAM:
                blocker.listen()
            # Port is occupied by this test only; launch() must not try to rebind it on cleanup.
            port = blocker.getsockname()[1]
            command = [str(shell), '-NoProfile', '-File', str(work/'test.ps1'), '-LobbyPort',
                       str(port if key == 'tcp' else free_port(socket.SOCK_STREAM)), '-BattlePort',
                       str(port if key == 'udp' else free_port(socket.SOCK_DGRAM))]
            calls_file.unlink(missing_ok=True)
            result = subprocess.run(command, capture_output=True, timeout=20, creationflags=subprocess.CREATE_NO_WINDOW)
            assert result.returncode == 1
            assert not calls_file.exists()
    print('PASS occupied TCP/UDP rejected; only owned processes stopped; no game windows opened', flush=True)
