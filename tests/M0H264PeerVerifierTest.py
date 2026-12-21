from pathlib import Path
import runpy
import sys
import tempfile
import unittest


scripts = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(scripts))
verifier = runpy.run_path(str(scripts / "check-h264-rtp-m0.py"))


class PeerVerifierTest(unittest.TestCase):
    def setUp(self):
        self.sent = [(2**32 - 2000 + index * 750) % 2**32 for index in range(120)]
        self.received = [90000 + index * 750 for index in range(120)]
        self.stats = {"sent_rtp_timestamps": self.sent, "received_rtp_timestamps": self.received}

    def test_wrap_and_independent_timestamp_bases(self):
        self.assertEqual(verifier["check_timestamps"](self.stats), 120)

    def test_peer_failure_reports_stderr_tail_and_preserves_full_log(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            log = root / "peer-probe.log"
            diagnostic = b"sent=120 received=119 expected=120\nh264_receive_timeout\n"
            script = ("import sys; sys.stderr.buffer.write(b'x' * 10000 + b'\\xff\\n' + "
                      f"{diagnostic!r}); sys.exit(7)")
            with self.assertRaises(ValueError) as failure:
                verifier["run"]([sys.executable, "-c", script], log, root / "peer-stats.json")
            message = str(failure.exception)
            self.assertIn("Exit 7", message)
            self.assertIn(str(log), message)
            self.assertIn(diagnostic.decode().strip(), message)
            self.assertLess(len(message), 5000)
            self.assertEqual(log.read_bytes(), b"x" * 10000 + b"\xff\n" + diagnostic)

    def test_decode_throughput_includes_first_frame_and_slow_frames(self):
        ticks = [500]
        for duration in [100, *([10] * 6), *([5] * 113)]:
            ticks.append(ticks[-1] + duration)
        report = dict(case="m0_nvdec_decode_only", status="PASS", adapter="fixture",
                      decoded_frames=120, qpc_frequency=1000, decode_qpc=ticks, decode_fps=120000 / 725)
        verify = verifier["decode_metrics"]
        measured = verify(report)
        self.assertEqual(measured["decode_elapsed_ms"], 725)
        self.assertEqual(measured["decode_first_frame_ms"], 100)
        self.assertEqual(measured["decode_p95_ms"], 10)
        self.assertAlmostEqual(measured["decode_fps"], 120000 / 725)
        for changes in ({"case": "m0_nvdec_texture"}, {"adapter": ""}, {"status": "FAIL"},
                        {"decoded_frames": 119}, {"qpc_frequency": 0}, {"decode_fps": 120},
                        {"decode_fps": float("nan")}, {"decode_qpc": ticks[1:]},
                        {"decode_qpc": ticks[:-1] + [ticks[-2]]}, {"decode_qpc": [False] + ticks[1:]}):
            with self.subTest(field=next(iter(changes))), self.assertRaises(ValueError):
                verify(dict(report, **changes))

    def test_missing_and_invalid_timestamps(self):
        for value in (None, [], self.sent[:-1], self.sent + [1], [True] * 120, [-1] * 120, [2**32] * 120):
            with self.subTest(value=value), self.assertRaises(ValueError):
                verifier["check_timestamps"](dict(self.stats, sent_rtp_timestamps=value))

    def test_duplicate_reordered_and_changed_intervals(self):
        for delta in (0, -1, 751):
            self.received[5] = self.received[4] + delta
            with self.subTest(delta=delta), self.assertRaises(ValueError):
                verifier["check_timestamps"](self.stats)

    def test_texture_replay_counts_only_first_second_but_requires_all_swaps(self):
        swaps = [[frame, 1010 + frame * 10] for frame in range(120)]
        report = dict(case="m0_nvdec_texture", source="h264_annex_b", status="PASS", backend="d3d11",
                      width=1920, height=1080, target_fps=120, requested_seconds=1, transferred_frames=120,
                      rgba_gpu_copies=120, start_qpc=1000, qpc_frequency=1200, swap_frame_id_qpc=swaps,
                      unique_qt_swaps=119, unique_qt_swap_fps=119)
        verify = verifier["check_texture_report"]
        self.assertEqual(verify(report), 119)
        for changes in ({"status": "FAIL"}, {"case": "m0_d3d11_texture"}, {"transferred_frames": 119},
                        {"rgba_gpu_copies": 119}, {"unique_qt_swaps": 120}, {"unique_qt_swap_fps": 120},
                        {"qpc_frequency": 0}, {"swap_frame_id_qpc": swaps[:-1]},
                        {"swap_frame_id_qpc": swaps[:-1] + [[118, 2200]]},
                        {"swap_frame_id_qpc": swaps[:-1] + [[119, 2190]]}):
            with self.subTest(field=next(iter(changes))), self.assertRaises(ValueError):
                verify(dict(report, **changes))

    def test_stream_requires_srtp_and_both_timestamp_series(self):
        single = dict(profile_level_id="640033", packetization_mode=1, level_asymmetry_allowed=1,
                      payload_type=102, srtp_cipher_suite=1, received_bytes=256)
        self.assertIsNone(verifier["check_peer_stats"](single, 256, continuous=False))
        stats = dict(single, **self.stats)
        self.assertEqual(verifier["check_peer_stats"](stats, 256, continuous=True), 120)
        for changes in ({"srtp_cipher_suite": 0}, {"received_bytes": 1}, {"received_rtp_timestamps": None},
                        {"profile_level_id": "640032"}, {"packetization_mode": True}, {"payload_type": 128}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                verifier["check_peer_stats"](dict(stats, **changes), 256, continuous=True)


if __name__ == "__main__":
    unittest.main()
