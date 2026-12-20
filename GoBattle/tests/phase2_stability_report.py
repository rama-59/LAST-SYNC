"""環境ゲートの9試行とCPU観測を、原本からMarkdownへ集計する。"""
import argparse
from collections import defaultdict
import datetime
import json
from pathlib import Path
import statistics
import sys

sys.dont_write_bytecode = True

from phase2_stability import stability_decision, validate_cpu_split


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def table(headers, rows):
    def cell(value):
        return str(value).replace("|", "\\|").replace("\n", " ")
    return "\n".join(["| " + " | ".join(map(cell, headers)) + " |",
                      "|" + "---|" * len(headers)] +
                     ["| " + " | ".join(map(cell, row)) + " |" for row in rows])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--phase", choices=[2, 3], type=int, default=2)
    args = parser.parse_args()
    root = args.input.resolve()
    gate = read_json(root / "stability.json")
    if gate["status"] != "completed":
        raise ValueError("gate is incomplete")
    split_cpus = gate.get("split_cpus", False)  # Older gate manifests used unchanged affinity.
    affinity_masks = None
    output_root = gate.get("output_root")
    rows, sets, process_rows, maximum_rows = [], [], [], []
    all_samples, all_servers = [], []
    for index in range(1, 4):
        directory = root / f"set-{index}"
        manifest = read_json(directory / "manifest.json")
        affinity_masks = validate_cpu_split(manifest, split_cpus, affinity_masks)
        child_root = manifest.get("output_root")
        if output_root is not None and child_root is not None and output_root != child_root:
            raise ValueError("output root differs between manifests")
        if output_root is None:
            output_root = child_root
        for key, target in (("server_binary_sha256", "server"), ("bot_binary_sha256", "bots")):
            if manifest[key] != gate["binary_sha256"][target]:
                raise ValueError("binary changed between sets")
        group, over, ticks = [], 0, 0
        for trial in range(1, 4):
            name = f"attempt-100-run-{trial}"
            server = read_json(directory / f"{name}-server.json")
            bots = read_json(directory / f"{name}-bots.json")
            env = next(item for item in manifest["trial_environment"] if item["name"] == name)
            stats, diagnostics = server["fixed_update_ms"], server["diagnostics"]
            count = diagnostics["slow_tick_count_excluding_warmup"]
            group.append(stats["p99"])
            over += count
            ticks += stats["count"]
            all_servers.append(server)
            rows.append([f"{index}-{trial}", bots["joined"], *[f"{stats[key]:.4f}" for key in ("p50", "p95", "p99", "max")],
                         f"{count}/{stats['count']}", f"{count / stats['count'] * 100:.3f}%"])
            samples = env["process_monitor"]["samples"]
            all_samples.extend(samples)
            top = defaultdict(list)
            for sample in samples:
                # ウォームアップにかかる窓を、定常期間の集計へ混ぜない。
                if sample["since_monitor_start_seconds"] - sample["interval_seconds"] < 5:
                    continue
                for process in sample["top5"]:
                    top[(process["name"], process["pid"])].append(process["cpu_percent_machine"])
            ranked = sorted(top.items(), key=lambda item: max(item[1]), reverse=True)[:5]
            process_rows.append([f"{index}-{trial}", "; ".join(f"{name}({pid}) {max(values):.3f}%/{len(values)}窓"
                                                              for (name, pid), values in ranked)])
            peak = diagnostics["max_excluding_warmup"]
            at = datetime.datetime.fromisoformat(peak["started_at"])
            covering = []
            for sample in samples:
                end = datetime.datetime.fromisoformat(sample["utc"])
                if end - datetime.timedelta(seconds=sample["interval_seconds"]) <= at <= end:
                    covering.append(sample)
            nearby = "; ".join(f"{row['name']}({row['pid']}) {row['cpu_percent_machine']:.3f}%"
                               for row in covering[0]["top5"]) if covering else "該当窓なし"
            maximum_rows.append([f"{index}-{trial}", peak["tick"], peak["started_at"],
                                 f"{peak['fixed_ms']:.4f}", f"{peak['snapshot_dispatch_ms']:.4f}",
                                 f"{peak['udp_write_ms_inclusive']:.4f}", nearby])
        sets.append(group)
        record = gate["sets"][index - 1]
        process_rows.append([f"セット{index}開始/終了", f"{record['started_utc']} / {record['ended_utc']}"])
    decision = stability_decision(sets)
    if decision != gate["decision"]:
        raise ValueError("gate decision differs from raw results")
    total_ticks = sum(server["fixed_update_ms"]["count"] for server in all_servers)
    total_over = sum(server["diagnostics"]["slow_tick_count_excluding_warmup"] for server in all_servers)
    sections = [f"# フェーズ{args.phase}前提: 測定環境とばらつき確認", "",
                "**環境ゲートで停止。機能のA/B比較には進んでいない。**" if decision["stop_before_phase2_features"] else
                "**環境ゲートの2倍停止条件には該当しない。以降の機能比較は別途報告する。**", "",
                "flat500 / compact / 100人 / 版28。random射撃、入力60Hz、Snapshot20Hz、同一PCのIPv4 loopback。",
                f"各試行30秒計測・先頭5秒除外、3試行×3セット、セット間{gate['set_gap_seconds']:g}秒。",
                (f"CPU分割: ON。起動したサーバー/loadbotの子プロセスに、実行中だけ互いに重ならない論理CPUマスクを適用"
                 f"（server={affinity_masks[0]:#x}、loadbot={affinity_masks[1]:#x}）。" if split_cpus else
                 "CPU分割: OFF（CPU割当は変更していない）。"),
                "このrunnerでは優先度・電源プランを変更していない。",
                "一度ビルドした同一ファイルを9回使用。実行中にサーバー/loadbotのソースやバイナリを変更していない。",
                f"追加フラグ: {gate.get('base_flags', [])}。Phase3ゲートではdelta OFF。",
                (f"出力ルート: `{output_root}`。" if output_root is not None else "出力ルートは未記録。"),
                f"集計元: `{root}`。ソース・初期マップ/設定の読み込み元は元のチェックアウト。",
                "", "## 判定と全試行", "",
                f"p99最小〜最大 **{decision['p99_min_ms']:.4f}〜{decision['p99_max_ms']:.4f}ms**。",
                f"異なるセットの試行間最大比 **{decision['cross_set_trial_ratio']:.3f}倍**、セット中央値最大/最小 **{decision['set_median_ratio']:.3f}倍**。",
                "中央値で一部の悪い試行を隠さないよう、異なるセットの試行同士に2倍以上の差があれば停止する。",
                f"全9試行の予算超過は **{total_over}/{total_ticks}tick ({100 * total_over / total_ticks:.3f}%)**。予算は16.666666ms。", "",
                table(["セット-試行", "接続", "p50 ms", "p95 ms", "p99 ms", "最大ms", "超過/全tick", "超過率"], rows), "",
                table(["セット", "p99最小ms", "p99中央値ms", "p99最大ms"],
                      [[i, f"{min(group):.4f}", f"{statistics.median(group):.4f}", f"{max(group):.4f}"] for i, group in enumerate(sets, 1)]), "",
                "## CPUプロセス記録", "",
                "3秒ごとのCPU時間差を採取。100%は全論理CPUの使用率で、1コアの100%とは異なる。",
                "以下はウォームアップにかからない窓で上位5件に登場したプロセスを、観測最大値順に5件掲載したもの。",
                "`使用率/登場窓数`。全窓平均ではない。PIDを保持し、同名の複数プロセスを合算していない。", "",
                table(["試行", "上位プロセス: 名前(PID)、窓内最大CPU%、登場窓数"], process_rows), "",
                f"全{len(all_samples)}標本。採取時間p50={statistics.median(s['collection_ms'] for s in all_samples):.3f}ms、最大={max(s['collection_ms'] for s in all_samples):.3f}ms。",
                f"取得不能プロセス数は各標本{min(s['inaccessible_processes'] for s in all_samples)}〜{max(s['inaccessible_processes'] for s in all_samples)}。保護プロセス等のCPU時間は未取得で、順位は取得可能な対象に限る。",
                "採取器もCPUを使用する。3秒の平均ではms単位のdeschedule、CPU周波数/温度、DPC/ISR、UDP待ちを特定できない。", "",
                "## 最大tickと同じ時間窓のプロセス", "",
                "UDP writeは他段階の内数。隣接するCPU観測は相関の資料であり、原因の証明ではない。時刻は原本のタイムゾーンを保持。", "",
                table(["試行", "tick", "実時間", "fixed ms", "Snapshot配信ms", "UDP内数ms", "該当する3秒窓の上位5件"], maximum_rows), "",
                "## 原本", "",
                f"- [全セットの判定とSHA-256]({(root / 'stability.json').as_posix()})",
                *[f"- [セット{i} manifest（全CPU標本・電源・OneDrive記録）]({(root / f'set-{i}/manifest.json').as_posix()})" for i in range(1, 4)], "",
                f"Server SHA-256: `{gate['binary_sha256']['server']}`", "",
                f"Bot SHA-256: `{gate['binary_sha256']['bots']}`", "",
                "原本はローカル専用でGit対象外。新しいcloneには含まれない。", ""]
    args.output.write_text("\n".join(sections), encoding="utf-8")


if __name__ == "__main__":
    main()
