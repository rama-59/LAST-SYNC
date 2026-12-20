"""機能ごとの交互A/B原本を、集約表と全試行表へまとめる。"""
import argparse
import json
from pathlib import Path
import statistics
import sys

sys.dont_write_bytecode = True

from phase2_stability_report import table


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ab", type=Path, action="append", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    summary, individual, delivery, sources = [], [], [], []
    for root in args.ab:
        comparison = read_json(root / "ab.json")
        if len(comparison["runs"]) < 6:
            raise ValueError("incomplete A/B")
        groups = {False: [], True: []}
        label = comparison["feature"] + "/" + comparison["profile"]
        for record in comparison["runs"]:
            directory = root / record["name"]
            server = read_json(directory / "attempt-100-run-1-server.json")
            bots = read_json(directory / "attempt-100-run-1-bots.json")
            manifest = read_json(directory / "manifest.json")
            if manifest["server_binary_sha256"] != comparison["server_sha256"]:
                raise ValueError("different server binaries in comparison")
            if bots["joined"] != 100:
                raise ValueError("not all clients joined")
            if server["max_udp_datagram_bytes"] > 1200:
                raise ValueError("oversize datagram")
            fixed, diagnostics = server["fixed_update_ms"], server["diagnostics"]
            visible = server.get("visible_other_players", {}).get("mean")
            row = {"fixed": fixed, "over": diagnostics["slow_tick_count_excluding_warmup"],
                   "writes": server["udp_writes_per_snapshot_tick"]["mean"],
                   "kbps": server["traffic"]["mean_kbps"] / 100,
                   "visible": visible, "dropped": server["combat_queue_dropped"],
                   "overflow": server.get("combat_queue_overflow", 0),
                   "fallback": server.get("event_bundle_fallbacks", 0),
                   "trace_targets": server["trace_recipient_targets"] / max(server["trace_events"], 1),
                   "datagrams": server["traffic"]["packets"] / server["measured_seconds"],
                   "missing": sum(bot["missing_baselines"] for bot in bots["bots"]),
                   "missing_steady": sum(bot.get("missing_baselines_after_warmup", 0) for bot in bots["bots"]),
                   "trace_received": sum(bot["shot_traces"] for bot in bots["bots"]),
                   "max_packet": server["max_udp_datagram_bytes"]}
            groups[record["enabled"]].append(row)
            individual.append([label, record["name"], *[f"{fixed[key]:.4f}" for key in ("p50", "p95", "p99", "max")],
                               f"{row['over']}/{fixed['count']}", f"{100 * row['over'] / fixed['count']:.3f}%",
                               f"{row['writes']:.2f}", f"{row['kbps']:.3f}",
                               "—" if visible is None else f"{visible:.2f}", row["dropped"], row["trace_received"], row["max_packet"]])
        for enabled, rows in groups.items():
            over, ticks = sum(row["over"] for row in rows), sum(row["fixed"]["count"] for row in rows)
            visible = [row["visible"] for row in rows if row["visible"] is not None]
            summary.append([label, "ON" if enabled else "OFF", len(rows),
                            *[f"{statistics.median(row['fixed'][key] for row in rows):.4f}" for key in ("p50", "p95", "p99")],
                            f"{max(row['fixed']['max'] for row in rows):.4f}", f"{over}/{ticks} ({100 * over / ticks:.3f}%)",
                            f"{statistics.median(row['writes'] for row in rows):.2f}",
                            f"{statistics.median(row['kbps'] for row in rows):.3f}",
                            f"{statistics.median(visible):.2f}" if visible else "—",
                            f"{min(row['dropped'] for row in rows)}〜{max(row['dropped'] for row in rows)}"])
            delivery.append([label, "ON" if enabled else "OFF",
                             f"{statistics.median(row['datagrams'] for row in rows):.2f}",
                             f"{statistics.median(row['trace_targets'] for row in rows):.2f}",
                             sum(row['overflow'] for row in rows), sum(row['fallback'] for row in rows),
                             sum(row['missing'] for row in rows), sum(row['missing_steady'] for row in rows)])
        sources.append(f"- [{label}]({(root.resolve() / 'ab.json').as_posix()}): 基本ONフラグ `{comparison['base_flags']}`、Server SHA-256 `{comparison['server_sha256']}`")
    text = ["# フェーズ2: 交互A/B計測", "",
            "全試行flat500・100人・版28、30秒計測＋先頭5秒除外。同一PC/loopback、CPU割当変更なし。",
            "比較単位内では同じバイナリ・環境記録設定を使い、OFF/ONを交互に3組反復する。比較単位間の絶対性能は環境変動も含む。", "",
            "集約のp50/p95/p99、書込回数、kbpsは各3試行の値の中央値。最大は全3試行の最大、超過率はtick件数で集計。",
            "書込/送信tickはSnapshotを送るfixedUpdate内の全UDP書込（Reliable・即時Damageも含む）。受信ハンドラからの書込は含まない。",
            "kbps/体は実UDPバイト（外側5B込み、IP/UDPヘッダー除外）÷100。可視人数は自分を除く選択人数で、定義ACK待ちを含む。",
            "破棄は受信者ごとのTraceキュー項目数で、ウォームアップも含む全実行期間。1発の射撃数や通信回線のロス率ではない。", "",
            table(["比較/配置", "設定", "試行", "p50 ms", "p95 ms", "p99 ms", "最大ms", "超過/全tick", "書込/送信tick", "kbps/体", "可視他人数", "キュー破棄範囲"], summary), "",
            "## 配信・基準不足", "",
            "データグラム/秒・Trace平均受信対象数は3試行の中央値。他の列は3試行の合計。対象数は送信先選択時の値で、受信確認数ではない。",
            "上限破棄はキュー容量超過だけを数える。上の全破棄にはAOI退場・世代変更による不要化も含む。別送は同梱余地不足時の追加CombatEvents送信回数（定常区間）。", "",
            table(["比較/配置", "設定", "datagrams/s", "Trace平均受信対象", "キュー上限破棄", "余り別送", "基準不足(全期間)", "基準不足(5秒後)"], delivery), "",
            "## 全試行", "",
            table(["比較/配置", "順序", "p50 ms", "p95 ms", "p99 ms", "最大ms", "超過/全tick", "超過率", "書込/送信tick", "kbps/体", "可視他人数", "キュー破棄", "Trace受信総数", "最大UDP B"], individual), "",
            "## ローカル原本", "", *sources, "", "各子フォルダーのmanifestに全コマンド・CPU上位5件・電源・OneDriveの観測を保存。原本はGit対象外。", ""]
    args.output.write_text("\n".join(text), encoding="utf-8")


if __name__ == "__main__":
    main()
