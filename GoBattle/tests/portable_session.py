"""Exercise the packaged launcher from a new directory, with only owned loopback processes."""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import time

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('--package', required=True)
parser.add_argument('--destination', required=True)
parser.add_argument('--gui', action='store_true')
args = parser.parse_args()
work = Path(args.destination).resolve()
assert not work.exists(), 'Use a new relocation test directory.'
shutil.copytree(Path(args.package).resolve(), work)

def free_port(kind):
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]

config = json.loads((work / 'GoBattle/PortableSettings.json').read_text())
config.update(lobby_port=free_port(socket.SOCK_STREAM), battle_port=free_port(socket.SOCK_DGRAM), admin_port=free_port(socket.SOCK_STREAM))
if not args.gui:
    config.update(players=2, ready_players=2, clients=2, map='Data/Maps/Combat.hkmap')
    shutil.copy2(root / 'GoBattle/server/testdata/Combat.hkmap', work / 'Data/Maps/Combat.hkmap')
    (work / 'GoBattle/server/testdata').mkdir(parents=True)
    shutil.copy2(root / 'GoBattle/server/testdata/Combat.hkmap', work / 'GoBattle/server/testdata/Combat.hkmap')
    shutil.copy2(root / 'GoBattle/bin/settings/GoBattleClient.exe', work / 'GoBattle/bin/f3-focus-gui/GoBattleClient.exe')
(work / 'GoBattle/PortableSettings.json').write_text(json.dumps(config, indent=2), encoding='utf-8')
command = ['powershell.exe', '-NoProfile', '-File', str(work / 'GoBattle/PortableLauncher.ps1')]
command += ['-Controller'] if args.gui else ['-NoClients']
flags = subprocess.CREATE_NO_WINDOW
log = work / 'launcher-test.log'
owner = None
try:
    with log.open('wb') as output:
        owner = subprocess.Popen(command, cwd=work.parent, stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT, creationflags=flags)
        deadline = time.monotonic() + 20
        while 'Ready: Play' not in log.read_text(errors='replace'):
            assert owner.poll() is None, log.read_text(errors='replace')
            assert time.monotonic() < deadline, 'launcher readiness timeout'
            time.sleep(.1)
        print('READY ' + json.dumps({'work': str(work), 'launcher_pid': owner.pid, 'config': config}), flush=True)
        if args.gui:
            deadline = time.monotonic() + 1200
            while not (work / 'stop-gui-test').exists():
                assert owner.poll() is None, 'launcher exited during GUI verification'
                assert time.monotonic() < deadline, 'GUI verification timed out'
                time.sleep(.5)
        else:
            with (work / 'match-test.log').open('wb') as result:
                consumer = subprocess.run([str(work / 'GoBattle/bin/f3-focus-gui/GoBattleClient.exe'), '--lobby', f'tcp://127.0.0.1:{config["lobby_port"]}'], cwd=work, stdout=result, stderr=subprocess.STDOUT, timeout=370, creationflags=flags)
            assert consumer.returncode == 0, (work / 'match-test.log').read_text(errors='replace')
        owner.communicate(b'\n', timeout=15)
        assert owner.returncode == 0, log.read_text(errors='replace')
finally:
    if owner is not None and owner.poll() is None:
        try:
            owner.communicate(b'\n', timeout=15)
        except subprocess.TimeoutExpired:
            owner.kill()
            owner.wait()

# The managed worker must observe its lobby pipe closing; do not merely kill the worker in the test.
deadline = time.monotonic() + 10
while True:
    try:
        for key, kind in [('lobby_port', socket.SOCK_STREAM), ('admin_port', socket.SOCK_STREAM), ('battle_port', socket.SOCK_DGRAM)]:
            with socket.socket(socket.AF_INET, kind) as probe:
                probe.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
                probe.bind(('127.0.0.1', config[key]))
        break
    except OSError:
        if time.monotonic() >= deadline:
            raise
        time.sleep(.1)
(work / 'verification.json').write_text(json.dumps({'launcher_exit': owner.returncode, 'all_ports_released': True, 'gui': args.gui, 'config': config}, indent=2), encoding='utf-8')
print('PASS relocated launcher, session, shutdown and all loopback ports released: ' + str(work), flush=True)
