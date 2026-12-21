import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest


script = Path(__file__).resolve().parents[1] / "scripts" / "check-game-m0.py"
verifier = runpy.run_path(str(script))


class GameVerifierTest(unittest.TestCase):
    def setUp(self):
        self.samples = [[100 + index * 10, 1] for index in range(20)] + [[500, 3]]
        self.capture = dict(case="m0_dxgi_capture", status="PASS", source=dict(display="test", adapter="fixture"),
                            texture=dict(width=1920, height=1080, dxgi_format=87),
                            requested_seconds=1, elapsed_seconds=1.05, desktop_frames=21, desktop_capture_fps=20,
                            additional_accumulated_updates=2, non_desktop_updates=15,
                            qpc_frequency=1000, desktop_acquired_qpc_accumulated=self.samples)
        self.keyboard = dict(scope="sendinput_sequence", status="PASS", scenario="keyboard",
                             reason="sequence_accepted", game_response_status="NOT_RUN", accepted_events=4,
                             accepted_sequence=["shift_down", "forward_down", "forward_up", "shift_up"],
                             rejected_events=0, release_failures=0, unreleased_controls=0)
        self.mouse = dict(self.keyboard, scenario="mouse", accepted_events=12,
                          accepted_sequence=["right_down"] + ["move_right"] * 10 + ["right_up"])
        self.stop = dict(self.mouse, status="NOT_RUN", reason="foreground_changed", accepted_events=3,
                         accepted_sequence=["right_down", "move_right", "right_up"])
        self.mismatch = dict(scope="sendinput_sequence", scenario="keyboard", status="NOT_RUN",
                             reason="foreground_title_mismatch", game_response_status="NOT_RUN",
                             accepted_events=0, accepted_sequence=[])

    def test_capture_preserves_long_gap_without_counting_pointer_or_merged_updates(self):
        metrics = verifier["capture_metrics"](self.capture)
        self.assertEqual(metrics["desktop_capture_fps"], 20)
        self.assertEqual(metrics["capture_interval_p95_ms"], 10)
        self.assertEqual(metrics["capture_interval_max_ms"], 210)
        single = dict(self.capture, desktop_frames=1, desktop_capture_fps=1 / 1.05,
                      desktop_acquired_qpc_accumulated=[[123, 3]])
        self.assertIsNone(verifier["capture_metrics"](single)["capture_interval_p95_ms"])

    def test_rejects_broken_capture_evidence(self):
        for change in ({"texture": {}}, {"source": None}, {"status": "FAIL"}, {"desktop_capture_fps": 21},
                       {"additional_accumulated_updates": 0}, {"requested_seconds": 2}, {"qpc_frequency": True},
                       {"elapsed_seconds": float("nan")}, {"desktop_acquired_qpc_accumulated": self.samples[:-1]}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                verifier["capture_metrics"](dict(self.capture, **change))
        for sample in ([290, 3], [1151, 3], [500, False], [500, 0], [500]):
            self.samples[-1] = sample
            with self.subTest(sample=sample), self.assertRaises(ValueError):
                verifier["capture_metrics"](self.capture)

    def test_rejects_reordered_releases_and_false_game_success(self):
        check = verifier["check_input"]
        for change in ({"accepted_sequence": ["shift_down", "forward_down", "shift_up", "forward_up"]},
                       {"accepted_events": 3}, {"game_response_status": "PASS"}, {"release_failures": 1},
                       {"unreleased_controls": 1}, {"rejected_events": False}, {"scenario": "mouse"}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                check("keyboard", dict(self.keyboard, **change))
        with self.assertRaises(ValueError):
            check("wrong-title", dict(self.mismatch, accepted_events=1, accepted_sequence=["shift_down"]))

    def test_interruption_requires_real_press_and_release(self):
        check = verifier["check_input"]
        check("interrupted", dict(self.keyboard, status="NOT_RUN", reason="cancelled"))
        for events in ([], ["right_down"], ["right_down", "right_up", "move_right"], self.mouse["accepted_sequence"]):
            with self.subTest(events=events), self.assertRaises(ValueError):
                check("interrupted", dict(self.stop, accepted_events=len(events), accepted_sequence=events))

    def test_cli_checks_bom_files_and_expected_negative_exits(self):
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root)

            def run():
                return subprocess.run([sys.executable, "-B", str(script), root, root], capture_output=True, timeout=4)

            self.assertEqual(run().returncode, 2)
            invalid = dict(case="m0_dxgi_capture", status="FAIL", operation="find_display", hresult="0x887a0002")
            for name, report, code in (("dxgi-capture", self.capture, 0), ("dxgi-invalid-display", invalid, 1),
                                       ("keyboard", self.keyboard, 0), ("mouse", self.mouse, 0),
                                       ("wrong-title", self.mismatch, 2), ("interrupted", self.stop, 2)):
                (directory / f"{name}.json").write_text(json.dumps(report), encoding="utf-8-sig")
                stem = "dxgi" if name == "dxgi-capture" else name
                (directory / f"{stem}-exit-code.txt").write_text(f"{code}\n", encoding="utf-8-sig")
            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)["probe_status"], "PASS")
            self.assertEqual(json.loads(result.stdout)["game_response_status"], "NOT_RUN")
            (directory / "interrupted-exit-code.txt").write_text("0")
            self.assertEqual(run().returncode, 1)
            (directory / "dxgi-invalid-display.json").write_text(json.dumps(dict(invalid, hresult="0x80004005")))
            self.assertIn(b"find_display", run().stderr)


if __name__ == "__main__":
    unittest.main()
