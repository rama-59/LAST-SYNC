"""フェーズ2の環境ゲートだけを実行する。機能A/B試験は開始しない。"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time

sys.dont_write_bytecode = True

from bench_environment import utc_now
from load_baseline import MODULE, ROOT, HIDDEN, command


def validate_cpu_split(manifest, split_cpus, expected_masks=None):
    """Reject missing, inconsistent or mixed logical CPU affinity conditions."""
    if type(split_cpus) is not bool:
        raise ValueError("split_cpus must be a boolean")
    if "split_cpus" in manifest and (type(manifest["split_cpus"]) is not bool or
                                    manifest["split_cpus"] != split_cpus):
        raise ValueError("child split_cpus condition differs from runner")
    keys = ("server_affinity_mask", "bot_affinity_mask")
    if any(key not in manifest for key in keys):
        raise ValueError("child manifest is missing CPU affinity masks")
    masks = tuple(manifest[key] for key in keys)
    if split_cpus:
        if any(type(mask) is not int or mask <= 0 for mask in masks) or masks[0] & masks[1]:
            raise ValueError("split-cpus requires nonzero, disjoint integer CPU affinity masks")
    elif any(mask is not None for mask in masks):
        raise ValueError("split-cpus OFF requires null CPU affinity masks")
    if expected_masks is not None and masks != expected_masks:
        raise ValueError("CPU affinity masks changed between trials")
    return masks


def stability_decision(sets):
    if len(sets) != 3:
        raise ValueError("three complete sets required")
    if any(len(group) != 3 for group in sets):
        raise ValueError("three trials per set required")
    if any(value <= 0 for group in sets for value in group):
        raise ValueError("positive p99 required")
    medians = [statistics.median(group) for group in sets]
    # セット中央値だけで悪い試行を隠さず、異なるセットの試行間比も判定する。
    cross_set_ratio = max(max(first) / min(second) for i, first in enumerate(sets)
                          for j, second in enumerate(sets) if i != j)
    return {"set_median_p99_ms": medians, "set_median_ratio": max(medians) / min(medians),
            "cross_set_trial_ratio": cross_set_ratio,
            "p99_min_ms": min(map(min, sets)), "p99_max_ms": max(map(max, sets)),
            "threshold": 2, "stop_before_phase2_features": cross_set_ratio >= 2,
            "rule": "Stop if any p99 pair from different sets has max/min >= 2; also report median ratio."}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-root", type=Path, default=ROOT / "Artifacts/GoBattle")
    parser.add_argument("--set-gap-seconds", type=float, default=180)
    parser.add_argument("--server-binary", type=Path)
    parser.add_argument("--bot-binary", type=Path)
    parser.add_argument("--base-flag", action="append", default=[])
    parser.add_argument("--split-cpus", action="store_true",
                        help="Windows: disjoint logical CPU masks for server and bots")
    parser.add_argument("--label", default="phase2")
    args = parser.parse_args()
    if args.split_cpus and os.name != "nt":
        parser.error("split-cpus currently supports Windows only")
    if "split-cpus" in args.base_flag:
        parser.error("use --split-cpus, not --base-flag split-cpus")
    if args.set_gap_seconds < 120:
        parser.error("set-gap-seconds must be at least 120")
    output_root = args.output_root.resolve()
    output = output_root / "measurements" / datetime.datetime.now().strftime(args.label + "-stability-%Y%m%d-%H%M%S")
    output.mkdir(parents=True, exist_ok=False)
    binary_dir = output_root / "bin" / output.name
    binary_dir.mkdir(parents=True, exist_ok=False)
    suffix = ".exe" if os.name == "nt" else ""
    battle = args.server_binary.resolve() if args.server_binary else binary_dir / ("gobattle" + suffix)
    bots = args.bot_binary.resolve() if args.bot_binary else binary_dir / ("loadbot" + suffix)
    if not args.server_binary:
        command(["go", "build", "-o", str(battle), "./cmd/gobattle"])
    if not args.bot_binary:
        command(["go", "build", "-o", str(bots), "./cmd/loadbot"])
    hashes = {"server": hashlib.sha256(battle.read_bytes()).hexdigest(), "bots": hashlib.sha256(bots.read_bytes()).hexdigest()}
    manifest = {"started_utc": utc_now(), "binary_sha256": hashes, "set_gap_seconds": args.set_gap_seconds,
                "output_root": str(output_root), "output": str(output), "split_cpus": args.split_cpus,
                "base_flags": args.base_flag, "sets": [], "status": "running"}
    manifest_path = output / "stability.json"
    manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"stability output: {output}", flush=True)
    p99_sets = []
    affinity_masks = None
    for index in range(1, 4):
        directory = output / f"set-{index}"
        started = utc_now()
        arguments = [sys.executable, str(MODULE / "tests/load_baseline.py"), "--output-root", str(output_root),
                     "--output", str(directory), "--server-binary", str(battle), "--bot-binary", str(bots),
                     "--counts", "100", "--repeats", "3", "--measure", "30", "--warmup", "5",
                     "--combat-events", "quantized", "--test-snapshot-budget", "--test-map", "flat500", "--profile", "compact"]
        if args.split_cpus:
            arguments.append("--split-cpus")
        arguments.extend("--" + flag for flag in args.base_flag)
        with (output / f"set-{index}-runner.txt").open("w", encoding="utf-8") as log:
            subprocess.run(arguments, cwd=MODULE, stdout=log, stderr=subprocess.STDOUT,
                           check=True, timeout=240, **HIDDEN)
        details = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
        affinity_masks = validate_cpu_split(details, args.split_cpus, affinity_masks)
        if details["server_binary_sha256"] != hashes["server"]:
            raise RuntimeError("server binary changed")
        if details["bot_binary_sha256"] != hashes["bots"]:
            raise RuntimeError("bot binary changed")
        if len(details["runs"]) != 3:
            raise RuntimeError("incomplete set")
        for trial in details["trial_environment"]:
            monitor = trial["process_monitor"]
            if monitor["errors"]:
                raise RuntimeError("process monitoring failed; inspect manifest")
            if len(monitor["samples"]) < 9:
                raise RuntimeError("insufficient process samples")
        p99 = [run["fixed_p99_ms"] for run in details["runs"]]
        p99_sets.append(p99)
        record = {"set": index, "started_utc": started, "ended_utc": utc_now(), "p99_ms": p99,
                  "server_affinity_mask": affinity_masks[0], "bot_affinity_mask": affinity_masks[1]}
        manifest["sets"].append(record)
        manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        print(json.dumps(record), flush=True)
        if index < 3:
            # runnerの待機中は子プロセスを残さない。進捗確認を妨げない短い待機に分ける。
            deadline = time.monotonic() + args.set_gap_seconds
            print(f"cooldown {args.set_gap_seconds:g}s", flush=True)
            while time.monotonic() < deadline:
                time.sleep(min(10, max(0, deadline - time.monotonic())))
    manifest["decision"] = stability_decision(p99_sets)
    manifest["status"] = "completed"
    manifest["ended_utc"] = utc_now()
    manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps(manifest["decision"]), flush=True)


if __name__ == "__main__":
    main()
