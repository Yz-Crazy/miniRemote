from io import BytesIO
from pathlib import Path
import runpy
import unittest


measure = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/check-display-m0.py"))["measure"]


def marker(frame):
    return b"".join(b"\xff\x00" if bit == "1" else b"\x00\xff" for bit in f"0{frame:016b}1")


class DisplayTest(unittest.TestCase):
    def setUp(self):
        self.report = {"case": "m0_d3d11_texture", "status": "PASS", "requested_seconds": 1,
                       "swap_frame_id_qpc": [[frame, frame * 1000] for frame in range(120)]}
        self.rows = b"".join(marker(frame) * 2 for frame in range(120))

    def test_counts_only_ids_seen_on_camera(self):
        rows = b"".join(marker(frame) * 4 for frame in range(0, 120, 2))
        result = measure(self.report, BytesIO(rows), 240)
        self.assertEqual(result["display_fps"], 60)
        self.assertAlmostEqual(result["interval_p95_ms"], 1000 / 60)
        self.assertEqual(result["first_seen_frame_id_camera_index"][-1], (118, 236))

    def test_freeze_is_not_removed_from_denominator(self):
        result = measure(self.report, BytesIO(marker(0) * 240), 240)
        self.assertEqual(result["display_fps"], 1)
        self.assertIsNone(result["interval_p95_ms"])

    def test_rejects_bad_markers_order_duration_and_source(self):
        for rows in (self.rows[:-1], self.rows + b"\x00", bytes(36) + self.rows[36:],
                     b"\xff\x00" + self.rows[2:], marker(1) + self.rows[36:], marker(120) + self.rows[36:]):
            with self.assertRaises(ValueError):
                measure(self.report, BytesIO(rows), 240)
        self.report["swap_frame_id_qpc"].pop()
        with self.assertRaises(ValueError):
            measure(self.report, BytesIO(self.rows), 240)

    def test_rejects_slow_camera_and_failed_probe(self):
        with self.assertRaises(ValueError):
            measure(self.report, BytesIO(self.rows), 120)
        with self.assertRaises(ValueError):
            measure(dict(self.report, status="FAIL"), BytesIO(self.rows), 240)


if __name__ == "__main__":
    unittest.main()
