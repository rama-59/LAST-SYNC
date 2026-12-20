"""発表用の実ロビーとワーカーをループバックで起動し、通常の参加者をヘッドレスで代行する。"""
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[2]
bot = root / 'Artifacts/GoBattle/bin/lobbybot.exe'
lobby = root / 'GoBattle/bin/local-lobby/hklobby.exe'
worker = root / 'GoBattle/bin/controller/gobattle.exe'


def port(kind):
    """未使用のローカルポートを選ぶ。"""
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]


def check(mode, players, capacity):
    """通常Readyから補充と試合開始までを測り、終了後に両ポートの解放を確認する。"""
    tcp, udp = port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM)
    with tempfile.TemporaryDirectory() as folder:
        log = Path(folder) / 'lobby.log'
        command = [lobby, '-listen=', f'-tcp-listen=127.0.0.1:{tcp}', f'-base-port={udp}',
                   '-capacity=4', '-threshold=4', '-workers=1', '-tcp-max-connections-per-ip=104',
                   f'-log-file={log}', f'-chat-log={folder}/chat.jsonl', '-replay-dir=',
                   '-map-catalog=Data/Maps/server-catalog.json', f'-map-policy={folder}/maps.jsonl',
                   f'-worker={worker}', f'-worker-dir={root}', '-worker-arg=--lobby-managed',
                   '-worker-arg=--port={port}', '-worker-arg=-max-players=100',
                   '-worker-arg=-map=Data/Maps/Default.hkmap', '-worker-arg=-config=GoBattle/settings.example.json',
                   f'-demo-bot={bot}', '-exit-on-stdin-close']
        with subprocess.Popen(command, cwd=root, stdin=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as server:
            try:
                deadline = time.monotonic() + 10
                while not log.exists() or 'GoLobby ready' not in log.read_text():
                    assert server.poll() is None and time.monotonic() < deadline, 'lobby failed to start'
                    time.sleep(.05)
                start = time.monotonic()
                # 代役は試合IDを指定せず、実クライアントと同じ形式別の列に並ぶ。
                result = subprocess.run([bot, f'-lobby-url=tcp://127.0.0.1:{tcp}', f'-match-mode={mode}',
                                         f'-bots={players}', '-name-prefix=Seat', '-duration=13s',
                                         '-warmup=0s', '-preparation-timeout=40s'], cwd=root,
                                        capture_output=True, timeout=60, creationflags=subprocess.CREATE_NO_WINDOW)
                elapsed = time.monotonic() - start
                output = log.read_text()
                assert result.returncode == 0, (result.stderr, output)
                report = json.loads(result.stdout)
                assert all(b['lobby_transferred'] and b['snapshots'] > 0 for b in report['bots']), report
                assert f'Demo match started: mode={mode} players={capacity}' in output, output
                if players < capacity:
                    assert output.count('Demo bots:') == 1 and elapsed >= 33, (elapsed, output)
                    assert f'Demo bots: mode={mode} players={players} bots={capacity-players}' in output, output
                else:
                    assert 'Demo bots:' not in output and elapsed < 20, (elapsed, output)
            finally:
                server.stdin.close()
                try:
                    server.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    server.kill()
                    raise
            assert server.returncode == 0 and 'GoLobby stopped' in log.read_text()
        for kind, number in [(socket.SOCK_DGRAM, udp), (socket.SOCK_STREAM, tcp)]:
            with socket.socket(socket.AF_INET, kind) as probe:
                probe.bind(('127.0.0.1', number))
        print(f'PASS mode={mode}, seats={players}, auto={capacity-players}, total={elapsed:.2f}s including 13s UDP, ports released', flush=True)


if __name__ == '__main__':
    check(4, 4, 8)
    check(0, 1, 4)
    check(2, 4, 4)
