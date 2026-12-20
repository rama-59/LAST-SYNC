"""Owned loopback processes only: CLI/restart, wire cadence, C++ consumer, real GoLobby."""
from pathlib import Path
import argparse
import json
import socket
import struct
import subprocess
import tempfile
import time
import uuid

root = Path(__file__).resolve().parents[2]
contract = json.loads((root / 'Protocol/BattleProtocol.json').read_text('utf-8'))
parser = argparse.ArgumentParser()
parser.add_argument('--server-binary', required=True)
parser.add_argument('--client-binary', required=True)
parser.add_argument('--lobby-binary', required=True)
args = parser.parse_args()
server_exe = str(Path(args.server_binary).resolve())
client_exe = str(Path(args.client_binary).resolve())
lobby_exe = str(Path(args.lobby_binary).resolve())
flags = getattr(subprocess, 'CREATE_NO_WINDOW', 0)

def free_port(kind):
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
        assert port != 27015
        return port

def stop_owned(process):
    if process.poll() is None:
        process.terminate()
    process.wait(timeout=10)

def packet(kind, payload=b'', ack=0):
    return struct.pack('>BHH', kind, len(payload), ack) + payload

def observe(port):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
        client.bind(('127.0.0.1', 0))
        client.settimeout(.2)
        name = b'settings-probe'
        join = struct.pack('>HB', contract['ProtocolVersion'], len(name)) + name + uuid.uuid4().bytes + b'\x01' + struct.pack('>Q', 123)
        destination = ('127.0.0.1', port)
        deadline = time.monotonic() + 5
        settings = None
        ticks = []
        client.sendto(packet(1, join), destination)
        while time.monotonic() < deadline:
            try:
                data = client.recv(1500)
            except (socket.timeout, ConnectionResetError):
                # Windows は待受開始前の UDP に ICMP reset を返す。所有プロセスの起動だけを待つ。
                time.sleep(.05)
                client.sendto(packet(1, join), destination)
                continue
            kind, size, _ = struct.unpack('>BHH', data[:5])
            payload = data[5:]
            assert len(payload) == size
            if kind == 30:
                offset = 1
                for _ in range(payload[0]):
                    sequence, entry_kind, length = struct.unpack('>HBH', payload[offset:offset+5])
                    offset += 5
                    entry = payload[offset:offset+length]
                    offset += length
                    if entry_kind == 32:
                        settings = struct.unpack('>IIIf', entry)
                    client.sendto(packet(33, ack=sequence), destination)
            if kind == 24:
                assert payload[0] == contract['DeltaSnapshotFormat']
                ticks.append(struct.unpack_from('>I', payload, 2)[0])
                if len(ticks) == 4:
                    break
        assert settings is not None, 'settings notification missing'
        assert len(ticks) == 4, 'snapshots missing'
        assert all(b-a == settings[1] for a,b in zip(ticks,ticks[1:])), (settings,ticks)
        client.sendto(packet(31, b'\x01'), destination)
        return settings

with tempfile.TemporaryDirectory(prefix='gobattle-settings-') as temporary:
    work = Path(temporary)
    config = work / 'battle.json'
    config.write_text('{"snapshot_interval_ticks":6}', encoding='utf-8')
    port = free_port(socket.SOCK_DGRAM)
    command = [server_exe, f'-listen=127.0.0.1:{port}', '-duration=30s', f'-config={config}']
    with (work/'standalone.log').open('wb') as output:
        process = subprocess.Popen(command, cwd=root, stdout=output, stderr=subprocess.STDOUT, creationflags=flags)
        try:
            assert observe(port) == (1,6,100,2.5)
            config.write_text('{"snapshot_interval_ticks":2}', encoding='utf-8')
            assert observe(port) == (1,6,100,2.5), 'file edit applied without restart'
        finally:
            stop_owned(process)
    with (work/'restarted.log').open('wb') as output:
        process = subprocess.Popen(command, cwd=root, stdout=output, stderr=subprocess.STDOUT, creationflags=flags)
        try:
            assert observe(port) == (1,2,100,2.5), 'restart did not apply file'
        finally:
            stop_owned(process)
    print('PASS standalone partial overrides, actual wire cadence, unchanged while running, restart applies', flush=True)

    for invalid in ['{"unknown":1}', '{"max_rewind_ms":501}', '{"remote_correction_speed":null}']:
        config.write_text(invalid, encoding='utf-8')
        log = work/'invalid.log'
        result = subprocess.run(command + [f'-log-file={log}'], cwd=root, capture_output=True, timeout=8)
        assert result.returncode == 1
        assert b'GoBattle development UDP=' not in result.stdout
        assert 'GoBattle error:' in log.read_text(encoding='utf-8')
    missing = subprocess.run([server_exe, f'-config={work / "missing.json"}'], cwd=root, capture_output=True, timeout=8)
    assert missing.returncode == 1
    print('PASS invalid/missing settings fail before bind and diagnostics retained', flush=True)

    selected = {'snapshot_interval_ticks':6, 'remote_interpolation_delay_ms':49,
                'remote_correction_speed':1.25, 'max_rewind_ms':125, 'rewind_warning_tolerance_ms':0}
    config.write_text(json.dumps(selected), encoding='utf-8')
    for managed in [False, True]:
        port = free_port(socket.SOCK_DGRAM)
        diagnostic = work / ('managed.log' if managed else 'cpp-direct.log')
        worker_args = [f'-config={config}', f'-log-file={diagnostic}', '-map=GoBattle/server/testdata/Combat.hkmap']
        if managed:
            tcp = free_port(socket.SOCK_STREAM)
            command = [lobby_exe, '-listen=', f'-tcp-listen=127.0.0.1:{tcp}',
                f'-chat-log={work / "chat.jsonl"}', f'-worker={server_exe}', f'-worker-dir={root}',
                '-advertise-host=127.0.0.1', f'-base-port={port}', '-workers=1', '-capacity=2', '-threshold=2', '-load=10ms',
                '-worker-arg=--lobby-managed', '-worker-arg=--port={port}']
            command += ['-worker-arg='+value for value in worker_args]
            client_args = [client_exe, '--lobby-settings', f'tcp://127.0.0.1:{tcp}']
        else:
            command = [server_exe, f'-listen=127.0.0.1:{port}', '-duration=40s', '-auto-start=2'] + worker_args
            client_args = [client_exe, '--settings', str(port)]
        with (work/'owner.log').open('wb') as output:
            owner = subprocess.Popen(command, cwd=root, stdout=output, stderr=subprocess.STDOUT, creationflags=flags)
            try:
                deadline = time.monotonic()+6
                while True:
                    assert owner.poll() is None, 'owner exited'
                    if managed:
                        try:
                            with socket.create_connection(('127.0.0.1',tcp), timeout=.2):
                                break
                        except OSError:
                            pass
                    elif diagnostic.exists():
                        if 'settings=' in diagnostic.read_text(encoding='utf-8'):
                            break
                    assert time.monotonic()<deadline, 'startup timeout'
                    time.sleep(.05)
                result = subprocess.run(client_args, cwd=root, capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=35, creationflags=flags)
                print(result.stdout.strip(), flush=True)
                assert result.returncode == 0, result.stderr
                log = diagnostic.read_text(encoding='utf-8')
                line = next(line for line in log.splitlines() if 'settings=' in line)
                assert json.loads(line.split('settings=',1)[1]) == selected
                assert 'rewind warning' in log, 'managed diagnostic not visible'
                print('PASS', 'GoLobby managed' if managed else 'standalone', 'C++ consumer, all five logged values, warning log', flush=True)
            finally:
                stop_owned(owner)
        deadline = time.monotonic()+4
        while True:
            try:
                with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as probe:
                    probe.bind(('127.0.0.1',port))
                break
            except OSError:
                assert time.monotonic()<deadline, 'owned worker still running'
                time.sleep(.05)
    print('PASS owned processes stopped; worker ports released; user port 27015 untouched', flush=True)
