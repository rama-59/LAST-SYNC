"""Runner contract tests. All subprocesses, builds and cooldowns are mocked."""
from contextlib import ExitStack, redirect_stderr, redirect_stdout
import hashlib
import io
import itertools
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

import phase2_ab
import phase2_stability
import phase2_stability_report
from load_baseline import ROOT
from phase2_stability import stability_decision, validate_cpu_split


class CpuSplitValidationTests(unittest.TestCase):
    def test_valid_conditions_and_legacy_child_without_flag(self):
        for split, masks in ((False, (None, None)), (True, (3, 12))):
            manifest = dict(zip(("server_affinity_mask", "bot_affinity_mask"), masks))
            self.assertEqual(validate_cpu_split(manifest, split), masks)
            manifest["split_cpus"] = split
            self.assertEqual(validate_cpu_split(manifest, split, masks), masks)

    def test_rejects_missing_invalid_overlapping_and_mismatched_masks(self):
        invalid = [
            ({}, False),
            ({"server_affinity_mask": None}, False),
            ({"server_affinity_mask": None, "bot_affinity_mask": None}, True),
        ]
        for masks in ((0, 2), (-1, 2), (1, 3), (True, 2), (1.0, 2), ("1", 2), (1, None)):
            invalid.append((dict(zip(("server_affinity_mask", "bot_affinity_mask"), masks)), True))
        for masks in ((1, 2), (0, 0), (None, 2), (False, None)):
            invalid.append((dict(zip(("server_affinity_mask", "bot_affinity_mask"), masks)), False))
        for manifest, split in invalid:
            with self.subTest(manifest=manifest, split=split), self.assertRaises(ValueError):
                validate_cpu_split(manifest, split)

    def test_rejects_nonboolean_flags_and_changed_partitions(self):
        manifest = {"server_affinity_mask": 3, "bot_affinity_mask": 12}
        for flag in ("false", None, 0, 1):
            with self.subTest(flag=flag), self.assertRaisesRegex(ValueError, "boolean"):
                validate_cpu_split(manifest, flag)
        for flag in (False, "true", 1):
            with self.subTest(child_flag=flag), self.assertRaisesRegex(ValueError, "condition"):
                validate_cpu_split(dict(manifest, split_cpus=flag), True)
        with self.assertRaisesRegex(ValueError, "changed"):
            validate_cpu_split(manifest, True, (1, 14))


class RunnerTests(unittest.TestCase):
    def setUp(self):
        artifacts = ROOT / "Artifacts/GoBattle/measurements"
        artifacts.mkdir(parents=True, exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(prefix="runner-unit-", dir=artifacts)
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.server = self.root / "server.fixture"
        self.bot = self.root / "bot.fixture"
        self.server.write_bytes(b"fixed server fixture, never executed")
        self.bot.write_bytes(b"fixed bot fixture, never executed")
        self.server_hash = hashlib.sha256(self.server.read_bytes()).hexdigest()
        self.bot_hash = hashlib.sha256(self.bot.read_bytes()).hexdigest()
        self.calls = []

    def run_runner(self, module, split=False, start_on=False, mutate=None):
        output_root = self.root / "output"
        argv = [module.__name__, "--output-root", str(output_root),
                "--server-binary", str(self.server), "--bot-binary", str(self.bot),
                "--base-flag", "snapshot-stagger"]
        if split:
            argv.append("--split-cpus")
        if module is phase2_stability:
            argv += ["--set-gap-seconds", "120"]
        else:
            argv += ["--feature", "snapshot-delta", "--pairs", "3"]
            if start_on:
                argv.append("--start-on")

        def run_child(arguments, **kwargs):
            self.calls.append(arguments)
            self.assertEqual(Path(arguments[1]).name, "load_baseline.py")
            self.assertEqual(arguments[arguments.index("--counts") + 1], "100")
            self.assertEqual(arguments[arguments.index("--measure") + 1], "30")
            self.assertEqual(arguments[arguments.index("--warmup") + 1], "5")
            self.assertEqual(arguments[arguments.index("--server-binary") + 1], str(self.server))
            self.assertEqual(arguments[arguments.index("--bot-binary") + 1], str(self.bot))
            self.assertIn("--snapshot-stagger", arguments)
            count = int(arguments[arguments.index("--repeats") + 1])
            directory = Path(arguments[arguments.index("--output") + 1])
            directory.mkdir(parents=True)
            manifest = {
                "server_binary_sha256": self.server_hash, "bot_binary_sha256": self.bot_hash,
                "server_affinity_mask": 3 if split else None,
                "bot_affinity_mask": 12 if split else None,
                "runs": [{"fixed_p99_ms": 5} for _ in range(count)],
                "trial_environment": [{"process_monitor": {"errors": [], "samples": [{}] * 9}}
                                      for _ in range(count)],
            }
            if mutate:
                mutate(manifest, len(self.calls))
            (directory / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

        with ExitStack() as stack:
            stack.enter_context(mock.patch.object(module.sys, "argv", argv))
            stack.enter_context(mock.patch.object(module, "os", SimpleNamespace(name="nt")))
            stack.enter_context(mock.patch.object(module.subprocess, "run", side_effect=run_child))
            build = stack.enter_context(mock.patch.object(module, "command", side_effect=AssertionError("unexpected build")))
            if module is phase2_stability:
                stack.enter_context(mock.patch.object(module, "time", SimpleNamespace(
                    monotonic=mock.Mock(side_effect=itertools.count(0, 121)),
                    sleep=mock.Mock(side_effect=AssertionError("unexpected cooldown sleep")))))
            stack.enter_context(redirect_stdout(io.StringIO()))
            module.main()
            build.assert_not_called()
        filename = "stability.json" if module is phase2_stability else "ab.json"
        return json.loads(next(output_root.glob("measurements/*/" + filename)).read_text(encoding="utf-8"))

    def test_stability_forwards_condition_to_all_nine_trials(self):
        result = self.run_runner(phase2_stability, split=True)
        self.assertEqual(len(self.calls), 3)
        self.assertTrue(all(call.count("--split-cpus") == 1 for call in self.calls))
        self.assertTrue(all(call[call.index("--repeats") + 1] == "3" for call in self.calls))
        self.assertTrue(result["split_cpus"])
        self.assertEqual(result["output_root"], str(self.root / "output"))
        self.assertEqual([item["set"] for item in result["sets"]], [1, 2, 3])
        self.assertTrue(all(item["server_affinity_mask"] == 3 and item["bot_affinity_mask"] == 12
                            for item in result["sets"]))
        self.assertEqual(result["decision"], stability_decision([[5, 5, 5]] * 3))
        self.assertEqual(result["status"], "completed")

    def test_stability_default_remains_unsplit(self):
        result = self.run_runner(phase2_stability)
        self.assertFalse(result["split_cpus"])
        self.assertEqual(len(self.calls), 3)
        self.assertTrue(all("--split-cpus" not in call for call in self.calls))
        self.assertTrue(all(item["server_affinity_mask"] is None and item["bot_affinity_mask"] is None
                            for item in result["sets"]))

    def test_ab_forwards_condition_and_preserves_default_order(self):
        result = self.run_runner(phase2_ab, split=True)
        self.assertTrue(result["split_cpus"])
        self.assertEqual(result["output_root"], str(self.root / "output"))
        self.assertEqual(len(self.calls), 6)
        self.assertTrue(all(call.count("--split-cpus") == 1 for call in self.calls))
        self.assertTrue(all(call[call.index("--repeats") + 1] == "1" for call in self.calls))
        self.assertEqual([item["enabled"] for item in result["runs"]], [False, True] * 3)
        self.assertEqual(["--snapshot-delta" in call for call in self.calls], [False, True] * 3)
        self.assertTrue(all(item["server_affinity_mask"] == 3 and item["bot_affinity_mask"] == 12
                            for item in result["runs"]))

    def test_ab_default_unsplit_and_start_on_order(self):
        result = self.run_runner(phase2_ab, start_on=True)
        self.assertFalse(result["split_cpus"])
        self.assertEqual(len(self.calls), 6)
        self.assertTrue(all("--split-cpus" not in call for call in self.calls))
        self.assertEqual([item["enabled"] for item in result["runs"]], [True, False] * 3)
        self.assertEqual(["--snapshot-delta" in call for call in self.calls], [True, False] * 3)
        self.assertTrue(all(item["server_affinity_mask"] is None and item["bot_affinity_mask"] is None
                            for item in result["runs"]))

    def test_both_runners_stop_before_next_child_on_inconsistent_masks(self):
        for module in (phase2_stability, phase2_ab):
            with self.subTest(module=module.__name__):
                self.calls = []
                with self.assertRaisesRegex(ValueError, "null"):
                    self.run_runner(module, mutate=lambda manifest, _: manifest.update(server_affinity_mask=3))
                self.assertEqual(len(self.calls), 1)

    def test_ab_rejects_bot_binary_changes(self):
        with self.assertRaisesRegex(RuntimeError, "bot binary changed"):
            self.run_runner(phase2_ab, mutate=lambda manifest, _: manifest.update(bot_binary_sha256="changed"))
        self.assertEqual(len(self.calls), 1)

    def test_both_runners_reject_non_windows_before_creating_output(self):
        for module in (phase2_stability, phase2_ab):
            argv = [module.__name__, "--split-cpus", "--output-root", str(self.root / "must-not-exist")]
            if module is phase2_ab:
                argv += ["--feature", "snapshot-delta"]
            with self.subTest(module=module.__name__), ExitStack() as stack:
                stack.enter_context(mock.patch.object(module.sys, "argv", argv))
                stack.enter_context(mock.patch.object(module, "os", SimpleNamespace(name="posix")))
                build = stack.enter_context(mock.patch.object(module, "command"))
                child = stack.enter_context(mock.patch.object(module.subprocess, "run"))
                errors = stack.enter_context(redirect_stderr(io.StringIO()))
                with self.assertRaises(SystemExit) as error:
                    module.main()
                self.assertEqual(error.exception.code, 2)
                self.assertIn("Windows only", errors.getvalue())
                build.assert_not_called()
                child.assert_not_called()
                self.assertFalse((self.root / "must-not-exist").exists())

    def test_both_runners_reject_hidden_split_base_flag(self):
        for module in (phase2_stability, phase2_ab):
            argv = [module.__name__, "--base-flag", "split-cpus", "--output-root", str(self.root / "must-not-exist")]
            if module is phase2_ab:
                argv += ["--feature", "snapshot-delta"]
            with self.subTest(module=module.__name__), mock.patch.object(module.sys, "argv", argv), \
                    redirect_stderr(io.StringIO()) as errors:
                with self.assertRaises(SystemExit):
                    module.main()
                self.assertIn("use --split-cpus", errors.getvalue())
                self.assertFalse((self.root / "must-not-exist").exists())


class ReportTests(unittest.TestCase):
    def make_data(self, root, split=False, legacy=False):
        self.output_root = str(root / "actual-benchmark-root")
        gate = {
            "status": "completed", "binary_sha256": {"server": "server-hash", "bots": "bot-hash"},
            "sets": [{"started_utc": "start", "ended_utc": "end"} for _ in range(3)],
            "decision": stability_decision([[5, 5, 5]] * 3), "set_gap_seconds": 120,
        }
        if not legacy:
            gate.update(split_cpus=split, output_root=self.output_root)
        self.data = {"stability.json": gate}
        for index in range(1, 4):
            manifest = {
                "server_binary_sha256": "server-hash", "bot_binary_sha256": "bot-hash",
                "server_affinity_mask": 3 if split else None, "bot_affinity_mask": 12 if split else None,
                "output_root": self.output_root, "trial_environment": [],
            }
            for trial in range(1, 4):
                name = f"attempt-100-run-{trial}"
                manifest["trial_environment"].append({"name": name, "process_monitor": {"samples": [{
                    "since_monitor_start_seconds": 8, "interval_seconds": 3, "top5": [],
                    "utc": "2026-11-11T00:00:08+00:00", "collection_ms": 1, "inaccessible_processes": 0,
                }]}})
                self.data[f"set-{index}/{name}-server.json"] = {
                    "fixed_update_ms": {"p50": 2, "p95": 4, "p99": 5, "max": 6, "count": 100},
                    "diagnostics": {"slow_tick_count_excluding_warmup": 0, "max_excluding_warmup": {
                        "started_at": "2026-11-11T00:00:06+00:00", "tick": 300,
                        "fixed_ms": 6, "snapshot_dispatch_ms": 1, "udp_write_ms_inclusive": 0.2,
                    }},
                }
                self.data[f"set-{index}/{name}-bots.json"] = {"joined": 100}
            self.data[f"set-{index}/manifest.json"] = manifest

    def render(self, split=False, legacy=False, mutate=None):
        root = ROOT / "Artifacts/GoBattle/measurements/report-fixture"
        self.make_data(root, split, legacy)
        if mutate:
            mutate(self.data)
        argv = ["report", "--input", str(root), "--output", str(root / "report.md"), "--phase", "3"]
        with mock.patch.object(phase2_stability_report.sys, "argv", argv), \
                mock.patch.object(phase2_stability_report, "read_json", side_effect=lambda path: self.data[path.relative_to(root).as_posix()]), \
                mock.patch.object(Path, "write_text") as write:
            phase2_stability_report.main()
            write.assert_called_once()
            return write.call_args.args[0]

    def test_report_split_on_wording_masks_and_real_output_root(self):
        report = self.render(split=True)
        self.assertIn("CPU分割: ON", report)
        self.assertIn("論理CPUマスク", report)
        self.assertIn("server=0x3", report)
        self.assertIn("loadbot=0xc", report)
        self.assertIn("実行中だけ", report)
        self.assertIn(self.output_root, report)
        self.assertIn("セット間120秒", report)
        self.assertNotIn("CPU割当は変更していない", report)
        self.assertNotIn("gobattle-bench", report)
        self.assertNotIn("OneDrive外", report)

    def test_report_legacy_missing_flag_is_off_and_uses_child_output_root(self):
        report = self.render(legacy=True)
        self.assertIn("CPU分割: OFF", report)
        self.assertIn("CPU割当は変更していない", report)
        self.assertIn(self.output_root, report)
        self.assertNotIn("CPU分割: ON", report)

    def test_report_explicit_off(self):
        self.assertIn("CPU分割: OFF", self.render())

    def test_report_rejects_mixed_condition_and_changed_partition(self):
        mutations = [
            lambda data: data["set-2/manifest.json"].update(server_affinity_mask=None, bot_affinity_mask=None),
            lambda data: data["set-2/manifest.json"].update(server_affinity_mask=1, bot_affinity_mask=14),
        ]
        for mutate in mutations:
            with self.subTest(mutation=mutate), self.assertRaises(ValueError):
                self.render(split=True, mutate=mutate)

    def test_report_rejects_masks_when_legacy_flag_is_missing(self):
        with self.assertRaisesRegex(ValueError, "null"):
            self.render(split=True, legacy=True)

    def test_report_rejects_mismatched_output_root(self):
        with self.assertRaisesRegex(ValueError, "output root"):
            self.render(mutate=lambda data: data["set-2/manifest.json"].update(output_root="different"))

    def test_report_does_not_invent_missing_output_root(self):
        def remove_roots(data):
            for manifest in data.values():
                manifest.pop("output_root", None)
        report = self.render(legacy=True, mutate=remove_roots)
        self.assertIn("出力ルートは未記録", report)
        self.assertIn("集計元:", report)
        self.assertNotIn("gobattle-bench", report)


if __name__ == "__main__":
    unittest.main()
