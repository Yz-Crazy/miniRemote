import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("video", Path(__file__).resolve().parents[1] / "scripts/run-video-m1.py")
video = importlib.util.module_from_spec(spec)
spec.loader.exec_module(video)
spec = importlib.util.spec_from_file_location("diagnostics", Path(__file__).resolve().parents[1] / "scripts/compare-video-m1.py")
diagnostics = importlib.util.module_from_spec(spec)
spec.loader.exec_module(diagnostics)

DECODE = """PASS: H.264 High 4.2 320x180 red IDR/P/IDR
PASS: hardware decoder 320x180 -> 640x360 -> 320x180
PASS: CUDA to D3D11 RGBA texture
PASS: retained surface after resize and decoder shutdown"""
ENCODE = "PASS: NVENC/NVDEC loopback and rate update"


class VideoChecks(unittest.TestCase):
    def test_encoder_skipped(self):
        self.assertEqual(video.hardware_results(0, DECODE), ("NOT_RUN", "PASS"))
        self.assertEqual(video.hardware_results(77, ""), ("NOT_RUN", "NOT_RUN"))

    def test_failures_are_independent(self):
        self.assertEqual(video.hardware_results(1, ENCODE + "\nFAIL: CUDA to D3D11 RGBA texture"), ("PASS", "FAIL"))
        self.assertEqual(video.hardware_results(1, "FAIL: NVENC/NVDEC loopback"), ("FAIL", "NOT_RUN"))
        self.assertEqual(video.hardware_results(0, ENCODE), ("PASS", "NOT_RUN"))
        bad_texture = ENCODE + "\nFAIL: D3D11 BGRA -> scaled NV12 -> NVENC/NVDEC"
        self.assertEqual(video.hardware_results(1, bad_texture), ("FAIL", "NOT_RUN"))

    def test_texture_input_needs_its_own_evidence(self):
        marker = "D3D11 BGRA -> scaled NV12 -> NVENC/NVDEC"
        self.assertEqual(video.texture_result(ENCODE), "NOT_RUN")
        self.assertEqual(video.texture_result("FAIL: " + marker), "FAIL")
        self.assertEqual(video.texture_result("PASS: " + marker + ", texture lease and rate update"), "PASS")

    def test_desktop_evidence(self):
        self.assertEqual(video.capture_result(0, '{"desktop_frames":12}'), "PASS")
        self.assertEqual(video.capture_result(0, '{"desktop_frames":0}'), "FAIL")
        self.assertEqual(video.capture_result(1, '{"desktop_frames":12}'), "FAIL")
        self.assertEqual(video.capture_result(0, "bad json"), "NOT_RUN")

    def test_probe_run_and_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in (video.DXGI, video.H264):
                (Path(tmp) / name).touch()
            def invoke(command, **kwargs):
                name = Path(command[0]).name
                if name == video.DXGI:
                    return video.subprocess.CompletedProcess(command, 0, b'{"desktop_frames":60}', b'')
                return video.subprocess.CompletedProcess(command, 0, b'', (DECODE + "\n" + ENCODE).encode())
            with patch.object(video.sys, "platform", "win32"), patch.object(video.platform, "platform", return_value="test"), \
                    patch.object(video.sys, "argv", ["video", "--bin", tmp, "--out", tmp]), \
                    patch.object(video.subprocess, "run", side_effect=invoke):
                self.assertEqual(video.main(), 0)
            report = json.loads(next(Path(tmp).rglob("manifest.json")).read_text())
            self.assertEqual(list(report["results"].values()), ["PASS"] * 3)
            self.assertEqual(len(report["commands"]), 2)
            self.assertEqual(report["texture_input"], "NOT_RUN")

    def test_session_missing_evidence(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(video.sys, "platform", "win32"), \
                patch.object(video.platform, "platform", return_value="test"), \
                patch.object(video.sys, "argv", ["video", "--session", "--out", tmp]), \
                patch("builtins.input", side_effect=["y", "s", "y"]):
            self.assertEqual(video.main(), 2)
            report = json.loads(next(Path(tmp).rglob("manifest.json")).read_text())
            self.assertEqual(report["results"]["07_nvenc"], "NOT_RUN")
            self.assertFalse(report["commands"])


def trace_rows(mode, session):
    viewer = mode == "viewer"
    common = {"session_id": session, "attempt_id": "try" + session, "run_id": mode + session,
              "role": "viewer" if viewer else "host"}
    clock = (10000 if viewer else 100) * 1000000
    rows = [{"build_id": "a" * 40, "mode": mode},
            dict(common, event="video_start", hardware_h264=True, audio=False,
                 loopback=False, monotonic_us=clock)]
    if viewer:
        rows.append(dict(common, event="video_first_swap", monotonic_us=clock + 500000,
                         authorization_to_first_swap_ms=500, click_to_first_swap_ms=600,
                         gpu_texture=True))
    if not viewer:
        rows.append({"capture_path": diagnostics.CPU if mode == "cpu" else diagnostics.GPU})
    for second in range(136):
        sample = dict(common, event="video_sample", quality_index=0 if second < 2 else 2,
                      monotonic_us=clock + (second + 1) * 1000000)
        if viewer:
            sample.update(width=1920, height=1080, gpu_texture=True, qt_fps=59, receive_fps=60,
                          swap_ms=5, decode_ms=2, sink_replaced=0)
        else:
            sample.update(queue_us=second, encode_us=1200, submit_us=300 if mode == "auto" else 500, replaced=1)
            if mode == "cpu":
                sample.update(readback_us=4300)
        rows.append(sample)
    rows.append(dict(common, event="video_end", monotonic_us=clock + 137_000_000, trigger="local_end"))
    rows.append({"exit_code": 0})
    return rows


class VideoComparison(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.files = [self.root / f"{index}.jsonl" for index in range(4)]
        for index, mode in enumerate(("cpu", "viewer", "auto", "viewer")):
            rows = trace_rows(mode, str(index // 2))
            self.write(index, rows)

    def write(self, index, rows):
        self.files[index].write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")

    def test_warmup_local_clocks_missing_values_and_no_a2_claim(self):
        result = diagnostics.compare(self.files)
        self.assertEqual(result["A2"], "NOT_RUN")
        self.assertEqual(result["gpu_minus_cpu_mean"]["submit_us"], -200)
        self.assertNotIn("readback_us", result["gpu_minus_cpu_mean"])
        metrics = result["cpu"]["host"]["metrics"]
        self.assertEqual(metrics["queue_us"], {"mean": 72.5, "p95": 126, "n": 120})
        self.assertEqual(metrics["replaced"]["total"], 120)

    def test_dxgi_timings_must_match_across_recordings(self):
        for index in (1, 3):
            rows = trace_rows("viewer", str(index // 2))
            rows[2] = dict(event="video_first_present")
            for row in rows[3:-2]:
                row["dxgi_present_fps"] = row.pop("qt_fps")
                row["dxgi_present_ms"] = row.pop("swap_ms")
            self.write(index, rows)
            if index == 1:
                with self.assertRaises(ValueError):
                    diagnostics.compare(self.files)
        delta = diagnostics.compare(self.files)["gpu_minus_cpu_mean"]
        self.assertEqual(delta["dxgi_present_ms"], 0)
        self.assertNotIn("swap_ms", delta)

    def test_reject_mixed_invalid_or_missing_evidence(self):
        for index, change in [
                (2, lambda rows: rows.insert(-1, {"capture_path": "cpu_readback reason=nvenc_texture_encode"})),
                (2, lambda rows: rows.pop(2)),
                (0, lambda rows: rows[0].update(build_id="b" * 40)),
                (0, lambda rows: rows[1].update(audio=True)),
                (0, lambda rows: rows[1].update(hardware_h264=False)),
                (2, lambda rows: rows[30].update(readback_us=20)),
                (1, lambda rows: rows[30].update(gpu_texture=False)),
                (1, lambda rows: rows[30].update(width=1280)),
                (1, lambda rows: rows[30].update(quality_index=0)),
                (1, lambda rows: rows[30].update(qt_fps=float("nan"))),
                (3, lambda rows: rows[30].update(attempt_id="wrong")),
                (3, lambda rows: rows.insert(30, rows[1])),
                (3, lambda rows: rows.__delitem__(slice(30, 50))),
                (3, lambda rows: rows.__delitem__(slice(100, -1))),
                (3, lambda rows: rows.pop())]:
            with self.subTest(index=index, mutation=change):
                original = self.files[index].read_bytes()
                rows = [json.loads(line) for line in original.splitlines()]
                change(rows)
                self.write(index, rows)
                with self.assertRaises(ValueError):
                    diagnostics.compare(self.files)
                self.files[index].write_bytes(original)
        with self.assertRaisesRegex(ValueError, "different connections"):
            diagnostics.compare([self.files[i] for i in (0, 3, 2, 1)])

    def test_record_limits_environment_and_filters_unrelated_messages(self):
        (self.root / "miniremote-revision.txt").write_text("a" * 40 + "\n", encoding="ascii")
        with patch.object(diagnostics, "BIN", self.root), patch.object(diagnostics.subprocess, "Popen") as launch:
            child = launch.return_value.__enter__.return_value
            child.stderr = [b'unrelated message\n', b'video_trace={"event":"video_start"}\n',
                            b'capture_path=cpu_readback reason=forced\n']
            child.wait.return_value = 0
            with self.assertRaisesRegex(ValueError, "hardware H.264"):
                diagnostics.record("cpu", self.root)
            env = launch.call_args.kwargs["env"]
            self.assertEqual(env["MINIREMOTE_FORCE_CPU_CAPTURE"], "1")
            self.assertEqual(env["MINIREMOTE_VIDEO_TRACE"], "1")
        lines = next(self.root.rglob("host.jsonl")).read_bytes().splitlines()
        self.assertEqual([json.loads(line) for line in lines[1:]],
                         [{"event": "video_start"}, {"capture_path": diagnostics.CPU}, {"exit_code": 0}])


if __name__ == "__main__":
    unittest.main()
