"""同一バイナリの機能OFF/ONを交互に測る。1回の呼出しは一つの機能だけを比較。"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

sys.dont_write_bytecode = True

from bench_environment import utc_now
from load_baseline import MODULE, ROOT, HIDDEN, command
from phase2_stability import validate_cpu_split


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-root", type=Path, default=ROOT / "Artifacts/GoBattle")
    parser.add_argument("--feature", choices=["snapshot-stagger", "snapshot-events", "snapshot-split", "write-batch"], required=True)
    parser.add_argument("--build-tags", default="")
    parser.add_argument("--base-flag", action="append", default=[])
    parser.add_argument("--profile", choices=["compact", "uniform", "groups"], default="compact")
    parser.add_argument("--pairs", type=int, default=3)
    parser.add_argument("--start-on", action="store_true")
    parser.add_argument("--server-binary", type=Path)
    parser.add_argument("--bot-binary", type=Path)
    parser.add_argument("--split-cpus", action="store_true",
                        help="Windows: disjoint logical CPU masks for server and bots")
    parser.add_argument("--label", default="phase2")
    args = parser.parse_args()
    if args.split_cpus and os.name != "nt":
        parser.error("split-cpus currently supports Windows only")
    if "split-cpus" in args.base_flag:
        parser.error("use --split-cpus, not --base-flag split-cpus")
    if args.feature in args.base_flag:
        parser.error("feature cannot also be a base-flag")
    if args.pairs < 3:
        parser.error("at least three pairs required")
    root = args.output_root.resolve()
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    output = root / "measurements" / f"{args.label}-{args.feature}-{args.profile}-{stamp}"
    output.mkdir(parents=True, exist_ok=False)
    binaries = root / "bin" / output.name
    binaries.mkdir(parents=True, exist_ok=False)
    suffix = ".exe" if os.name == "nt" else ""
    battle, bots = binaries / ("gobattle" + suffix), binaries / ("loadbot" + suffix)
    if args.server_binary:
        battle = args.server_binary.resolve()
    else:
        command(["go", "build", "-tags", args.build_tags, "-o", str(battle), "./cmd/gobattle"])
    if args.bot_binary:
        bots = args.bot_binary.resolve()
    else:
        command(["go", "build", "-o", str(bots), "./cmd/loadbot"])
    result = {"started_utc": utc_now(), "feature": args.feature, "base_flags": args.base_flag, "build_tags": args.build_tags,
              "profile": args.profile, "server_sha256": hashlib.sha256(battle.read_bytes()).hexdigest(),
              "bot_sha256": hashlib.sha256(bots.read_bytes()).hexdigest(),
              "output_root": str(root), "output": str(output), "split_cpus": args.split_cpus, "runs": []}
    print(f"A/B output: {output}", flush=True)
    affinity_masks = None
    for index in range(args.pairs * 2):
        enabled = bool(index % 2) != args.start_on
        name = f"{index + 1:02d}-{'on' if enabled else 'off'}"
        directory = output / name
        flags = args.base_flag + ([args.feature] if enabled else [])
        arguments = [sys.executable, str(MODULE / "tests/load_baseline.py"), "--output-root", str(root),
                     "--output", str(directory), "--server-binary", str(battle), "--bot-binary", str(bots),
                     "--counts", "100", "--repeats", "1", "--measure", "30", "--warmup", "5",
                     "--combat-events", "quantized", "--test-snapshot-budget", "--test-map", "flat500", "--profile", args.profile]
        if args.split_cpus:
            arguments.append("--split-cpus")
        arguments.extend("--" + flag for flag in flags)
        with (output / f"{name}-runner.txt").open("w", encoding="utf-8") as log:
            subprocess.run(arguments, cwd=MODULE, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=100, **HIDDEN)
        manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
        affinity_masks = validate_cpu_split(manifest, args.split_cpus, affinity_masks)
        if manifest["server_binary_sha256"] != result["server_sha256"]:
            raise RuntimeError("binary changed")
        if manifest["bot_binary_sha256"] != result["bot_sha256"]:
            raise RuntimeError("bot binary changed")
        result["runs"].append({"name": name, "enabled": enabled, "p99_ms": manifest["runs"][0]["fixed_p99_ms"],
                               "server_affinity_mask": affinity_masks[0], "bot_affinity_mask": affinity_masks[1]})
        (output / "ab.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
        print(json.dumps(result["runs"][-1]), flush=True)


if __name__ == "__main__":
    main()
