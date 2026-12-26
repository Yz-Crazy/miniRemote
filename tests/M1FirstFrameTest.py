import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


spec = importlib.util.spec_from_file_location(
    "first_frame", Path(__file__).resolve().parents[1] / "scripts/check-first-frame-m1.py")
first_frame = importlib.util.module_from_spec(spec)
spec.loader.exec_module(first_frame)


def row(event, index, **fields):
    return {"event": event, "role": "viewer", "run_id": "run", "session_id": f"s{index}",
            "attempt_id": f"a{index}", "monotonic_us": 1_000_000 + index * 10_000, **fields}


class FirstFrameTest(unittest.TestCase):
    def write(self, rows):
        handle = tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False, encoding="utf-8")
        with handle:
            for item in rows:
                handle.write(json.dumps(item) + "\n")
        self.addCleanup(lambda: Path(handle.name).unlink(missing_ok=True))
        return Path(handle.name)

    def test_nearest_rank_and_missing_attempts(self):
        rows = []
        for index in range(10):
            rows.append(row("video_start", index, build_id="b"))
            if index != 9:
                rows.append(row("video_first_swap", index, authorization_to_first_swap_ms=100 + index,
                                click_to_first_swap_ms=200 + index, gpu_texture=True))
        report = first_frame.measure([self.write(rows)])
        self.assertEqual(report["first_frame_status"], "NOT_RUN")
        self.assertEqual(report["missing_attempts"], [("s9", "a9")])

        rows.extend([row("video_first_swap", 9, authorization_to_first_swap_ms=2_001,
                          click_to_first_swap_ms=2_100, gpu_texture=True)])
        report = first_frame.measure([self.write(rows)])
        self.assertEqual(report["first_frame_status"], "FAIL")
        self.assertEqual(report["p95_authorization_to_first_swap_ms"], 2_001)

    def test_passes_ten_complete_samples_and_rejects_duplicates(self):
        rows = []
        for index in range(10):
            rows.extend([row("video_start", index, build_id="b"),
                         row("video_first_swap", index, authorization_to_first_swap_ms=100 + index,
                             click_to_first_swap_ms=200 + index, gpu_texture=False)])
        path = self.write(rows)
        report = first_frame.measure([path])
        self.assertEqual(report["first_frame_status"], "PASS")
        self.assertEqual(report["p95_authorization_to_first_swap_ms"], 109)
        with self.assertRaises(ValueError):
            first_frame.measure([self.write(rows + [rows[-1]])])

    def test_dxgi_submission_is_separate_from_qt_swap(self):
        rows = [row("video_start", 0), row("video_first_present", 0, authorization_to_first_present_ms=30,
                                           click_to_first_present_ms=40, gpu_texture=True)]
        report = first_frame.measure([self.write(rows)], attempts=1)
        self.assertEqual(report["p95_authorization_to_first_present_ms"], 30)
        self.assertEqual(report["first_frame_status"], "NOT_RUN")
        self.assertNotIn("p95_authorization_to_first_swap_ms", report)
        with self.assertRaises(ValueError):
            first_frame.measure([self.write(rows + [row("video_first_swap", 1)])])

    def test_no_trace_is_not_run(self):
        report = first_frame.measure([self.write([])])
        self.assertEqual(report["first_frame_status"], "NOT_RUN")


if __name__ == "__main__":
    unittest.main()
