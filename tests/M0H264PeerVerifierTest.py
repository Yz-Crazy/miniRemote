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

    def test_loopback_timing_uses_qpc_not_rtp_and_keeps_tail_delays(self):
        sent = [1000 + index * 50 for index in range(120)]
        received = [start + delay for start, delay in zip(sent, [4] * 113 + [8] * 6 + [40])]
        stats = dict(self.stats, qpc_frequency=2000, send_qpc=sent, receive_qpc=received)
        verify = verifier["peer_timing_metrics"]
        metrics = verify(stats)
        self.assertEqual(verifier["check_timestamps"](stats), 120)
        self.assertEqual(metrics["rtc_loopback"], {"p50": 2, "p95": 4, "max": 20})
        self.assertEqual(metrics["send_interval"]["p50"], 25)
        self.assertEqual(metrics["receive_interval"]["max"], 41)
        self.assertNotIn("receive_to_pipe", metrics)
        for change in ({"qpc_frequency": False}, {"qpc_frequency": 0}, {"send_qpc": sent[1:]},
                       {"receive_qpc": [True] + received[1:]}, {"send_qpc": [0] + sent[1:]},
                       {"send_qpc": sent[:-1] + [sent[-2]]}, {"receive_qpc": received[:-1] + [2**63]},
                       {"receive_qpc": [999] + received[1:]}, {"receive_qpc": None}):
            with self.subTest(field=next(iter(change))), self.assertRaises(ValueError):
                verify(dict(stats, **change))

    def test_pipe_clock_allows_batched_reads_but_never_before_reception(self):
        sent = [1000 + index * 10 for index in range(120)]
        received = [start + 2 for start in sent]
        arrivals = [1015 + index // 2 * 20 for index in range(120)]
        stats = dict(qpc_frequency=1000, send_qpc=sent, receive_qpc=received, pipe_qpc=arrivals,
                     first_pipe_frame_qpc=arrivals[0], last_receive_qpc=received[-1])
        verify = verifier["peer_timing_metrics"]
        metrics = verify(stats, pipe=True)
        self.assertEqual(metrics["receive_to_pipe"], {"p50": 3, "p95": 13, "max": 13})
        for change in ({"first_pipe_frame_qpc": 1014}, {"last_receive_qpc": 2191}, {"pipe_qpc": None},
                       {"pipe_qpc": arrivals[:-1] + [2191]}, {"pipe_qpc": arrivals[:-1] + [2194]},
                       {"pipe_qpc": [2200] * 120, "first_pipe_frame_qpc": 2200}):
            with self.subTest(field=next(iter(change))), self.assertRaises(ValueError):
                verify(dict(stats, **change), pipe=True)

    def test_live_texture_timing_checks_each_handoff_and_totals(self):
        def series(offset):
            return [1000 + index * 10 + offset for index in range(120)]

        stats = dict(qpc_frequency=1000, send_qpc=series(0), receive_qpc=series(2), pipe_qpc=series(3),
                     first_pipe_frame_qpc=1003, last_receive_qpc=2192)
        texture = dict(qpc_frequency=1000, start_qpc=1003, first_transfer_qpc=1008, last_arrival_qpc=2193,
                       decode_start_qpc=series(5), transfer_qpc=series(8), decode_and_transfer_ms=360,
                       last_transfer_ms=1195, swap_frame_id_qpc=list(enumerate(series(9))))
        verify = verifier["peer_timing_metrics"]
        metrics = verify(stats, texture=texture)
        self.assertEqual(metrics["pipe_to_decode"]["p95"], 2)
        self.assertEqual(metrics["decode_and_transfer"]["p95"], 3)
        self.assertEqual(metrics["transfer_to_swap"]["p95"], 1)
        self.assertEqual(metrics["send_to_swap"]["p95"], 9)
        for change in ({"qpc_frequency": 999}, {"start_qpc": 1004}, {"first_transfer_qpc": 1007},
                       {"last_arrival_qpc": 2192}, {"decode_start_qpc": series(2)}, {"decode_start_qpc": series(9)},
                       {"transfer_qpc": series(8)[:-1] + [2200]}, {"decode_and_transfer_ms": 359},
                       {"last_transfer_ms": float("nan")}, {"transfer_qpc": series(8)[:-1]},
                       {"swap_frame_id_qpc": [[0, 1016]] + texture["swap_frame_id_qpc"][1:]}):
            with self.subTest(field=next(iter(change))), self.assertRaises(ValueError):
                verify(stats, texture=dict(texture, **change))

    def test_low_refresh_swaps_use_actual_sent_ids_and_require_every_transfer(self):
        def series(offset):
            return [1000 + index * 10 + offset for index in range(120)]

        arrivals = [1013 + index // 2 * 20 for index in range(120)]
        stats = dict(qpc_frequency=1200, send_qpc=series(0), receive_qpc=series(2), pipe_qpc=arrivals,
                     first_pipe_frame_qpc=1013, last_receive_qpc=2192)
        submitted = list(range(1, 120, 2))
        starts = [tick + 1 + (index % 2) * 3 for index, tick in enumerate(arrivals)]
        transfers = [tick + 2 for tick in starts]
        rows = [[frame, transfers[frame] + 1] for frame in submitted]
        texture = dict(qpc_frequency=1200, start_qpc=1013, first_transfer_qpc=1016, last_arrival_qpc=2193,
                       decode_start_qpc=starts, transfer_qpc=transfers, decode_and_transfer_ms=200,
                       last_transfer_ms=(transfers[-1] - 1013) * 1000 / 1200, swap_frame_id_qpc=rows,
                       screen_hz=60, queue_peak=2, presentation_mode="latest_per_render",
                       submitted_frame_ids=submitted, superseded_frames=60)
        verify = verifier["peer_timing_metrics"]
        metrics = verify(stats, texture=texture)
        self.assertAlmostEqual(metrics["send_to_swap"]["p95"], 10 * 1000 / 1200)
        self.assertAlmostEqual(metrics["transfer_to_swap"]["p95"], 1000 / 1200)
        for change in ({"screen_hz": 240}, {"queue_peak": 1}, {"superseded_frames": 59},
                       {"transfer_qpc": transfers[1:]}, {"swap_frame_id_qpc": rows[1:]},
                       {"submitted_frame_ids": submitted[:-1]}, {"presentation_mode": "unknown"},
                       {"swap_frame_id_qpc": [[1, starts[2] + 1]] + rows[1:]}):
            with self.subTest(field=next(iter(change))), self.assertRaises(ValueError):
                verify(stats, texture=dict(texture, **change))

    def test_incremental_source_is_bounded_and_assembled_in_numeric_order(self):
        assemble = verifier["assemble_source"]
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root) / "frames"
            source = Path(root) / "source.h264"
            directory.mkdir()
            for index in reversed(range(120)):
                (directory / f"{index}.h264").write_bytes(bytes([index]))
            assemble(directory, source)
            self.assertEqual(source.read_bytes(), bytes(range(120)))
            for size in (0, 2 * 1024 * 1024 + 1):
                (directory / "5.h264").write_bytes(bytes(size))
                with self.assertRaisesRegex(ValueError, "frame 5"):
                    assemble(directory, source)
            for index in range(2, 6):
                (directory / f"{index}.h264").write_bytes(bytes(2 * 1024 * 1024))
            with self.assertRaisesRegex(ValueError, "frame 5"):
                assemble(directory, source)
            (directory / "7.h264").rename(directory / "7.h264.tmp")
            with self.assertRaisesRegex(ValueError, "120 published"):
                assemble(directory, source)
            self.assertEqual(source.read_bytes(), bytes(range(120)))

    def test_incremental_source_requires_overlap_and_ordered_times(self):
        verify = verifier["check_encoding_overlap"]
        stats = dict(first_receive_before_final_source=True, first_source_read_us=1,
                     first_forward_check_us=5, last_source_read_us=10)
        verify(stats)
        for change in ({"first_receive_before_final_source": 1}, {"first_receive_before_final_source": False},
                       {"first_source_read_us": 0}, {"first_forward_check_us": True},
                       {"first_forward_check_us": 1}, {"last_source_read_us": 4}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                verify(dict(stats, **change))

    def test_live_encoder_waits_for_peer_and_propagates_failures(self):
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root) / "frames"
            args = (directory, Path(root) / "peer.log", Path(root) / "report.json")
            peer = [sys.executable, "-c", "import sys; sys.exit(7)"]
            with self.assertRaisesRegex(ValueError, "exit 7"):
                verifier["encode_live"]([], peer, *args)
            peer = [sys.executable, "-c", "import os,sys,time; os.mkdir(sys.argv[1]); time.sleep(20)", str(directory)]
            encoder = [sys.executable, "-c", "import sys; print('no codec', file=sys.stderr); sys.exit(3)"]
            with self.assertRaisesRegex(ValueError, "no codec"):
                verifier["encode_live"](encoder, peer, *args)
            with self.assertRaisesRegex(ValueError, "new live source"):
                verifier["encode_live"](encoder, peer, *args)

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

    def test_tiers_reject_sender_scaling_and_incorrect_sampling_windows(self):
        for tier, width, height, fps in (("720p30", 1280, 720, 30), ("1080p60", 1920, 1080, 60)):
            sender = dict(sender_width=width, sender_height=height, sender_max_framerate=fps,
                          scale_resolution_down_by=1.0, degradation_preference="maintain_framerate_and_resolution")
            verifier["check_sender"](sender, tier)
            for change in ({"sender_max_framerate": 120}, {"scale_resolution_down_by": 2},
                           {"degradation_preference": "balanced"}, {"sender_width": 640}):
                with self.assertRaises(ValueError):
                    verifier["check_sender"](dict(sender, **change), tier)
            seconds = 120 // fps
            swaps = [[frame, 1000 + (frame + 1) * 1200 // fps] for frame in range(120)]
            report = dict(case="m0_nvdec_texture", source="h264_annex_b", status="PASS", backend="d3d11",
                          width=width, height=height, target_fps=fps, requested_seconds=seconds,
                          transferred_frames=120, rgba_gpu_copies=120, start_qpc=1000, qpc_frequency=1200,
                          swap_frame_id_qpc=swaps, unique_qt_swaps=119, unique_qt_swap_fps=119 / seconds)
            verify = verifier["check_texture_report"]
            self.assertEqual(verify(report, tier=tier), 119)
            for change in ({"requested_seconds": 1}, {"unique_qt_swap_fps": 119}, {"target_fps": 120},
                           {"swap_frame_id_qpc": swaps[:-1]}, {"rgba_gpu_copies": fps}):
                with self.assertRaises(ValueError):
                    verify(dict(report, **change), tier=tier)
            with self.assertRaises(ValueError):
                verifier["submitted_ids"](dict(report, screen_hz=75, presentation_mode="latest_per_render",
                                               queue_peak=2, submitted_frame_ids=list(range(1, 120, 2)),
                                               superseded_frames=60), True)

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
