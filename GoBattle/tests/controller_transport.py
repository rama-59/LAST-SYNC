"""Exercise the real WinHTTP path against an isolated loopback stub, never SSH.

Usage: python GoBattle/tests/controller_transport.py path/to/GoBattleController.exe
"""
import http.server
import json
import os
import subprocess
import sys
import threading

STATE = dict(instance_id="0" * 32, revision=1, network_revision=1, applied_tick=1,
             settings=dict(snapshot_interval_ticks=3, remote_interpolation_delay_ms=100,
                           remote_correction_speed=2.5, max_rewind_ms=250,
                           rewind_warning_tolerance_ms=100),
             connected_clients=0, mode="standalone", udp="127.0.0.1:42115",
             map_fingerprint="0" * 16)


def check(executable, authority, valid=True):
    requests = []
    responses = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            self.respond()

        def do_POST(self):
            self.respond()

        def respond(self):
            requests.append((self.headers.get_all("Host"), self.headers.get("Authorization")))
            if self.path == "/v1/state":
                payload = STATE
            elif self.path == "/v1/settings":
                data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                payload = dict(request_id=data["request_id"], status="unchanged", state=STATE)
                responses[data["request_id"]] = payload
            else:
                payload = responses[self.path.rsplit("/", 1)[1]]
            body = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    endpoint = f"127.0.0.1:{server.server_port}"
    env = os.environ.copy()
    env["HK_BATTLE_ADMIN_ENDPOINT"] = endpoint
    env["HK_BATTLE_ADMIN_TOKEN"] = "a" * 64  # Synthetic test credential only.
    env.pop("HK_BATTLE_ADMIN_HTTP_HOST", None)
    if authority is not None:
        env["HK_BATTLE_ADMIN_HTTP_HOST"] = authority
    try:
        result = subprocess.run([executable, "--check-api"], env=env, capture_output=True, timeout=20)
        if valid:
            assert result.returncode == 0, result.stderr.decode(errors="replace")
            assert len(requests) == 3, requests
            for hosts, token in requests:
                assert hosts == [authority or endpoint], hosts
                assert token == "Bearer " + "a" * 64
        else:
            assert result.returncode != 0
            assert not requests, "Invalid authority must fail before HTTP"
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


if __name__ == "__main__":
    executable = os.path.abspath(sys.argv[1])
    check(executable, None)
    check(executable, "127.0.0.1:42816")
    for invalid in ("evil.example:42816", "127.0.0.1:0", "127.0.0.1:042816",
                    "127.0.0.1:42816\r\nX-Evil: yes"):
        check(executable, invalid, valid=False)
    print("PASS WinHTTP default/forwarded authority, single Host header, invalid authority rejection")
