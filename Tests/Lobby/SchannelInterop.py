"""Run only owned loopback TLS fixtures. No certificates or private keys are saved."""

import argparse
import ipaddress
import json
import os
from pathlib import Path
import queue
import re
import socket
import subprocess
import threading
import time


ROOT = Path(__file__).resolve().parents[2]
if os.name == "nt":
    HIDDEN_PROCESS = subprocess.CREATE_NO_WINDOW
else:
    HIDDEN_PROCESS = 0


def ReadLines(stream, output):
    for line in stream:
        output.put(line.rstrip("\r\n"))


def AwaitEvent(output, wanted, transcript, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            line = output.get(timeout=min(0.2, deadline - time.monotonic()))
        except queue.Empty:
            continue
        if line.startswith("{"):
            event = json.loads(line)
            # The public CA moves through pipes only; do not persist it in logs either.
            sanitized = {key: value for key, value in event.items() if key != "root_der"}
            transcript.append(json.dumps(sanitized, ensure_ascii=False))
            if event.get("event") == wanted:
                return event
        else:
            transcript.append(line)
    raise RuntimeError(f"fixture did not publish {wanted}")


def RunCase(helper, client, log_directory, scenario, version, entry):
    name = f"tls{version}-{scenario}"
    if entry == "production":
        name = f"tls{version}-production-{scenario}"
    transcript = []
    output = queue.Queue()
    errors = queue.Queue()
    environment = os.environ.copy()
    environment["HK_SCHANNEL_INTEROP_SCENARIO"] = scenario
    environment["HK_SCHANNEL_INTEROP_TLS"] = version
    environment["HK_SCHANNEL_INTEROP_ENTRY"] = entry
    command = [str(helper), "-test.run=^TestSchannelInteropServer$", "-test.v", "-test.timeout=90s"]
    process = subprocess.Popen(
        command, cwd=ROOT, env=environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True, encoding="utf-8", creationflags=HIDDEN_PROCESS,
    )
    readers = [threading.Thread(target=ReadLines, args=(process.stdout, output)),
               threading.Thread(target=ReadLines, args=(process.stderr, errors))]
    for reader in readers:
        reader.start()
    result = {"case": name, "go_pid": process.pid, "passed": False}
    address = None
    try:
        ready = AwaitEvent(output, "ready", transcript)
        address = ready["address"]
        host, port_text = address.rsplit(":", 1)
        if not ipaddress.ip_address(host).is_loopback:
            raise RuntimeError("fixture bound a non-loopback address")
        if version == "12":
            expected_version = 0x0303
        else:
            expected_version = 0x0304
        if ready["tls_version"] != expected_version:
            raise RuntimeError("fixture TLS version setting differs")
        if ready["entry"] != entry:
            raise RuntimeError("fixture did not use the requested server TLS entry")
        # The only certificate material sent to C++ is this public root, through stdin.
        client_input = f"{address}\n{ready['root_der']}\n{scenario}\n"
        completed = subprocess.run(
            [str(client)], input=client_input, cwd=ROOT, capture_output=True, text=True,
            encoding="utf-8", timeout=45, creationflags=HIDDEN_PROCESS,
        )
        (log_directory / f"{name}-client.log").write_text(completed.stdout + completed.stderr, encoding="utf-8")
        result["client_exit"] = completed.returncode
        if completed.returncode != 0:
            raise RuntimeError(completed.stdout + completed.stderr)
        if scenario == "valid":
            if "CERTIFICATE target=127.0.0.1 status=0x0" not in completed.stdout:
                raise RuntimeError("native IP policy success not recorded")
            if "CERTIFICATE target=localhost status=0x0" not in completed.stdout:
                raise RuntimeError("native DNS policy success not recorded")
            if version == "12":
                expected_protocol = "protocol=0x800"
            else:
                expected_protocol = "protocol=0x2000"
            if expected_protocol not in completed.stdout:
                raise RuntimeError("native Schannel negotiated version not recorded")
            post_handshake = re.search(r"POST_HANDSHAKE count=(\d+)", completed.stdout)
            if post_handshake is None:
                raise RuntimeError("native post-handshake counter missing")
            result["post_handshake_count"] = int(post_handshake.group(1))
            if version == "13":
                if result["post_handshake_count"] == 0:
                    raise RuntimeError("real TLS 1.3 post-handshake path not exercised")
        else:
            expected_reasons = {
                "untrusted": "0x800b0109", "expired": "0x800b0101",
                "wrong-name": "0x800b010f", "wrong-name-dns": "0x800b010f",
                "wrong-usage": "0x800b0110", "default-untrusted": "0x80090325",
            }
            rejection = re.search(r"REJECT .*\((0x[0-9a-f]+)\)", completed.stdout)
            if rejection is None:
                raise RuntimeError("concrete certificate rejection code missing")
            result["rejection_code"] = rejection.group(1)
            if result["rejection_code"] != expected_reasons[scenario]:
                raise RuntimeError("certificate was rejected for a different reason")
        process.stdin.write("stats\n")
        process.stdin.flush()
        stats = AwaitEvent(output, "stats", transcript)
        result["stats"] = stats
        if stats["entry"] != entry:
            raise RuntimeError("server audit entry differs")
        if stats["observes_application_bytes"] != (entry == "audited"):
            raise RuntimeError("application measurement boundary differs")
        if stats["open_connections"] != 0:
            raise RuntimeError("audit published before natural connection drain")
        if stats["plaintext_first_bytes"] != 0:
            raise RuntimeError("plaintext fallback was observed")
        if stats["accepted"] != stats["tls_first_bytes"]:
            raise RuntimeError("not every real connection began with TLS ClientHello")
        if entry == "production":
            # Production TLS remains unwrapped. Backend state and C++ assertions prove lobby operations.
            for field in ["handshakes", "failed_handshakes", "versions", "application_bytes", "application_reads",
                          "fragment_writes", "joins", "ready_requests", "chat_requests", "invalid_frames"]:
                if stats[field] is not None:
                    raise RuntimeError("unmeasured production counter was presented as evidence")
            if scenario == "valid":
                # Four JOINs and three accepted Ready registrations each allocate one admission generation.
                if stats["lobby_member_sequence"] != 7:
                    raise RuntimeError("production TLS admission-generation flow incomplete")
                if stats["chat_records"] != 3:
                    raise RuntimeError("production TLS durable chat records missing")
            else:
                if stats["lobby_member_sequence"] != 0:
                    raise RuntimeError("production TLS rejected peer entered lobby")
                if stats["chat_records"] != 0:
                    raise RuntimeError("production TLS rejected peer stored chat")
                if stats["accepted"] != 1:
                    raise RuntimeError("production TLS attempted a second connection")
        elif scenario == "valid":
            if stats["joins"] != 4:
                raise RuntimeError("two clients, reconnect and fragmentation probe did not all JOIN")
            if stats["ready_requests"] < 7:
                raise RuntimeError("Ready registration/cancellation coverage missing")
            if stats["chat_requests"] != 3:
                raise RuntimeError("bidirectional/reconnected durable chats missing")
            if not stats["application_bytes"] > stats["application_reads"]:
                raise RuntimeError("fragmented real application receives not exercised")
            if stats["fragment_writes"] < 30:
                raise RuntimeError("real server frame splitting not exercised")
            if not stats["versions"]:
                raise RuntimeError("no successful real handshake")
            if set(stats["versions"]) != {expected_version}:
                raise RuntimeError("unexpected negotiated TLS version")
        else:
            if stats["application_bytes"] != 0:
                raise RuntimeError("application data sent on a rejected certificate")
            if stats["joins"] != 0:
                raise RuntimeError("JOIN reached server despite certificate rejection")
            if stats["accepted"] != 1:
                raise RuntimeError("a second connection or fallback was attempted")
            if stats["ready_requests"] != 0:
                raise RuntimeError("Ready sent before certificate validation")
            if stats["chat_requests"] != 0:
                raise RuntimeError("chat sent before certificate validation")
        if entry == "audited":
            if stats["invalid_frames"] != 0:
                raise RuntimeError("invalid application framing")
        if stats["players"] != 0:
            raise RuntimeError("lobby participants remain after client exit")
        if stats["ready"] != 0:
            raise RuntimeError("Ready registration remains after client exit")
        result["passed"] = True
    except Exception as error:
        result["error"] = str(error)
    finally:
        # Only this Popen-owned process is stopped. Existing lobby/GUI processes are never targeted.
        if process.poll() is None:
            try:
                process.stdin.write("stop\n")
                process.stdin.flush()
                result["stopped"] = AwaitEvent(output, "stopped", transcript, 8)
                process.wait(timeout=8)
            except (OSError, RuntimeError, subprocess.TimeoutExpired):
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                result["forced_cleanup"] = True
                result["passed"] = False
        for reader in readers:
            reader.join(timeout=3)
        while not output.empty():
            line = output.get()
            if "root_der" not in line:
                transcript.append(line)
        while not errors.empty():
            transcript.append(errors.get())
        result["go_exit"] = process.returncode
        if process.returncode != 0:
            result["passed"] = False
        if address is not None:
            with socket.socket() as probe:
                probe.settimeout(0.2)
                result["listener_closed"] = probe.connect_ex((host, int(port_text))) != 0
            if not result["listener_closed"]:
                result["passed"] = False
        (log_directory / f"{name}-server.log").write_text("\n".join(transcript) + "\n", encoding="utf-8")
        (log_directory / f"{name}-result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def Main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", choices=["12", "13", "all"], default="all")
    parser.add_argument("--scenario", default="all")
    parser.add_argument("--entry", choices=["audited", "production", "all"], default="all")
    parser.add_argument("--log-directory", default="Artifacts/Tests/TlsInterop")
    arguments = parser.parse_args()
    logs = ROOT / arguments.log_directory
    logs.mkdir(parents=True, exist_ok=True)
    helper = ROOT / "build-lobby/TlsInterop/GoTlsFixture.exe"
    custom_client = ROOT / "build-lobby/TlsInterop/TlsInteropTests.exe"
    default_client = ROOT / "build-lobby/TlsDefaultTrustInterop/TlsDefaultTrustInteropTests.exe"
    if arguments.version == "all":
        versions = ["12", "13"]
    else:
        versions = [arguments.version]
    scenarios = ["valid", "untrusted", "expired", "wrong-name", "wrong-name-dns", "wrong-usage", "default-untrusted"]
    if arguments.scenario != "all":
        if arguments.scenario not in scenarios:
            raise ValueError("unknown scenario")
        scenarios = [arguments.scenario]
    results = []
    if arguments.entry == "all":
        entries = ["audited", "production"]
    else:
        entries = [arguments.entry]
    for version in versions:
        for entry in entries:
            for scenario in scenarios:
                if entry == "production":
                    if scenario not in ["valid", "default-untrusted"]:
                        # Detailed certificate-failure measurements belong to the audited TLS entry.
                        continue
                if scenario == "default-untrusted":
                    client = default_client
                else:
                    client = custom_client
                result = RunCase(helper, client, logs, scenario, version, entry)
                results.append(result)
                if result['passed']:
                    status_label = 'PASS'
                else:
                    status_label = 'FAIL'
                print(f"{status_label} TLS {version} {entry}: {scenario}", flush=True)
                if not result["passed"]:
                    print(result.get("error", "fixture/cleanup failure"), flush=True)
                    (logs / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
                    return 1
    if not results:
        raise ValueError("no cases match this entry/scenario selection")
    (logs / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(Main())
