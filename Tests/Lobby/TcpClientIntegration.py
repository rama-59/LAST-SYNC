"""Run the actual C++ LobbyClient against Go TCP and the GoBattle allocation worker.

Build TcpLobbyClientTests.vcxproj and the GoBattle worker first.
Set GO_BINARY if Go is not on PATH. Uses loopback ephemeral ports only.
"""
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]


def Run():
    output = ROOT / 'Artifacts/GoBattle/bin'
    output.mkdir(parents=True, exist_ok=True)
    cpp_output = ROOT / os.environ.get('HK_CPP_TEST_ROOT', 'build-lobby')
    binary = output / os.environ.get('HK_TCP_INTEGRATION_BINARY', 'TcpIntegrationLobby.exe')
    subprocess.run([os.environ.get('GO_BINARY', 'go'), 'build', '-o', str(binary), './cmd/hklobby'],
                   cwd=ROOT / 'GoLobby', check=True)
    with socket.socket() as tcp, socket.socket(type=socket.SOCK_DGRAM) as udp:
        tcp.bind(('127.0.0.1', 0))
        udp.bind(('127.0.0.1', 0))
        tcpPort, udpPort = tcp.getsockname()[1], udp.getsockname()[1]
    with (output / (binary.stem + '.log')).open('w') as log:
        if '--liveness' in sys.argv:
            heartbeat = []
        else:
            heartbeat = ['-tcp-ping-interval=100ms']
        if '--results' in sys.argv or '--rejoin' in sys.argv:
            heartbeat += ['-wait=100ms', '-load=100ms', '-extension=100ms']
        process = subprocess.Popen([str(binary), '-listen=', f'-tcp-listen=127.0.0.1:{tcpPort}',
                                    '-worker=' + str(output / os.environ.get('HK_TCP_TEST_WORKER', 'GoBattle.exe')), '-worker-dir=' + str(ROOT),
                                    f'-base-port={udpPort}', '-threshold=2',
                                    '-chat-log=' + str(output / (binary.stem + 'Chat.jsonl'))] + heartbeat,
                                   cwd=ROOT, stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 5
            while True:
                if process.poll() is not None:
                    raise RuntimeError('Lobby exited; see build-lobby/TcpIntegrationLobby.log')
                try:
                    with socket.create_connection(('127.0.0.1', tcpPort), timeout=.1):
                        break
                except OSError:
                    if time.monotonic() > deadline:
                        raise
                    time.sleep(.05)
            if '--liveness' in sys.argv:
                with socket.create_connection(('127.0.0.1', tcpPort), timeout=100) as silent:
                    name = b'silent'
                    body = struct.pack('!BIH', 1, 1, len(name)) + name
                    silent.sendall(struct.pack('!I', len(body)) + body)
                    start = time.monotonic()
                    buffer = b''
                    pings = []
                    while data := silent.recv(4096):
                        buffer += data
                        while len(buffer) >= 4:
                            size = struct.unpack('!I', buffer[:4])[0]
                            if len(buffer) < size + 4:
                                break
                            packet, buffer = buffer[4:4 + size], buffer[4 + size:]
                            if packet[0] == 4:
                                pings.append(time.monotonic() - start)
                    elapsed = time.monotonic() - start
                    assert 88 <= elapsed <= 96, elapsed
                    assert len(pings) >= 2 and 28 <= pings[0] <= 34, pings
                    assert 58 <= pings[1] <= 64, pings
                    print(f'PASS real default liveness: Pings={[round(value, 2) for value in pings]}, silence disconnect={elapsed:.2f}s')
                return
            if '--rejoin' in sys.argv:
                subprocess.run([str(cpp_output / 'RuntimeTests/TcpLobbyRuntime.exe'),
                                f'tcp://127.0.0.1:{tcpPort}', '--rejoin'],
                               cwd=ROOT, check=True, timeout=100)
                return
            if '--results' in sys.argv:
                subprocess.run([str(cpp_output / 'RuntimeTests/TcpLobbyRuntime.exe'),
                                f'tcp://127.0.0.1:{tcpPort}', '--results'],
                               cwd=ROOT, check=True, timeout=680)
                return
            subprocess.run([str(cpp_output / 'TcpClientTests/TcpLobbyClientTests.exe'),
                            f'tcp://127.0.0.1:{tcpPort}'], cwd=ROOT, check=True, timeout=40)
            if '--runtime' in sys.argv:
                subprocess.run([str(cpp_output / 'RuntimeTests/TcpLobbyRuntime.exe'),
                                f'tcp://127.0.0.1:{tcpPort}'], cwd=ROOT, check=True, timeout=55)
        finally:
            process.terminate()
            process.wait(timeout=5)


if __name__ == '__main__':
    Run()
