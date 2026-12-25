from array import array
import contextlib
import importlib.util
import io
import json
import math
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(SCRIPTS))
spec = importlib.util.spec_from_file_location("sync", SCRIPTS / "check-av-m1.py")
sync = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sync)


def sound(hz):
    return array("h", (round(1024 * math.sin(2 * math.pi * hz * i / 48000)) for i in range(480)))


def capture():
    samples = array("h", [0]) * (22 * 48000)
    frames = [(i * 480, 0) for i in range(2200)]
    for i in range(20):
        start = 100 + i * 100
        count, hz = (10, 600) if i % 2 == 0 else (25, 1000)
        samples[start * 480:(start + count) * 480] = sound(hz) * count
        for j in range(start, start + count):
            frames[j] = (j * 480, 255)
    return frames, samples


class AVSyncTest(unittest.TestCase):
    def test_signed_stream_offsets_and_threshold(self):
        frames, samples = capture()
        for ticks, expected in [(0, "PASS"), (-3840, "PASS"), (3840, "PASS"), (-3841, "FAIL"), (4800, "FAIL")]:
            with self.subTest(ticks=ticks):
                result = sync.measure(frames, ticks, samples)
                self.assertEqual(result["sync_status"], expected)
                self.assertEqual(result["absolute_p95_ms"], abs(ticks) / 48)
                self.assertEqual(len(result["events"]), 20)
                self.assertEqual(result["events"][0]["audio_minus_video_ms"], ticks / 48)

    def test_nearest_rank_counts_absolute_offsets_using_video_pts(self):
        frames, samples = capture()
        for i in (100, 200):
            # Move the entire pulse 100 ms earlier without changing its length.
            for j in range(i - 10, i + 25):
                frames[j] = (j * 480, frames[j + 10][1])
            result = sync.measure(frames, 0, samples)
            self.assertEqual(result["absolute_p95_ms"], 0 if i == 100 else 100)
            self.assertEqual(result["sync_status"], "PASS" if i == 100 else "FAIL")

    def test_variable_frame_spacing_preserves_pts(self):
        frames, samples = capture()
        sparse = [(pts + 240, level) for i, (pts, level) in enumerate(frames) if i % 3 != 1]
        result = sync.measure(sparse, 0, samples)
        self.assertEqual(result["events"][0]["audio_minus_video_ms"], -15)
        self.assertEqual(result["events"][1]["audio_minus_video_ms"], -5)
        self.assertEqual(result["max_video_step_ms"], 20)
        self.assertEqual(result["absolute_p95_ms"], 15)

    def test_rejects_missing_extra_or_incomplete_flashes_and_bad_timing(self):
        frames, samples = capture()
        for bad in [frames[:-190], frames + [(2200 * 480, 255)], frames[:100] + frames[115:],
                    frames[:20] + frames[19:], [(t, 120 + v // 16) for t, v in frames]]:
            with self.assertRaises(ValueError):
                sync.measure(bad, 0, samples)
        for j in range(30, 40):
            frames[j] = (j * 480, 255)
        with self.assertRaises(ValueError):
            sync.measure(frames, 0, samples)

    def test_rejects_missing_repeated_and_wrong_tones(self):
        frames, samples = capture()
        for hz in (0, 750, 1000):
            samples[48000:52800] = sound(hz) * 10
            with self.assertRaises(ValueError):
                sync.measure(frames, 0, samples)
        samples[48000:52800] = sound(600) * 10
        samples[72000:76800] = sound(600) * 10
        with self.assertRaises(ValueError):
            sync.measure(frames, 0, samples)

    def test_packet_pts_and_pcm_size(self):
        log = (b"[Parsed_showinfo_4 @ x] n: 0 pts:  720 pts_time:0.015 mean:[16]\n"
               b"[Parsed_ashowinfo_2 @ x] n:0 pts:-480 pts_time:-0.01 nb_samples:480\n"
               b"[Parsed_ashowinfo_2 @ x] n:1 pts:0 pts_time:0 nb_samples:480\n")
        proc = subprocess.CompletedProcess([], 0, bytes(1920), log)
        with patch.object(sync.subprocess, "run", return_value=proc) as run:
            frames, start, samples = sync.decode(Path("camera.mp4"))
            self.assertIn("-copyts", run.call_args.args[0])
            self.assertEqual((frames, start, len(samples)), ([(720, 16)], -480, 960))
            proc.stdout = bytes(960)
            with self.assertRaisesRegex(ValueError, "Incomplete"):
                sync.decode(Path("camera.mp4"))
            proc.stderr = log.replace(b"pts:0 ", b"pts:480 ")
            with self.assertRaisesRegex(ValueError, "Discontinuous"):
                sync.decode(Path("camera.mp4"))

    def test_missing_recording_is_not_run(self):
        output = io.StringIO()
        with patch.object(sys, "argv", ["check-av-m1.py", "--analyze", "missing.mp4"]), \
                patch.object(sync, "decode", side_effect=OSError("missing")), contextlib.redirect_stdout(output):
            self.assertEqual(sync.main(), 2)
        report = json.loads(output.getvalue())
        self.assertEqual(report["sync_status"], "NOT_RUN")
        self.assertEqual(report["reason"], "missing")
        self.assertNotIn("absolute_p95_ms", report)


if __name__ == "__main__":
    unittest.main()
