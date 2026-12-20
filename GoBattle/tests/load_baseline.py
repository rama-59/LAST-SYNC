"""Run GoBattle and real UDP loadbots in separate processes on loopback."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import socket
import subprocess
import time
import ctypes
import sys

sys.dont_write_bytecode = True

from bench_environment import ProcessMonitor, environment_snapshot, utc_now


MODULE = Path(__file__).resolve().parents[1]
ROOT = MODULE.parent
HIDDEN = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}


def command(arguments, **kwargs):
    return subprocess.run(arguments, cwd=MODULE, text=True, capture_output=True,
                          check=True, **HIDDEN, **kwargs).stdout.strip()


def free_udp_port():
    # Close before starting the server; bind failure is detected from its exit/startup line.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as connection:
        connection.bind(("127.0.0.1", 0))
        return connection.getsockname()[1]


def set_affinity(process, mask):
    if mask is None:
        return
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    setter = kernel.SetProcessAffinityMask
    setter.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    setter.restype = ctypes.c_int
    if not setter(int(process._handle), mask):
        raise ctypes.WinError(ctypes.get_last_error())
    actual, system = ctypes.c_size_t(), ctypes.c_size_t()
    getter = kernel.GetProcessAffinityMask
    getter.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t)]
    getter.restype = ctypes.c_int
    if not getter(int(process._handle), ctypes.byref(actual), ctypes.byref(system)):
        raise ctypes.WinError(ctypes.get_last_error())
    if actual.value != mask:
        raise RuntimeError(f"CPU affinity mismatch: requested={mask:#x} actual={actual.value:#x}")


def split_masks():
    if os.name != "nt":
        raise RuntimeError("split-cpus currently supports Windows only")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    allowed, system = ctypes.c_size_t(), ctypes.c_size_t()
    getter = kernel.GetProcessAffinityMask
    getter.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t)]
    getter.restype = ctypes.c_int
    if not getter(ctypes.c_void_p(-1), ctypes.byref(allowed), ctypes.byref(system)):
        raise ctypes.WinError(ctypes.get_last_error())
    bits = [1 << i for i in range(ctypes.sizeof(ctypes.c_size_t)*8) if allowed.value & (1 << i)]
    if len(bits) < 2:
        raise RuntimeError("at least two allowed logical CPUs required")
    return sum(bits[:len(bits)//2]), sum(bits[len(bits)//2:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-root", type=Path, default=ROOT / "Artifacts/GoBattle",
                        help="root for bin/ and measurements/; may be outside OneDrive")
    parser.add_argument("--output", type=Path,
                        help="raw local results directory (default: Artifacts/GoBattle/measurements/baseline-TIMESTAMP)")
    parser.add_argument("--measure", type=float, default=30)
    parser.add_argument("--warmup", type=float, default=5)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--counts", type=int, nargs="+", default=[20, 50, 100])
    parser.add_argument("--test-snapshot-first20", "--test-snapshot-budget", action="store_true",
                        help="simulate all requested bots; AOI and packet budgets select visible entities")
    parser.add_argument("--discard-diagnostics", action="store_true", help="A/B test: write server diagnostics to OS null device")
    parser.add_argument("--trace-dir", type=Path, help="optional runtime traces; adds measurement overhead")
    parser.add_argument("--combat-events", choices=["quantized"], default="quantized")
    parser.add_argument("--snapshot-delta", action="store_true", default=True)
    parser.add_argument("--snapshot-stagger", action="store_true")
    parser.add_argument("--snapshot-events", action="store_true")
    parser.add_argument("--write-batch", action="store_true")
    parser.add_argument("--snapshot-aoi", action="store_true", default=True)
    parser.add_argument("--snapshot-split", action="store_true")
    parser.add_argument("--map", type=Path, default=ROOT / "Data/Maps/Default.hkmap")
    parser.add_argument("--test-map", choices=["existing", "flat500"], default="existing")
    parser.add_argument("--profile", choices=["compact", "uniform", "groups"])
    parser.add_argument("--fire-mode", choices=["random", "duty"], default="random")
    parser.add_argument("--fire-rate", type=float, default=60/7)
    parser.add_argument("--fire-duty", type=float, default=0.35)
    parser.add_argument("--fire-cycle", default="4s")
    parser.add_argument("--split-cpus", action="store_true", help="Windows: disjoint logical CPU masks for server and bots")
    parser.add_argument("--server-binary", type=Path, help="diagnostic A/B: use an existing server executable without rebuilding")
    parser.add_argument("--bot-binary", type=Path, help="use an existing loadbot executable without rebuilding")
    parser.add_argument("--process-sample-seconds", type=float, default=3,
                        help="top-5 process CPU sampling interval (minimum 1 second)")
    args = parser.parse_args()
    if args.measure <= 1 or args.warmup < 2 or args.repeats < 1:
        parser.error("measure > 1, warmup >= 2, repeats >= 1 required")
    if any(count < 1 or count > 100 for count in args.counts):
        parser.error("counts must be 1..100")
    if not 1 <= args.process_sample_seconds <= 60:
        parser.error("process-sample-seconds must be 1..60")
    if args.test_map == "flat500" and args.profile is None:
        args.profile = "compact"
    if args.profile and not args.test_snapshot_first20:
        parser.error("placement profile requires test-snapshot-budget")
    output_root = args.output_root.resolve()
    output = args.output.resolve() if args.output else output_root / "measurements" / datetime.datetime.now().strftime("baseline-%Y%m%d-%H%M%S")
    output.mkdir(parents=True, exist_ok=True)
    server_mask, bot_mask = split_masks() if args.split_cpus else (None, None)
    suffix = ".exe" if os.name == "nt" else ""
    binary_dir = output_root / "bin"
    binary_dir.mkdir(parents=True, exist_ok=True)
    battle = args.server_binary.resolve() if args.server_binary else binary_dir / ("gobattle-phase0" + suffix)
    bots = args.bot_binary.resolve() if args.bot_binary else binary_dir / ("loadbot-phase0" + suffix)
    if args.server_binary:
        if not battle.is_file():
            parser.error("server-binary must be an existing executable")
    else:
        command(["go", "build", "-o", str(battle), "./cmd/gobattle"])
    if args.bot_binary:
        if not bots.is_file():
            parser.error("bot-binary must be an existing executable")
    else:
        command(["go", "build", "-o", str(bots), "./cmd/loadbot"])
    map_path = args.map.resolve()
    body_path = ROOT / "Data/Settings/PlayerBody.hksettings"
    base = [str(battle), "-map", str(map_path), "-body", str(body_path)]
    metadata = {
        "created_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "output_root": str(output_root), "output": str(output),
        "server_binary": str(battle), "bot_binary": str(bots),
        "environment": environment_snapshot(),
        "go": command(["go", "version"]), "os": platform.platform(),
        "processor": os.environ.get("PROCESSOR_IDENTIFIER", platform.processor()),
        "logical_cpus": os.cpu_count(),
        "base_commit": command(["git", "rev-parse", "HEAD"]),
        "server_binary_sha256": hashlib.sha256(battle.read_bytes()).hexdigest(),
        "bot_binary_sha256": hashlib.sha256(bots.read_bytes()).hexdigest(),
        "working_tree": command(["git", "status", "--short"]),
        "map": str(map_path.relative_to(ROOT)),
        "map_sha256": hashlib.sha256(map_path.read_bytes()).hexdigest(),
        "body_sha256": hashlib.sha256(body_path.read_bytes()).hexdigest(),
        "measure_seconds": args.measure, "warmup_seconds": args.warmup,
        "capacity": "per count" if args.test_snapshot_first20 else 20,
        "test_snapshot_first20": args.test_snapshot_first20,
        "discard_diagnostics": args.discard_diagnostics,
        "runtime_trace": bool(args.trace_dir),
        "combat_events": args.combat_events,
        "snapshot_stagger": args.snapshot_stagger, "snapshot_delta": args.snapshot_delta,
        "snapshot_events": args.snapshot_events,
        "write_batch": args.write_batch,
        "snapshot_aoi": args.snapshot_aoi, "snapshot_split": args.snapshot_split,
        "test_map": args.test_map, "profile": args.profile, "placement_seed": 1,
        "fire_mode": args.fire_mode, "fire_rate": args.fire_rate, "fire_duty": args.fire_duty, "fire_cycle": args.fire_cycle,
        "server_affinity_mask": server_mask, "bot_affinity_mask": bot_mask,
        "snapshot_player_limit": ("entity-pages" if args.snapshot_split else "packet-budget") if args.combat_events == "quantized" else 20,
        "counts": args.counts, "repeats": args.repeats,
        "ramp_ms": 10, "input_hz": 60, "snapshot_hz": 20,
        "transport": "IPv4 loopback; separate server and loadbot processes",
        "startup_capacity_checks": [], "runs": [],
    }
    manifest_path = output / "manifest.json"
    manifest_path.write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    for count in (50, 100):
        check = subprocess.run(base + ["-max-players", str(count), "-duration", "1s"],
                               cwd=MODULE, text=True, capture_output=True, **HIDDEN)
        metadata["startup_capacity_checks"].append({
            "requested_capacity": count, "exit_code": check.returncode,
            "stderr": check.stderr.strip(),
        })
        if check.returncode == 0:
            raise RuntimeError("production capacity guard unexpectedly removed")
    for repeat in range(1, args.repeats + 1):
        for count in args.counts:
            name = f"attempt-{count}-run-{repeat}"
            address = f"127.0.0.1:{free_udp_port()}"
            total = args.measure + args.warmup
            capacity = count if args.test_snapshot_first20 else 20
            metrics_path = output / (name + "-server.json")
            bot_path = output / (name + "-bots.json")
            server_args = base + ["-listen", address, "-max-players", str(capacity), "-auto-start", str(min(count, capacity)),
                                  "-duration", f"{total}s", "-metrics", str(metrics_path),
                                  "-metrics-warmup", f"{args.warmup}s"]
            if args.test_snapshot_first20:
                server_args.append("-test-snapshot-budget")
            server_args += ["-combat-events", args.combat_events]
            server_args.append("-snapshot-delta=true")
            if args.snapshot_stagger:
                server_args.append("-snapshot-stagger")
            if args.snapshot_events:
                server_args.append("-snapshot-events")
            if args.write_batch:
                server_args.append("-write-batch")
            if args.snapshot_aoi:
                server_args.append("-snapshot-aoi")
            if args.snapshot_split:
                server_args.append("-snapshot-split")
            if args.profile:
                server_args += ["-test-profile", args.profile, "-test-seed", "1"]
            if args.test_map == "flat500":
                server_args += ["-test-map", "flat500"]
            if args.discard_diagnostics:
                server_args += ["-log-file", os.devnull]
            if args.trace_dir:
                args.trace_dir.resolve().mkdir(parents=True, exist_ok=True)
                server_args += ["-runtime-trace", str(args.trace_dir.resolve() / (name + ".trace"))]
            environment_before = environment_snapshot()
            monitor = ProcessMonitor(args.process_sample_seconds)
            with (output / (name + "-stderr.txt")).open("w", encoding="utf-8") as errors:
                launched = time.monotonic()
                launched_utc = utc_now()
                process = subprocess.Popen(server_args, cwd=MODULE, stdout=subprocess.PIPE,
                                           stderr=errors, text=True, **HIDDEN)
                monitor.start()
                try:
                    set_affinity(process, server_mask)
                    startup = process.stdout.readline().strip()
                    if "GoBattle development UDP=" not in startup:
                        raise RuntimeError(f"server startup failed: {startup}")
                    # End bots just before the timed server, avoiding closed-port ICMP errors.
                    # Actual metric durations from both processes are retained separately.
                    bot_duration = total - (time.monotonic() - launched) - 0.1
                    bot_args = [str(bots), "-server", address, "-bots", str(count),
                                "-duration", f"{bot_duration}s", "-warmup", f"{args.warmup}s",
                                "-ramp", "10ms", "-seed", "1", "-output", str(bot_path)]
                    bot_args += ["-combat-events", args.combat_events, "-fire-mode", args.fire_mode,
                                 "-fire-rate", str(args.fire_rate), "-fire-duty", str(args.fire_duty), "-fire-cycle", args.fire_cycle]
                    bot_args.append("-snapshot-delta=true")
                    bot_process = subprocess.Popen(bot_args, cwd=MODULE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **HIDDEN)
                    try:
                        set_affinity(bot_process, bot_mask)
                        bot_stdout, bot_stderr = bot_process.communicate(timeout=total + 10)
                        if bot_process.returncode:
                            raise RuntimeError(f"bots failed: {bot_stderr}")
                    finally:
                        if bot_process.poll() is None:
                            bot_process.terminate()
                            bot_process.wait(timeout=10)
                    process.wait(timeout=10)
                    if process.returncode != 0:
                        raise RuntimeError(f"server exited {process.returncode}; see {name}-stderr.txt")
                finally:
                    if process.poll() is None:
                        process.terminate()
                        process.wait(timeout=10)
                    process.stdout.close()
                    process_samples = monitor.stop()
                    # 接続検証に失敗した試行も、環境の原本は失わない。
                    environment_after = environment_snapshot()
                    metadata.setdefault("trial_environment", []).append({"name": name, "launched_utc": launched_utc,
                        "server_pid": process.pid, "before": environment_before, "after": environment_after,
                        "process_monitor": process_samples})
                    manifest_path.write_text(json.dumps(metadata, indent=2), encoding="utf-8")
            server_result = json.loads(metrics_path.read_text(encoding="utf-8"))
            bot_result = json.loads(bot_path.read_text(encoding="utf-8"))
            if any(bot.get("error") or bot["invalid_packets"] for bot in bot_result["bots"]):
                raise RuntimeError(f"bot I/O or protocol failure: {bot_path}")
            if bot_result["joined"] != min(count, capacity):
                raise RuntimeError(f"unexpected admission result: {bot_path}")
            if args.test_snapshot_first20:
                simulated = server_result["diagnostics"]["simulated_clients"]
                if len(simulated) != count or any(client["new_inputs"] == 0 for client in simulated.values()):
                    raise RuntimeError(f"not all clients were simulated: {metrics_path}")
            if args.combat_events == "quantized":
                if server_result["max_udp_datagram_bytes"] > 1200:
                    raise RuntimeError(f"datagram budget exceeded: {metrics_path}")
                if server_result["fixed_update_ms"]["p50"] <= 0:
                    raise RuntimeError(f"timer failed to resolve update: {metrics_path}")
                if any(bot["public_records_applied"] == 0 or bot["definitions_received"] == 0 or bot["last_processed_input_sequence"] == 0 for bot in bot_result["bots"]):
                    raise RuntimeError(f"quantized receiver not exercised: {bot_path}")
            if args.snapshot_delta:
                if any(bot["delta_pages_restored"] == 0 or bot["delta_restore_failures_after_warmup"] != 0 for bot in bot_result["bots"]):
                    raise RuntimeError(f"delta reference decoder failed: {bot_path}")
            record = {"name": name, "attempted": count, "joined": bot_result["joined"],
                      "unjoined": bot_result["unjoined"], "startup": startup,
                      "server_command": server_args, "bot_command": bot_args,
                      "fixed_p99_ms": server_result["fixed_update_ms"]["p99"],
                      "total_kbps": server_result["traffic"]["mean_kbps"]}
            metadata["runs"].append(record)
            manifest_path.write_text(json.dumps(metadata, indent=2), encoding="utf-8")
            print(json.dumps(record), flush=True)


if __name__ == "__main__":
    main()
