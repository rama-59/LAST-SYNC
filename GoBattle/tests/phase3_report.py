"""Phase3の交互A/B原本を集計する。試行p99を混ぜた疑似percentileは作らない。"""
import argparse
from collections import defaultdict
from pathlib import Path
import statistics
import sys

sys.dont_write_bytecode = True
from phase2_stability_report import read_json, table


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    rows, groups, breakdown, history, integrity, environment, rates = [], defaultdict(list), [], [], [], [], []
    hashes = None
    for root in args.input:
        ab = read_json(root / "ab.json")
        pair_hash = (ab["server_sha256"], ab["bot_sha256"])
        if hashes is not None and pair_hash != hashes:
            raise ValueError("different binary across profiles")
        hashes = pair_hash
        if len(ab["runs"]) != 6:
            raise ValueError("three alternating pairs required")
        for index, run in enumerate(ab["runs"]):
            if index and run["enabled"] == ab["runs"][index-1]["enabled"]:
                raise ValueError("order was not alternating")
            directory = root / run["name"]
            manifest = read_json(directory / "manifest.json")
            server = read_json(directory / "attempt-100-run-1-server.json")
            bots = read_json(directory / "attempt-100-run-1-bots.json")
            if manifest["server_binary_sha256"] != hashes[0] or manifest["bot_binary_sha256"] != hashes[1]:
                raise ValueError("manifest binary mismatch")
            if bots["joined"] != 100:
                raise ValueError("not 100 joined")
            name = f"{ab['profile']}/{run['name']}"
            stats, diagnostics = server["fixed_update_ms"], server["diagnostics"]
            seconds = server["measured_seconds"]
            scale = 8 / seconds / 100 / 1000
            peak = max(client["peak_window_kbps"] for client in server["clients"].values())
            mean = server["traffic"]["mean_kbps"] / 100
            command_up = sum(bot["command_packets"]*114 + bot["snapshot_ack_extension_bytes"] for bot in bots["bots"])*8/bots["measured_seconds"]/100/1000
            rates.append([name, f"{server['traffic']['peak_window_kbps']/100:.3f}", f"{peak:.3f}", f"{command_up:.3f}", f"{mean+command_up:.3f}"])
            over = diagnostics["slow_tick_count_excluding_warmup"]
            rows.append([name, f"{mean:.3f}", f"{peak:.3f}", f"{server['visible_other_players']['mean']:.2f}",
                         *[f"{stats[key]:.4f}" for key in ("p50", "p95", "p99", "max")],
                         f"{over}/{stats['count']}", f"{over/stats['count']*100:.3f}%", server["max_udp_datagram_bytes"]])
            groups[(ab["profile"], run["enabled"])].append((mean, peak, stats, over, server))
            for kind, traffic in sorted(server["traffic_by_packet_type"].items(), key=lambda item: int(item[0])):
                breakdown.append([name, f"packet {kind}", f"{traffic['mean_kbps']/100:.3f}",
                                  f"{traffic['packets']/seconds:.1f}"])
            breakdown.append([name, "推計IPv4+UDPヘッダー", f"{server['traffic']['estimated_ip_udp_header_bytes']*scale:.3f}", "—"])
            delta = server["snapshot_delta"]
            if run["enabled"]:
                total = delta["Full"] + delta["Delta"]
                history.append([name, f"{100*delta['Full']/total:.3f}%", f"{100*delta['Periodic']/total:.3f}%",
                                delta["Missing"], delta["Expired"], delta["ScopeChanged"], delta["NotSmaller"],
                                delta["Copy"], delta["BytesPerConnection"], delta["PeakConnections"]])
                for field in ("FullBytes", "DeltaBytes", "CopyBytes", "SnapshotHeaderBytes", "OwnBytes", "BundledEventBytes", "SnapshotEnvelopeBytes"):
                    breakdown.append([name, field + ("（Delta内数）" if field == "CopyBytes" else "（24/34内訳）"),
                                      f"{delta[field]*scale:.3f}", "—"])
            integrity.append([name, sum(bot["delta_pages_restored"] for bot in bots["bots"]),
                              sum(bot["delta_restore_failures"] for bot in bots["bots"]),
                              sum(bot["delta_restore_failures_after_warmup"] for bot in bots["bots"]),
                              sum(bot["invalid_packets"] for bot in bots["bots"]),
                              f"{sum(bot['snapshot_ack_extension_bytes'] for bot in bots['bots'])*8/bots['measured_seconds']/100/1000:.3f}",
                              f"{server['gc_pause_ms']['max']:.4f}",
                              f"{server['heap_samples'][0]['heap_alloc_bytes']/1048576:.2f}→{server['heap_samples'][-1]['heap_alloc_bytes']/1048576:.2f}"])
            environment.append([name, f"[manifest]({(directory/'manifest.json').resolve().as_posix()})"])
    comparison = []
    for (profile, enabled), values in groups.items():
        comparison.append([profile, "ON" if enabled else "OFF", f"{statistics.median(v[0] for v in values):.3f}",
                           f"{max(v[1] for v in values):.3f}",
                           f"{statistics.median(v[2]['p99'] for v in values):.4f}",
                           f"{max(v[2]['max'] for v in values):.4f}",
                           f"{100*sum(v[3] for v in values)/sum(v[2]['count'] for v in values):.3f}%"])
    sections = ["# Phase3 全A/B計測", "", "100人 / flat500 / 版28 / 30秒＋先頭5秒除外。Phase2の5フラグON固定。",
                "平均kbpsはサーバー送信UDPデータ（外側5B含む）/100。上りACKとIP/UDPヘッダーは別記。",
                "ピークは各試行の全接続の1秒窓最大。集約平均/p99は3試行の中央値、最大/ピークは3試行最大。", "",
                table(["配置", "Delta", "平均kbps/体 中央値", "ピークkbps/体", "p99中央値ms", "最大ms", "超過率"], comparison), "",
                table(["試行", "平均kbps/体", "ピークkbps/体", "可視他人数", "p50", "p95", "p99", "最大ms", "超過/全tick", "超過率", "最大UDP B"], rows), "",
                "## ピークと上りCommandの参考値", "", "全体ピーク÷100と個別最大は異なる。Command上りは定常3入力=114B×実送信件数＋ACK追加バイトから算出。",
                "双方向参考値は下りUDP＋上りCommandのみ。上り単独Reliable ACK/基準要求とIP/UDPヘッダーは含まず、全通信量の下限。", "",
                table(["試行", "全体窓ピーク÷100 kbps", "個別窓最大kbps", "上りCommand kbps/体", "双方向参考kbps/体"], rates), "",
                "## Full・基準・固定履歴", "", "Full率・定期Full率は全公開レコードに対する割合。COPYはDelta件数の内数。", "",
                table(["試行", "Full率", "定期Full率", "基準なし", "期限切れ", "可視区間変更", "サイズ逆転", "COPY", "B/接続", "最大履歴接続数"], history), "",
                "## 帯域内訳", "", "packet行が互いに排他的な総帯域。Full等の内訳行はpacket24/34の内数で二重加算しない。", "",
                table(["試行", "種類", "kbps/体", "データグラム/s（全体）"], breakdown), "",
                "## 復号・GC・メモリ", "", "UDP実行では復号失敗数を観測。正本との整数完全一致は決定的な送受信統合テストで検証する。",
                "HeapAllocの始終値だけで長時間リーク不存在は証明しない。履歴サイズは固定配列と上書き/切断テストで確認。", "",
                table(["試行", "復元ページ", "全復元失敗", "定常復元失敗", "不正packet", "ACK追加上りkbps/体", "GC最大ms", "Heap MiB 始→終"], integrity), "",
                "## 原本", "", table(["試行", "CPU上位・電源・OneDrive記録"], environment), "",
                f"Server SHA-256: `{hashes[0]}`", "", f"Bot SHA-256: `{hashes[1]}`", ""]
    args.output.write_text("\n".join(sections), encoding="utf-8")


if __name__ == "__main__":
    main()
