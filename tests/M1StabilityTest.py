import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


spec = importlib.util.spec_from_file_location(
    "stability", Path(__file__).resolve().parents[1] / "scripts/check-stability-m1.py")
stability = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stability)


BUILD = "a" * 40
SESSION = {"run_id": "run", "session_id": "session", "attempt_id": "attempt"}


def traces(duration_s=5, route="direct_udp", build=BUILD, gap_at=None, zero_at=None):
    host = [{"build_id": build, "mode": "auto"},
            {"event": "video_start", "role": "host", **SESSION, "monotonic_us": 1_000_000,
             "hardware_h264": True, "audio": True, "loopback": False},
            {"capture_path": "d3d11_nv12_nvenc"}]
    viewer = [{"build_id": build, "mode": "viewer"},
              {"event": "video_start", "role": "viewer", **SESSION, "monotonic_us": 1_100_000,
               "hardware_h264": True, "audio": True, "loopback": False}]
    for second in range(1, duration_s + 1):
        host.append({"event": "video_sample", "role": "host", **SESSION,
                     "monotonic_us": 1_000_000 + second * 1_000_000,
                     "quality_index": 2, "queue_us": 300})
        viewer.append({"event": "video_sample", "role": "viewer", **SESSION,
                       "monotonic_us": 1_100_000 + second * 1_000_000 + (1_000_000 if second == gap_at else 0),
                       "quality_index": 2, "width": 1920, "height": 1080, "gpu_texture": True,
                       "receive_fps": 59 if second != zero_at else 0,
                       "qt_fps": 60, "route": route})
    host.append({"event": "video_end", "role": "host", **SESSION,
                 "monotonic_us": 1_000_000 + duration_s * 1_000_000 + 100_000, "trigger": "local_end"})
    viewer.append({"event": "video_end", "role": "viewer", **SESSION,
                   "monotonic_us": 1_100_000 + duration_s * 1_000_000 + 100_000, "trigger": "local_end"})
    host.append({"exit_code": 0})
    viewer.append({"exit_code": 0})
    return host, viewer


class StabilityTest(unittest.TestCase):
    def write(self, rows):
        with tempfile.NamedTemporaryFile("w", suffix=".jsonl", encoding="utf-8", delete=False) as stream:
            path = Path(stream.name)
            self.addCleanup(path.unlink, missing_ok=True)
            for row in rows:
                stream.write(json.dumps(row) + "\n")
        return path

    def test_valid_trace_reports_diagnostic_pass_and_a9_not_run(self):
        host, viewer = traces()
        report = stability.measure(self.write(host), self.write(viewer), "direct_udp", 5)
        self.assertEqual(report["stability_status"], "PASS")
        self.assertEqual(report["A9"], "NOT_RUN")
        self.assertEqual(report["viewer"]["sample_count"], 5)
        self.assertEqual(report["viewer"]["routes"], {"direct_udp": 5})
        self.assertEqual(report["physical_freeze_check"], "NOT_RUN")

    def test_dxgi_submission_requires_continuous_samples(self):
        host, viewer = traces()
        for row in viewer[2:-2]:
            row["dxgi_present_fps"] = row.pop("qt_fps")
        report = stability.measure(self.write(host), self.write(viewer), duration_s=5)
        self.assertEqual(report["viewer"]["min_dxgi_present_fps"], 60)
        self.assertEqual(report["A9"], "NOT_RUN")
        viewer[3]["dxgi_present_fps"] = 0
        with self.assertRaises(stability.StabilityFailure):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)

    def test_detects_zero_fps_route_change_and_sample_gap(self):
        cases = [(traces(zero_at=3), "any", 2500),
                 (traces(route="relay"), "direct_udp", 2500),
                 (traces(gap_at=3), "any", 1500)]
        for (host, viewer), route, gap in cases:
            with self.subTest(route=route, gap=gap), self.assertRaises(stability.StabilityFailure):
                stability.measure(self.write(host), self.write(viewer), route, 5, gap)

    def test_early_session_end_is_a_measured_failure(self):
        host, viewer = traces()
        host = [row for row in host if row.get("monotonic_us", 0) <= 4_000_000 or
                row.get("event") not in ("video_sample", "video_end")]
        viewer = [row for row in viewer if row.get("monotonic_us", 0) <= 4_000_000 or
                  row.get("event") not in ("video_sample", "video_end")]
        host.insert(-1, {"event": "video_end", "role": "host", **SESSION,
                         "monotonic_us": 4_000_000, "trigger": "close"})
        with self.assertRaisesRegex(stability.StabilityFailure, "ended before"):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)

    def test_end_does_not_hide_a_gap_after_the_last_sample(self):
        for side in (0, 1):
            with self.subTest(side=side):
                logs = traces()
                end = logs[side][-2]
                end["monotonic_us"] = logs[side][-3]["monotonic_us"] + 2_500_000
                report = stability.measure(*map(self.write, logs), duration_s=5)
                role = ("host", "viewer")[side]
                self.assertEqual(report[role]["max_sample_gap_ms"], 2500)
                end["monotonic_us"] += 1
                with self.assertRaisesRegex(stability.StabilityFailure, "gap"):
                    stability.measure(*map(self.write, logs), duration_s=5)

    def test_rejects_samples_outside_recorded_session(self):
        for source, destination in ((2, 1), (-3, -1)):
            with self.subTest(destination=destination):
                host, viewer = traces()
                viewer.insert(destination, viewer.pop(source))
                with self.assertRaisesRegex(ValueError, "event order"):
                    stability.measure(self.write(host), self.write(viewer), duration_s=5)

    def test_rejects_short_sessions_mismatched_sessions_builds_and_bad_route(self):
        host, viewer = traces(duration_s=4)
        with self.assertRaisesRegex(stability.StabilityFailure, "ended before"):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)
        host, viewer = traces()
        viewer[1]["attempt_id"] = "other"
        with self.assertRaisesRegex(ValueError, "mixed sessions"):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)
        host, viewer = traces()
        viewer[0]["build_id"] = "b" * 40
        with self.assertRaisesRegex(ValueError, "different builds"):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)
        host, viewer = traces(route="unknown")
        with self.assertRaisesRegex(ValueError, "recognized selected ICE route"):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)

    def test_nonzero_process_exit_is_a_measured_failure(self):
        host, viewer = traces()
        host[-1]["exit_code"] = 1
        with self.assertRaises(stability.StabilityFailure):
            stability.measure(self.write(host), self.write(viewer), duration_s=5)


if __name__ == "__main__":
    unittest.main()
