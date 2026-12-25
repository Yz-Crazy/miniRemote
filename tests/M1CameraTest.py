import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))

from M0DisplayTest import marker
from m1_camera import measure
from M1VideoChecksTest import diagnostics, trace_rows

camera_rounds = diagnostics.camera_rounds


FPS = 240
START, END = 10 * FPS, 130 * FPS
N = END + FPS
OFF, ON = b"\0\xff", b"\xff\0"
FIXTURE = {"case": "m1_a2_fixture", "status": "PASS", "backend": "d3d11",
           "width": 1920, "height": 1080, "target_fps": 120, "requested_seconds": 150,
           "swap_frame_id_qpc": [[i, i * 100 + 1] for i in range(18000)]}


def capture(delays, ticks=4, last=False):
    screen, led = bytearray(), bytearray(N)
    changes = set()
    for index, delay in enumerate(delays):
        trigger = END - 4 if last and index == len(delays) - 1 else START + index * 264
        led[trigger:trigger + 2] = b"\xff\xff"
        if delay is not None:
            changes.add(trigger + delay)
    feedback = False
    for index in range(0, N, ticks):
        feedback ^= index in changes
        screen.extend(((ON if feedback else OFF) + marker(index // 2)) * ticks)
    return bytes(screen), bytes(led)


class CameraTest(unittest.TestCase):
    def test_warmup_repaints_and_tail(self):
        result = measure(FIXTURE, *capture([8] * 100, last=True), FPS)
        self.assertEqual(result["camera_status"], "PASS")
        self.assertEqual(result["unique_frames"], 7200)
        self.assertEqual(result["display_fps"], 60)
        self.assertEqual(result["interval_p95_ms"], 1000 / 60)
        self.assertEqual(result["input_p50_ms"], 1000 / 30)
        self.assertEqual(result["trigger_response_camera_indices"][-1], (END - 4, END + 4))
        self.assertEqual(result["first_seen_frame_id_camera_index"][0], (1200, START))

    def test_nearest_rank_and_thresholds(self):
        for delays, expected in [([8]*95 + [24]*5, "PASS"), ([8]*94 + [24]*6, "FAIL"),
                                 ([12]*100, "FAIL"), ([8]*99, "NOT_RUN"),
                                 ([8]*99 + [240], "PASS")]:
            with self.subTest(expected=expected, last=delays[-1]):
                result = measure(FIXTURE, *capture(delays), FPS)
                self.assertEqual(result["camera_status"], expected)
        self.assertEqual(result["failures"], 0)

    def test_timeout_does_not_consume_next_response(self):
        for lost in (None, 244):
            result = measure(FIXTURE, *capture([lost] + [8]*100), FPS)
            self.assertEqual(result["camera_status"], "FAIL")
            self.assertEqual(result["failures"], 1)
            self.assertEqual(result["feedback_count"], 100)
            self.assertEqual(result["trigger_response_camera_indices"][0], (START, None))
            self.assertEqual(result["input_p95_ms"], 1000 / 30)

    def test_stalls_and_bad_evidence(self):
        screen, led = capture([8]*100)
        stalled = measure(FIXTURE, *capture([8]*100, ticks=8), FPS)
        self.assertEqual(stalled["camera_status"], "FAIL")
        self.assertEqual(stalled["display_fps"], 30)
        self.assertFalse(stalled["checks"]["interval_p95_ms"])
        for data, light, rate in [(screen, led, 120), (screen[:-38], led, FPS), (screen, led[:-1], FPS),
                                  (screen, b"\xff" + led[1:], FPS), (screen, b"\x80" + led[1:], FPS),
                                  (screen, led[:START+4] + b"\xff" + led[START+5:], FPS),
                                  (b"\0\0" + screen[2:], led, FPS), (OFF + bytes(36) + screen[38:], led, FPS),
                                  (OFF + marker(5) + screen[38:], led, FPS),
                                  (OFF + marker(18000) + screen[38:], led, FPS)]:
            with self.assertRaises(ValueError):
                measure(FIXTURE, data, light, rate)
        for change in ({"status": "FAIL"}, {"case": "m0_d3d11_texture"}, {"swap_frame_id_qpc": [[1, 1], [1, 2]]}):
            with self.assertRaises(ValueError):
                measure(dict(FIXTURE, **change), screen, led, FPS)

    def test_three_distinct_connections_one_bad_round(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        directories = []
        for index, delay in enumerate((4, 8, 20)):
            directory = Path(root.name) / str(index)
            directory.mkdir()
            directories.append(directory)
            for role, mode in (("host", "auto"), ("viewer", "viewer")):
                rows = trace_rows(mode, str(index))
                (directory / f"{role}.jsonl").write_text("".join(json.dumps(row) + "\n" for row in rows))
            (directory / "fixture.json").write_text(json.dumps(FIXTURE))
            screen, led = capture([delay]*100)
            (directory / "screen.gray").write_bytes(screen)
            (directory / "led.gray").write_bytes(led)
        result = camera_rounds(directories, FPS, "auto")
        self.assertEqual([r["camera_status"] for r in result["rounds"]], ["PASS", "PASS", "FAIL"])
        self.assertEqual(result["camera_status"], "FAIL")
        with self.assertRaisesRegex(ValueError, "distinct"):
            camera_rounds([directories[0]]*3, FPS, "auto")
        with self.assertRaises(ValueError):
            camera_rounds(directories, FPS, "cpu")
        with self.assertRaises(ValueError):
            camera_rounds(directories[:2], FPS, "auto")
        (directories[2] / "screen.gray").write_bytes((directories[0] / "screen.gray").read_bytes())
        incomplete = camera_rounds(directories, FPS, "auto")
        self.assertEqual(incomplete["camera_status"], "NOT_RUN")
        self.assertIn("Repeated", incomplete["rounds"][2]["reason"])
        self.assertEqual(incomplete["rounds"][1]["camera_status"], "PASS")


if __name__ == "__main__":
    unittest.main()
