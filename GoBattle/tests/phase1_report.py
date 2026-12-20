"""Phase 1 の48試行を原本JSONから集計し、比較可能なMarkdown表を生成する。"""

import argparse
from collections import defaultdict
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import statistics
from urllib.parse import quote


MODES = {"batched": 27, "quantized": 28}
MAPS = ("flat500", "existing")
PROFILES = ("compact", "uniform", "groups")
PACKET_TYPES = ((12, "旧Snapshot"), (24, "量子化Snapshot"),
                (23, "戦闘イベント束"), (15, "DamageApplied"), (30, "Reliable"))


@dataclass
class Run:
    map_name: str
    profile: str
    mode: str
    count: int
    repeat: int
    server_path: Path
    bots_path: Path
    server: dict
    bots: dict

    @property
    def key(self):
        return self.map_name, self.profile, self.count, self.mode

    @property
    def label(self):
        return f"{self.map_name}/{self.profile}/{self.count}/v{MODES[self.mode]}"

    @property
    def seconds(self):
        return self.server["measured_seconds"]

    @property
    def joined(self):
        return self.bots["joined"]

    def rate(self, traffic, field):
        return traffic.get(field, 0) / self.seconds

    def kbps_client(self, traffic):
        if self.joined == 0:
            return None
        return self.rate(traffic, "udp_bytes") * 8 / 1000 / self.joined


def expected_runs():
    for map_name in MAPS:
        for profile in PROFILES:
            counts = (20, 50, 100) if (map_name, profile) == ("flat500", "compact") else (100,)
            for mode in MODES:
                for count in counts:
                    for repeat in range(1, 4):
                        yield map_name, profile, mode, count, repeat


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def load_runs(root, allow_incomplete):
    runs, missing, manifests = [], [], {}
    expected_paths = set()
    for map_name, profile, mode, count, repeat in expected_runs():
        directory = root / f"{map_name}-{profile}-{mode}"
        prefix = f"attempt-{count}-run-{repeat}"
        server_path = directory / f"{prefix}-server.json"
        bots_path = directory / f"{prefix}-bots.json"
        expected_paths.add(server_path.resolve())
        try:
            server, bots = read_json(server_path), read_json(bots_path)
        except (OSError, json.JSONDecodeError) as error:
            missing.append(f"{directory.name}/{prefix}: {type(error).__name__}")
            continue
        validate_run(server, bots, count, server_path)
        runs.append(Run(map_name, profile, mode, count, repeat,
                        server_path, bots_path, server, bots))
        manifest_path = directory / "manifest.json"
        if directory.name not in manifests:
            try:
                manifest = read_json(manifest_path)
            except (OSError, json.JSONDecodeError):
                manifest = {}
            if manifest:
                for field, value in (("test_map", map_name), ("profile", profile), ("combat_events", mode)):
                    if manifest.get(field) != value:
                        raise ValueError(f"manifest {field} mismatch: {manifest_path}")
            manifests[directory.name] = (manifest_path, manifest)
    unexpected = sorted(path for path in root.glob("*/attempt-*-server.json")
                        if path.resolve() not in expected_paths)
    if unexpected:
        raise ValueError("予定外の試行があります: " + ", ".join(str(path) for path in unexpected))
    if missing and not allow_incomplete:
        raise ValueError(f"48試行が未完了です ({len(runs)}/48)。不足: " + "; ".join(missing))
    if not runs:
        raise ValueError("有効なserver/bots JSONの組がありません")
    return runs, missing, manifests


def validate_run(server, bots, count, path):
    # 欠けた項目をゼロで埋めると改善として誤報するため、基礎計測は必須とする。
    required = ("measured_seconds", "warmup_seconds", "fixed_update_ms", "traffic",
                "traffic_by_packet_type", "diagnostics", "snapshot_payload_bytes",
                "max_udp_datagram_bytes", "timer", "first_log_after_init_ms", "heap_samples", "trace_events", "trace_recipient_targets",
                "damage_events", "damage_recipient_targets", "public_absolute_record_bytes",
                "public_delta_record_bytes", "quantized_shot_bytes", "quantized_snapshot_omitted_entities")
    for field in required:
        if field not in server:
            raise ValueError(f"必須計測 {field} がありません: {path}")
    if not math.isfinite(server["measured_seconds"]) or server["measured_seconds"] <= 0:
        raise ValueError(f"計測時間が不正です: {path}")
    for field in ("count", "mean", "p50", "p95", "p99", "max"):
        if field not in server["fixed_update_ms"]:
            raise ValueError(f"fixed_update_ms.{field} がありません: {path}")
    if "slow_tick_count_excluding_warmup" not in server["diagnostics"]:
        raise ValueError(f"予算超過tick計測がありません: {path}")
    if bots.get("requested") != count or not isinstance(bots.get("bots"), list):
        raise ValueError(f"ボットの要求人数または一覧が不正です: {path}")
    if len(bots["bots"]) != count:
        raise ValueError(f"ボット結果数が不一致です: {path}")


def median(values):
    samples = [value for value in values if value is not None]
    return statistics.median(samples) if samples else None


def fmt(value, digits=3):
    if value is None:
        return "—"
    return f"{value:,.{digits}f}"


def integer(value):
    return f"{value:,}"


def ratio(numerator, denominator):
    return numerator / denominator if denominator else None


def table(headers, rows):
    def cell(value):
        return str(value).replace("|", "\\|").replace("\n", " ")
    lines = ["| " + " | ".join(map(cell, headers)) + " |",
             "| " + " | ".join("---" for _ in headers) + " |"]
    lines.extend("| " + " | ".join(map(cell, row)) + " |" for row in rows)
    return "\n".join(lines)


def source_link(path, output, label):
    relative = Path(os.path.relpath(path.resolve(), output.parent.resolve())).as_posix()
    return f"[{label}]({quote(relative, safe='/.-_')})"


def distribution_summary(runs, field):
    samples = [run.server[field] for run in runs if run.server[field]["count"]]
    count = sum(item["count"] for item in samples)
    mean = ratio(sum(item["count"] * item["mean"] for item in samples), count)
    p50 = median(item["p50"] for item in samples)
    maximum = max((item["max"] for item in samples), default=None)
    return count, mean, p50, maximum


def bot_total(run, field):
    return sum(bot.get(field, 0) for bot in run.bots["bots"])


def sampled_sessions(run):
    # seconds は readyAt（warmup 終了後）起点。warmup を二重に除外しない。
    return [sample["sessions"] for sample in run.server["heap_samples"]
            if sample["seconds"] >= 0]


def final_sessions(run):
    samples = run.server["heap_samples"]
    if not samples:
        return None
    return max(samples, key=lambda sample: sample["seconds"])["sessions"]


def session_range(values):
    values = [value for value in values if value is not None]
    if not values:
        return "—"
    return f"{min(values)}–{max(values)}"


def sessions_match(run):
    samples = sampled_sessions(run)
    return bool(samples) and min(samples) == max(samples) == run.count


def render(runs, missing, manifests, root, output):
    grouped = defaultdict(list)
    for run in runs:
        grouped[run.key].append(run)
    groups = sorted(grouped.values(), key=lambda group: (
        MAPS.index(group[0].map_name), PROFILES.index(group[0].profile),
        group[0].count, MODES[group[0].mode]))
    parts = ["# GoBattle フェーズ1 計測集計", "",
             "**後続の追加検証でtick予算超過を観測した。** 本表の48試行だけでCPU余裕を保証しない。[最終修正後の追加試験と対照測定](GoBattlePhase1AdditionalMeasurements.md)も参照する。", "",
             f"完了した原本JSONの組: **{len(runs)}/48試行**。入力: " + source_link(root, output, root.name) + "。", "",
             "計測原本はArtifacts/GoBattle/以下のローカル生成物で、Git対象外。原本へのリンクは手元に計測データがある環境で開く。集計した本書はdocs/で管理する。", "",
             "対象は flat500/existing × compact/uniform/groups × v27/v28。flat500/compactのみ20・50・100人、その他は100人、各3試行。", "",
             "fixedUpdateのp50/p95/p99は**各試行の分位点の中央値**であり、全tickを併合した分位点ではない。最大値は試行間の最大。予算超過率は超過tick合計÷計測tick合計。帯域・ppsは各試行の実計測秒数で割ってから試行間中央値を取る。", "",
             "帯域はUDPデータグラム本文（外側プロトコル5Bを含む）。IP/UDPヘッダー推定は別列。Ethernet、受信入力、ループバック以外の回線負荷は含まない。kbpsは10進数、/体は実接続人数で割った平均。", "",
             "**比較範囲の差:** v27は全員をシミュレーションするがSnapshot掲載は先頭20人のみ。v28は自分専用部を必ず送り、公開部は外側5Bと最終Reliable用6Bを予約した1,200B予算まで完全なエンティティ単位で掲載する。未掲載は削除を意味しない。正式な分割・AOI・Snapshot ACKは今回の範囲外。"]
    if missing:
        parts += ["", "**未完了データの暫定集計（--allow-incomplete）です。最終結果として使用しないでください。**", "",
                  "不足試行: " + "、".join(item.split(":")[0] for item in missing)]

    environments = []
    for name, (path, manifest) in sorted(manifests.items()):
        if not manifest:
            environments.append([name, "manifest未確定", "—", "—", "—", "—"])
            continue
        affinity = f"server={manifest.get('server_affinity_mask')}, bots={manifest.get('bot_affinity_mask')}"
        if manifest.get("fire_mode") == "random":
            firing = "random: 約20要求/s/体（rate/duty/cycleは不使用）"
        else:
            firing = f"duty: {manifest.get('fire_rate')}要求/s, duty={manifest.get('fire_duty')}, cycle={manifest.get('fire_cycle')}"
        environments.append([source_link(path, output, name),
                             f"{manifest.get('measure_seconds')} / {manifest.get('warmup_seconds')}",
                             manifest.get("placement_seed"),
                             firing,
                             affinity, manifest.get("base_commit", "—")])
    parts += ["", "## 条件と時計", "", "計測秒数 / 除外warmup秒数。CPU maskがNoneならCPU割当の分離は行っていない。", "",
              table(["ジョブ・manifest", "時間(s)", "配置seed", "射撃設定", "CPU割当", "基準commit"], environments)]
    timer_groups = defaultdict(int)
    for run in runs:
        timer = run.server["timer"]
        timer_groups[(timer.get("backend", "不明"), timer.get("counter_frequency_hz"), timer.get("counter_period_ns"))] += 1
    parts += ["", table(["時計backend", "実カウンターHz", "周期ns", "試行数"],
                          [[backend, fmt(frequency, 0), fmt(period), count]
                           for (backend, frequency, period), count in timer_groups.items()]),
              "", "カウンター周期は計測全体の誤差保証ではない。値への下限補正は行わず、fixedUpdateのp50=0は下の検証欄で数える。"]
    first_logs = [run.server["first_log_after_init_ms"] for run in runs]
    parts += ["", f"時刻初期化後の初回ログ呼び出し: 全試行最大 **{fmt(max(first_logs), 6)} ms**、"
              f"1 ms未満 **{sum(value < 1 for value in first_logs)}/{len(runs)}試行**。"
              f"0 ms記録は{sum(value == 0 for value in first_logs)}試行。"]

    timings, bandwidth, types, events, public, shots, integrity, memory = [], [], [], [], [], [], [], []
    for group in groups:
        representative = group[0]
        label = representative.label
        fixed = [run.server["fixed_update_ms"] for run in group]
        tick_count = sum(item["count"] for item in fixed)
        over = sum(run.server["diagnostics"]["slow_tick_count_excluding_warmup"] for run in group)
        timings.append([label, len(group), *(fmt(median(item[key] for item in fixed), 6) for key in ("p50", "p95", "p99")),
                        fmt(max(item["max"] for item in fixed), 6), f"{integer(over)}/{integer(tick_count)}",
                        fmt(100 * over / tick_count if tick_count else None, 5)])
        snapshots = [run.server["traffic_by_packet_type"].get(str(24 if run.mode == "quantized" else 12), {}) for run in group]
        bandwidth.append([label, fmt(median(run.server["snapshot_payload_bytes"]["mean"] for run in group), 2),
                          fmt(median(run.rate(traffic, "packets") for run, traffic in zip(group, snapshots))),
                          fmt(median(run.rate(run.server["traffic"], "udp_bytes") for run in group), 1),
                          fmt(median(run.kbps_client(run.server["traffic"]) for run in group)),
                          fmt(max((client["peak_window_kbps"] for run in group for client in run.server["clients"].values()), default=0)),
                          fmt(median(ratio(run.rate(run.server["traffic"], "estimated_ip_udp_header_bytes") * 8 / 1000, run.joined) for run in group)),
                          fmt(median(run.rate(run.server["traffic"], "packets") for run in group))])
        known_types = {str(kind) for kind, _ in PACKET_TYPES}
        for kind, name in (*PACKET_TYPES, (None, "その他合計")):
            traffic_items = []
            for run in group:
                by_type = run.server["traffic_by_packet_type"]
                if kind is None:
                    traffic = {field: sum(value.get(field, 0) for key, value in by_type.items() if key not in known_types)
                               for field in ("udp_bytes", "packets")}
                else:
                    traffic = by_type.get(str(kind), {})
                traffic_items.append((run, traffic))
            types.append([label, name if kind is None else f"{kind}: {name}",
                          fmt(median(run.kbps_client(traffic) for run, traffic in traffic_items)),
                          fmt(median(run.rate(traffic, "packets") for run, traffic in traffic_items)),
                          fmt(median(run.rate(traffic, "udp_bytes") for run, traffic in traffic_items), 1)])
        trace_events = sum(run.server["trace_events"] for run in group)
        trace_targets = sum(run.server["trace_recipient_targets"] for run in group)
        damage_events = sum(run.server["damage_events"] for run in group)
        damage_targets = sum(run.server["damage_recipient_targets"] for run in group)
        events.append([label, integer(trace_events), fmt(ratio(trace_targets, trace_events)), integer(damage_events),
                       fmt(ratio(damage_targets, damage_events)),
                       fmt(median(run.server["accepted_shots"]/run.seconds for run in group)),
                       integer(sum(run.server["combat_queue_dropped"] for run in group))])
        if representative.mode == "quantized":
            absolute = distribution_summary(group, "public_absolute_record_bytes")
            delta = distribution_summary(group, "public_delta_record_bytes")
            public.append([label, integer(absolute[0]), fmt(absolute[1]), fmt(absolute[3], 0),
                           integer(delta[0]), fmt(delta[1]), fmt(delta[3], 0),
                           integer(sum(run.server["quantized_snapshot_omitted_entities"] for run in group))])
            shot = distribution_summary(group, "quantized_shot_bytes")
            shots.append([label, integer(shot[0]), fmt(shot[1]), fmt(shot[2]), fmt(shot[3], 0),
                          fmt((1-shot[1]/37)*100 if shot[1] is not None else None, 2)])
        clients = [client for run in group for client in run.server["diagnostics"]["simulated_clients"].values()]
        bot_results = [bot for run in group for bot in run.bots["bots"]]
        maintained = [count for run in group for count in sampled_sessions(run)]
        integrity.append([label, f"{min(run.joined for run in group)}–{max(run.joined for run in group)}/{representative.count}",
                          session_range(maintained), session_range(final_sessions(run) for run in group),
                          integer(sum(client["new_inputs"] for client in clients)), sum(client["new_inputs"] == 0 for client in clients),
                          sum(bot.get("joined", False) and bot.get("last_processed_input_sequence", 0) == 0 for bot in bot_results),
                          integer(sum(bot.get("missing_baselines", 0) for bot in bot_results)),
                          integer(sum(bot.get("definitions_received", 0) for bot in bot_results)),
                          integer(sum(bot.get("public_records_applied", 0) for bot in bot_results)),
                          sum(bot.get("invalid_packets", 0) for bot in bot_results), sum(bool(bot.get("error")) for bot in bot_results),
                          max(run.server["max_udp_datagram_bytes"] for run in group),
                          max((bot.get("max_udp_datagram_bytes", 0) for bot in bot_results), default=0)])
        heap = [sample["heap_alloc_bytes"] for run in group for sample in run.server["heap_samples"]]
        memory.append([label, fmt(max(run.server["gc_pause_ms"]["max"] for run in group), 6),
                       sum(run.server["gc_unobserved_cycles"] for run in group),
                       fmt(min(heap)/1048576 if heap else None), fmt(max(heap)/1048576 if heap else None)])

    parts += ["", "## fixedUpdate", "", "単位ms。通常のtick予算は約16.667ms。超過判定にはサーバーの実定数を使用する。", "",
              table(["map/profile/人数/版", "試行", "p50中央値", "p95中央値", "p99中央値", "最大", "超過tick/全tick", "超過率%"], timings),
              "", "## Snapshotと全送信帯域", "",
              "Snapshot本文Bは各試行平均の中央値。Snapshot ppsと全ppsはサーバー全体。体あたりピークは1秒以上の完了窓における各クライアントの最大値で、全試行中の最大を記載する。", "",
              table(["条件", "Snapshot本文B", "Snapshot pps", "全UDP B/s", "平均kbps/体", "最大窓kbps/体", "IP/UDP追加kbps/体(推定)", "全pps"], bandwidth),
              "", "## パケット種類別", "", "B/s・ppsは全受信者への送信合計。Reliable内のSnapshotや対応表はReliable行に含まれ、内側種類へ二重計上しない。", "",
              table(["条件", "種類", "kbps/体", "datagrams/s", "B/s"], types),
              "", "## イベント配信先", "",
              "平均受信者数はΣrecipient_targets÷Σeventsで求めた**論理配信先数**。UDP到達確認・実受信者数ではない。キュー欠落も別列で示す。発射/sはサーバーが受理した全員合計。v28のcombat_queue_droppedはキュー上限超過だけでなく、世代不一致になった古いShotTraceの破棄も含む。", "",
              table(["条件", "ShotTrace件数", "平均配信先/件", "Damage件数", "平均配信先/件", "受理発射/s", "キュー破棄件数"], events),
              "", "## 公開部とShotTraceの符号量", "",
              "公開部の標本は**量子化済み値が変化してキャッシュを作成したとき**のレコード。送信回数で重み付けした平均ではない。dirty比較のヒット数・比較総数は未計測なので、キャッシュ再利用率は算出しない。平均Bはcountで重み付けし、maxは全試行最大。省略数は受信者別Snapshotで掲載できなかったエンティティの累積。", "",
              table(["条件", "絶対値標本数", "絶対値平均B", "絶対値最大B", "差分標本数", "差分平均B", "差分最大B", "省略エンティティ累積"], public),
              "", "ShotTraceの平均は生成標本数で重み付け、p50は試行分位点の中央値。外側ヘッダー・束エントリの費用は含まない。削減率が負なら37Bより大きい。", "",
              table(["条件", "Shot標本数", "平均B", "p50中央値B", "最大B", "37B比削減率%"], shots),
              "", "## 接続・復元・サイズ検証", "",
              "接続成立累積はbot.Joined（過去に一度でも接続成立するとtrueのまま）。維持人数はwarmup終了後の全heap_samplesにあるsessionsのmin–max。secondsはwarmup終了時を0とするため、追加のwarmup除外は行わない。最終人数は各試行の最後のheap標本のsessionsのmin–max。これは約1秒ごとの観測であり、標本間の一時的な切断まで保証しない。", "",
              "入力件数はサーバー計測区間内の新入力。対応表受信数・MissingBaselineはボット実行全体（warmupを含む）、公開部適用数はwarmup除外後。MissingBaselineが発生した回数だけでは永続的不一致を意味しない。v27の先頭20人以外でprocessed seqが0なのは既知の未掲載条件。v28でも16bit連番0自体はラップ時には合法だが、この短時間試験では受領不足の確認材料になる。", "",
              table(["条件", "接続成立累積min–max/要求", "維持人数min–max", "最終人数min–max", "新入力合計", "入力0人(延べ)", "seq0人(延べ)", "基準不足", "定義受信", "公開部適用", "不正packet", "bot error", "送信最大B", "受信最大B"], integrity),
              "", "## GC・メモリ", "", "heapは計測窓中の観測範囲。30秒程度の範囲だけで長時間リークの不存在は判定しない。GC停止時間はruntime計測でありQPCタイマーによる再測定ではない。", "",
              table(["条件", "GC最大ms", "未観測GC数", "HeapAlloc最小MiB", "HeapAlloc最大MiB"], memory)]

    zero_p50 = sum(run.server["fixed_update_ms"]["p50"] <= 0 for run in runs)
    oversize = sum(max(run.server["max_udp_datagram_bytes"], max((bot.get("max_udp_datagram_bytes", 0) for bot in run.bots["bots"]), default=0)) > 1200 for run in runs)
    maintained_matches = sum(sessions_match(run) for run in runs)
    final_matches = sum(final_sessions(run) == run.count for run in runs)
    parts += ["", f"検証集計: fixedUpdate p50≤0は{zero_p50}試行、送受信最大1,200B超は{oversize}試行。",
              "", f"接続維持: warmup終了後の全heap標本のsessions最小・最大が要求人数と一致した試行は **{maintained_matches}/{len(runs)}**、"
              f"最終heap標本が一致した試行は **{final_matches}/{len(runs)}**。予定は48試行。"
              "対象標本なしは一致件数に含めない。"]
    appendix = []
    for group in groups:
        for run in sorted(group, key=lambda item: item.repeat):
            fixed = run.server["fixed_update_ms"]
            over = run.server["diagnostics"]["slow_tick_count_excluding_warmup"]
            appendix.append([f"{run.label}/run{run.repeat}", fmt(run.seconds),
                             *(fmt(fixed[key], 6) for key in ("p50", "p95", "p99", "max")),
                             f"{over}/{fixed['count']}", fmt(100*over/fixed["count"] if fixed["count"] else None, 5),
                             fmt(run.kbps_client(run.server["traffic"])),
                             fmt(run.rate(run.server["traffic"], "packets")),
                             run.server["max_udp_datagram_bytes"],
                             session_range(sampled_sessions(run)), final_sessions(run),
                             fmt(run.server["first_log_after_init_ms"], 6),
                             source_link(run.server_path, output, "server") + " / " + source_link(run.bots_path, output, "bots")])
    parts += ["", "## 試行別原本と数値", "", "この表の分位点は各原本の値。各リンクから全フィールド・クライアント別通信量・遅延tickの時刻と内訳を確認できる。", "",
              table(["試行", "計測s", "p50 ms", "p95 ms", "p99 ms", "最大ms", "超過/全tick", "超過率%", "kbps/体", "全pps", "最大B", "維持人数min–max", "最終人数", "初回ログms", "原本"], appendix)]
    return "\n".join(parts) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True, help="12ジョブのディレクトリを含む計測matrix root")
    parser.add_argument("--output", type=Path, required=True, help="生成するMarkdownのパス")
    parser.add_argument("--allow-incomplete", action="store_true", help="未完了を明記した暫定集計のみ許可する")
    args = parser.parse_args()
    try:
        runs, missing, manifests = load_runs(args.input.resolve(), args.allow_incomplete)
        markdown = render(runs, missing, manifests, args.input.resolve(), args.output.resolve())
    except (ValueError, KeyError, TypeError) as error:
        parser.error(str(error))
    # 読取り・検証・集計が成功するまでは、既存の最終報告を書き換えない。
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(markdown, encoding="utf-8")
    print(f"{len(runs)}/48 runs -> {args.output}")


if __name__ == "__main__":
    main()
