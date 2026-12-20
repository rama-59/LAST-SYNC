"""Owned GUI check only: isolated Data, fresh loopback server, automatic cleanup on stop/timeout."""
from pathlib import Path
import argparse
import json
import shutil
import socket
import subprocess
import time
import uuid

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('--mode', choices=['direct', 'frontend'], default='direct')
parser.add_argument('--client-binary', default=str(root/'GoBattle/bin/diagnostics-gui/HKClient.exe'))
parser.add_argument('--session-file', default=str(root/'Artifacts/Tests/ClientDiagnostics-gui-session.json'))
args = parser.parse_args()
mode = args.mode
run = root/'TestOutput'/('gui-diagnostics-'+uuid.uuid4().hex)
assert run.resolve().is_relative_to((root/'TestOutput').resolve())
assert not run.exists()
assert shutil.disk_usage(root).free > 1_500_000_000, 'Need 1.5GB free for isolated GUI Data'
run.mkdir()
shutil.copytree(root/'Data', run/'Data')
binary = Path(args.client_binary).resolve()
assert binary.is_relative_to(root), 'Only the approved work copy can supply the GUI'
for name in ['Direct-Diagnostics.exe', 'Frontend-Diagnostics.exe']:
    shutil.copy2(binary, run/name)
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
    probe.bind(('127.0.0.1', 0))
    port = probe.getsockname()[1]
    assert port != 27015
with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
    probe.bind(('127.0.0.1', 0))
    lobby_port = probe.getsockname()[1]
owned = []
session = Path(args.session_file).resolve()
assert session.is_relative_to((root/'TestOutput').resolve())
try:
    with (run/'server.log').open('wb') as output:
        server = subprocess.Popen([str(root/'GoBattle/bin/settings/gobattle-windows-amd64.exe'),
            f'-listen=127.0.0.1:{port}', '-auto-start=1', '-max-players=2', '-duration=360s'],
            cwd=run, stdout=output, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        owned.append(server)
        deadline = time.monotonic()+10
        while b'GoBattle development UDP=' not in (run/'server.log').read_bytes():
            assert server.poll() is None, 'owned server failed'
            assert time.monotonic()<deadline, 'owned server startup timeout'
            time.sleep(.1)
        processes = []
        # 負荷を増やさないため、実画面は常に一つずつ確認する。
        selected = [('direct','Direct-Diagnostics.exe')] if mode == 'direct' else [('frontend','Frontend-Diagnostics.exe')]
        for label, name in selected:
            command = [str(run/name), '--server=127.0.0.1', f'--port={port}',
                       f'--lobby-url=tcp://127.0.0.1:{lobby_port}']
            if label == 'direct':
                command += ['--scenario=connect-rtt']
            process = subprocess.Popen(command, cwd=run)
            owned.append(process)
            processes.append({'label':label,'pid':process.pid,'exe':str(run/name)})
            time.sleep(2)
        session.write_text(json.dumps({'run':str(run),'port':port,'server_pid':server.pid,
            'clients':processes,'stop_file':str(run/'stop'),'state':'running'},indent=2), encoding='utf-8')
        print(session, flush=True)
        deadline = time.monotonic()+300
        while time.monotonic()<deadline:
            if (run/'stop').exists():
                break
            if all(process.poll() is not None for process in owned[1:]):
                break
            time.sleep(.5)
finally:
    for process in reversed(owned):
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=10)
    if session.exists():
        result = json.loads(session.read_text())
        result['state'] = 'owned processes stopped'
        session.write_text(json.dumps(result,indent=2), encoding='utf-8')
    print('Only owned GUI/server processes stopped. Isolated data retained at '+str(run), flush=True)
