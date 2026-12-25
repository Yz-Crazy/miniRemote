import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("video", Path(__file__).resolve().parents[1] / "scripts/run-video-m1.py")
video = importlib.util.module_from_spec(spec)
spec.loader.exec_module(video)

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


if __name__ == "__main__":
    unittest.main()
