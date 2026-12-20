import unittest

from bench_environment import cpu_deltas
from phase2_stability import stability_decision


class EnvironmentTests(unittest.TestCase):
    def test_cpu_uses_interval_and_machine_capacity(self):
        before = {7: {"identity": 123, "cpu_seconds": 1}}
        after = {7: {"identity": 123, "cpu_seconds": 3, "name": "server"}}
        self.assertEqual(cpu_deltas(before, after, 2, 4)[0]["cpu_percent_machine"], 25)

    def test_reused_new_and_exited_pids_are_not_spikes(self):
        before = {1: {"identity": 10, "cpu_seconds": 5}, 3: {"identity": 30, "cpu_seconds": 4}}
        after = {1: {"identity": 20, "cpu_seconds": 100, "name": "reused"},
                 2: {"identity": 40, "cpu_seconds": 50, "name": "new"}}
        self.assertEqual(cpu_deltas(before, after, 3, 8), [])

    def test_gate_does_not_hide_trial_with_medians(self):
        decision = stability_decision([[5, 5, 5], [5, 5, 10], [5, 5, 5]])
        self.assertEqual(decision["set_median_ratio"], 1)
        self.assertTrue(decision["stop_before_phase2_features"])
        self.assertFalse(stability_decision([[5, 6, 7], [6, 7, 8], [7, 8, 9]])["stop_before_phase2_features"])

    def test_incomplete_gate_is_not_a_pass(self):
        with self.assertRaises(ValueError):
            stability_decision([[5, 6, 7], [6, 7, 8]])


if __name__ == "__main__":
    unittest.main()
