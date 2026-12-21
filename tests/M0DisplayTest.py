from io import BytesIO
from pathlib import Path
import runpy
import sys
import unittest


scripts = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(scripts))
measure = runpy.run_path(str(scripts / "check-display-m0.py"))["measure"]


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

    def test_nvdec_requires_ordered_decoded_ids_and_counts_camera_frames(self):
        report = dict(self.report, case="m0_nvdec_texture", source="h264_annex_b", backend="d3d11",
                      width=1920, height=1080, target_fps=120, transferred_frames=120, rgba_gpu_copies=120,
                      start_qpc=1, qpc_frequency=120000, unique_qt_swaps=120, unique_qt_swap_fps=120,
                      swap_frame_id_qpc=[[frame, 100 + frame * 1000] for frame in range(120)])
        decoded = b"".join(marker(frame) for frame in range(120))
        camera = b"".join(marker(frame) * 4 for frame in range(0, 120, 2))
        result = measure(report, BytesIO(camera), 240, decoded)
        self.assertEqual(result["case"], "m0_nvdec_replay_display")
        self.assertEqual(result["display_fps"], 60)
        live = dict(report, case="m0_nvdec_live", source="peer_connection", first_transfer_qpc=60,
                    last_arrival_qpc=118000, queue_peak=3, peer_stats={"last_receive_qpc": 117900})
        self.assertEqual(measure(live, BytesIO(camera), 240, decoded)["case"], "m0_nvdec_live_display")
        for changes in ({"first_transfer_qpc": 101}, {"last_arrival_qpc": 60}, {"queue_peak": 9},
                        {"source": "h264_annex_b"}, {"last_arrival_qpc": 120000},
                        {"peer_stats": {"last_receive_qpc": 55}}, {"peer_stats": None}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                measure(dict(live, **changes), BytesIO(camera), 240, decoded)
        for invalid in (None, decoded[:-1], decoded + marker(120), marker(1) + decoded[36:],
                        bytes(36) + decoded[36:]):
            with self.assertRaises(ValueError):
                measure(report, BytesIO(camera), 240, invalid)
        with self.assertRaises(ValueError):
            measure(dict(report, transferred_frames=119), BytesIO(camera), 240, decoded)
        with self.assertRaises(ValueError):
            measure(self.report, BytesIO(camera), 240, decoded)

    def test_low_refresh_camera_accepts_only_submitted_batch_tails(self):
        submitted = list(range(1, 120, 2))
        report = dict(self.report, case="m0_nvdec_live", source="peer_connection", backend="d3d11",
                      width=1920, height=1080, target_fps=120, transferred_frames=120, rgba_gpu_copies=120,
                      screen_hz=60, queue_peak=2, presentation_mode="latest_per_render", superseded_frames=60,
                      submitted_frame_ids=submitted, start_qpc=1, qpc_frequency=120000,
                      unique_qt_swaps=60, unique_qt_swap_fps=60, first_transfer_qpc=500,
                      last_arrival_qpc=119000, peer_stats={"last_receive_qpc": 118900},
                      swap_frame_id_qpc=[[frame, frame * 1000 + 100] for frame in submitted])
        decoded = b"".join(marker(frame) for frame in range(120))
        camera = b"".join(marker(frame) * 4 for frame in submitted)
        self.assertEqual(measure(report, BytesIO(camera), 240, decoded)["display_fps"], 60)
        with self.assertRaises(ValueError):
            measure(report, BytesIO(self.rows), 240, decoded)
        for change in ({"transferred_frames": 60}, {"screen_hz": 240}, {"superseded_frames": 0},
                       {"swap_frame_id_qpc": report["swap_frame_id_qpc"][:-1]}):
            with self.assertRaises(ValueError):
                measure(dict(report, **change), BytesIO(camera), 240, decoded)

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
