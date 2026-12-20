"""Real Go startup with owned loopback ports; GUI/Notepad calls are recorded, not opened."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import socket
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
shell = Path(os.environ['SystemRoot'])/'System32/WindowsPowerShell/v1.0/powershell.exe'

bootstrap = r'''
param([string]$Map = '', [string]$Port = '27015', [switch]$EditSettings,
      [string]$MaxPlayers = '2', [string]$AutoStart = '2', [string]$ClientCount = '2')
$ErrorActionPreference = 'Stop'
$script:OwnedServer = $null
function Start-Process {
    param($FilePath, $WorkingDirectory, $ArgumentList, $WindowStyle, [switch]$PassThru)
    $record = @{file=$FilePath; cwd=$WorkingDirectory; arguments=$ArgumentList}
    if ([IO.Path]::GetFileName($FilePath) -eq 'HKClient.exe') {
        $record | ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $PSScriptRoot 'clients.jsonl')
        return
    }
    if ($FilePath -eq 'notepad.exe') {
        $record | ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $PSScriptRoot 'editor.json')
        return
    }
    $record | ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $PSScriptRoot 'server-call.json')
    $script:OwnedServer = Microsoft.PowerShell.Management\Start-Process -FilePath $FilePath -WorkingDirectory $WorkingDirectory -ArgumentList $ArgumentList -WindowStyle Hidden -PassThru
    return $script:OwnedServer
}
$options = @{Map=$Map; Port=$Port; EditSettings=$EditSettings;
             MaxPlayers=$MaxPlayers; AutoStart=$AutoStart; ClientCount=$ClientCount}
try {
    . (Join-Path $PSScriptRoot 'GoBattle/LocalLauncher.ps1') @options
}
finally {
    # Keep the process object from this launch; never reopen a potentially reused PID.
    if ($script:OwnedServer) {
        if (-not $script:OwnedServer.HasExited) {
            try { $script:OwnedServer.Kill() }
            catch { if (-not $script:OwnedServer.HasExited) { throw } }
        }
        if (-not $script:OwnedServer.WaitForExit(5000)) { throw 'Owned test server did not exit.' }
        $script:OwnedServer.Dispose()
    }
}
exit $LASTEXITCODE
'''

def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
        assert port != 27015
        return port

with tempfile.TemporaryDirectory(prefix='launcher test ', dir=root/'TestOutput') as temporary:
    work = Path(temporary).resolve()
    assert work.is_relative_to((root/'TestOutput').resolve())
    for folder in ['GoBattle/bin/settings', 'GoBattle/bin/f3-focus-gui', 'Data/Maps', 'Data/Settings', 'Launchers']:
        (work/folder).mkdir(parents=True, exist_ok=True)
    for name in ['GoBattle/LocalLauncher.ps1', 'GoBattle/settings.example.json',
                 'GoBattle/bin/settings/gobattle-windows-amd64.exe',
                 'Data/Maps/Default.hkmap', 'Data/Settings/PlayerBody.hksettings']:
        shutil.copy2(root/name, work/name)
    # These placeholders must never execute: Start-Process records GUI calls above.
    (work/'GoBattle/bin/f3-focus-gui/HKClient.exe').touch()
    (work/'test.ps1').write_text(bootstrap, encoding='utf-8-sig')
    config = work/'GoBattle/settings.local.json'
    clients = work/'clients.jsonl'

    def launch(expected, *, map_path=None, port=None, edit=False, capacity=2, auto_start=2, count=2, bat=False):
        clients.unlink(missing_ok=True)
        chosen_port = port or free_port()
        command = [str(shell), '-NoProfile', '-File', str(work/'test.ps1'), '-Port', str(chosen_port)]
        command += ['-MaxPlayers', str(capacity), '-AutoStart', str(auto_start), '-ClientCount', str(count)]
        if map_path is not None:
            command += ['-Map', str(map_path)]
        if edit:
            command += ['-EditSettings']
        if bat:
            # Only substitute the test wrapper path and editable values; exercise the real bat quoting/cwd.
            batch = (root/'Launchers/StartGoBattle.bat').read_text()
            batch = batch.replace('GoBattle\\LocalLauncher.ps1', 'test.ps1')
            for key, value in [('PORT',chosen_port), ('MAX_PLAYERS',capacity), ('AUTO_START',auto_start), ('CLIENT_COUNT',count)]:
                batch = re.sub(rf'(?m)^set "{key}=[^\r\n]*"$', lambda _: f'set "{key}={value}"', batch)
            # User-edited values stay untouched in the real bat; only this fixture uses defaults.
            batch = re.sub(r'(?m)^set "MAP=[^\r\n]*"$', 'set "MAP="', batch)
            (work/'Launchers/StartGoBattle.bat').write_text(batch, encoding='ascii')
            line = f'call "{work / "Launchers/StartGoBattle.bat"}"'
            if map_path is not None:
                line += f' "{map_path}"'
            # cmd uses its own quote rules; Python's argv quoting would insert literal backslashes.
            command = f'"{os.environ["COMSPEC"]}" /d /s /c "{line}"'
        result = subprocess.run(command, cwd=work.parent, capture_output=True, input=b'\r\n', timeout=25,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        assert result.returncode == expected, result.stdout.decode(errors='replace')+result.stderr.decode(errors='replace')
        return [json.loads(line) for line in clients.read_text().splitlines()] if clients.exists() else []

    calls = launch(0)
    assert ['--guest' in c['arguments'] for c in calls] == [False, True]
    assert len(calls) == 2
    assert config.read_bytes() == (work/'GoBattle/settings.example.json').read_bytes()
    assert all(call['cwd'] == str(work) for call in calls)
    assert all('--map=Data/Maps/Default.hkmap' in call['arguments'] for call in calls)
    print('PASS absent settings initialized; default map; two GUI calls only after real server ready; spaced cwd', flush=True)

    selected = b'{"snapshot_interval_ticks":6}'
    config.write_bytes(selected)
    source = work/'chosen map with spaces.hkmap'
    shutil.copy2(work/'Data/Maps/Default.hkmap', source)
    original_hash = hashlib.sha256(source.read_bytes()).hexdigest()
    calls = launch(0, map_path=source)
    assert config.read_bytes() == selected
    assert len(calls) == 2
    maps = [next(arg[6:] for arg in call['arguments'] if arg.startswith('--map=')) for call in calls]
    server_call = json.loads((work/'server-call.json').read_text())
    assert maps[0] == maps[1]
    assert '-map='+maps[0] in server_call['arguments']
    assert ' ' not in maps[0]
    assert hashlib.sha256((work/maps[0]).read_bytes()).hexdigest() == original_hash
    assert hashlib.sha256(source.read_bytes()).hexdigest() == original_hash
    print('PASS existing settings untouched; explicit spaced map copied unchanged; same map in all three calls', flush=True)

    calls = launch(0, capacity=4, auto_start=3, count=4)
    assert len(calls) == 4
    server_call = json.loads((work/'server-call.json').read_text())
    assert '-max-players=4' in server_call['arguments']
    assert '-auto-start=3' in server_call['arguments']
    assert config.read_bytes() == selected
    for invalid in [dict(capacity=0), dict(capacity=21), dict(auto_start=-1), dict(auto_start=3),
                    dict(count=0), dict(count=21), dict(count=3), dict(count='1.5'),
                    dict(capacity='1e1'), dict(auto_start='abc'), dict(port=65536)]:
        assert launch(1, **invalid) == []
    print('PASS capacity=4, auto-start=3, client count=4 kept separate; invalid counts rejected before launch', flush=True)

    assert len(launch(0, bat=True)) == 2
    assert len(launch(0, bat=True, map_path=source, capacity=4, auto_start=3, count=4)) == 4
    assert launch(1, bat=True, capacity=0) == []
    print('PASS actual cmd/bat forwarding from another cwd with spaces; edited counts and quoted map; invalid value fails', flush=True)

    config.write_text('{"unknown":1}', encoding='utf-8')
    assert launch(1) == []
    assert config.read_text() == '{"unknown":1}'
    print('PASS invalid settings: server failure, zero GUI calls, no overwrite', flush=True)
    config.write_bytes(selected)
    assert launch(1, map_path=work/'missing.hkmap') == []
    source.write_text('not an HKMAP', encoding='utf-8')
    assert launch(1, map_path=source) == []
    print('PASS missing/invalid explicit map: zero GUI calls, no default fallback', flush=True)

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as blocker:
        blocker.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        blocker.bind(('127.0.0.1', 0))
        occupied = blocker.getsockname()[1]
        assert occupied != 27015
        assert launch(1, port=occupied) == []
    print('PASS owned occupied UDP port: server failure, zero GUI calls', flush=True)

    assert launch(0, edit=True) == []
    assert config.read_bytes() == selected
    editor = json.loads((work/'editor.json').read_text())
    assert editor['arguments'] == '"'+str(config)+'"'
    print('PASS edit action targets preserved local settings; no server or GUI launch', flush=True)
    print('PASS only owned short-lived servers terminated; no real GUI opened; user port 27015 untouched', flush=True)
