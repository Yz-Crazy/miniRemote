import json
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest
from unittest.mock import patch


scripts = Path(__file__).resolve().parents[1] / "scripts"
run_suite = runpy.run_path(str(scripts / "run-nvidia-m0.py"))["run_suite"]


class NvidiaSuiteTest(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        root = Path(workspace.name)
        self.bin = root / "stage bin"
        self.bin.mkdir()
        self.output = root / "run 1"
        for name in ("remote-m0-texture-probe.exe", "remote-m0-h264-rtp-probe.exe",
                     "remote-m0-h264-peer-probe.exe", "miniremote_m0_rtc.dll"):
            (self.bin / name).write_bytes(b"test fixture")
        self.commands = []
        self.failure = None
        self.missing_report = False
        for mock in (patch("platform.platform", return_value="test"), patch("subprocess.run", side_effect=self.launch)):
            mock.start()
            self.addCleanup(mock.stop)

    def launch(self, command, *, stdout, stderr, **kwargs):
        if command[0] == "ffmpeg.exe":
            stdout.write(b"ffmpeg version test\n")
        elif command[0] == "nvidia-smi":
            if self.failure == "driver":
                raise FileNotFoundError("nvidia-smi")
            stdout.write(b"0, Test GPU, 123.45\n")
        else:
            self.assertEqual(command[1:6], ["-B", scripts / "check-h264-rtp-m0.py", "--nvidia",
                                           "--ffmpeg", "ffmpeg.exe"])
            case = command[-1]
            self.commands.append((case.name, command[6:-1]))
            if self.failure == case.name:
                stdout.write(b"probe failed")
                return subprocess.CompletedProcess(command, 7)
            case.mkdir()
            metrics = {"decode_adapter": "Test GPU", "decode_fps": 98.5, "unique_qt_swaps": 72}
            if "--tier" in command:
                tier = command[command.index("--tier") + 1]
                fps = {"1080p60": 60, "720p30": 30}[tier]
            else:
                tier, fps = "1080p120", 120
            metrics.update(tier=tier, target_fps=fps, sample_seconds=120 // fps,
                           sender={"sender_max_framerate": fps}, rtp_timestamp_fps=fps)
            (case / "metrics.json").write_text(json.dumps(metrics), encoding="ascii")
            if not self.missing_report:
                report = "nvdec-live.json" if "--live" in command else "nvdec-texture.json"
                (case / report).write_text('{"adapter":"Test GPU","screen_hz":144}', encoding="ascii")
        return subprocess.CompletedProcess(command, 0)

    def manifest(self):
        return json.loads((self.output / "manifest.json").read_bytes())

    def test_replay_and_both_live_modes_preserve_measurements(self):
        (self.bin / "miniremote-revision.txt").write_text("a" * 40 + "\n", encoding="ascii")
        (self.bin / "miniremote-webrtc-revision.txt").write_text("b" * 40 + "\n", encoding="ascii")
        run_suite(self.bin, "ffmpeg.exe", self.output)
        texture = self.bin / "remote-m0-texture-probe.exe"
        self.assertEqual(self.commands, [
            ("rtp-replay", ["--texture-probe", texture, self.bin / "remote-m0-h264-rtp-probe.exe"]),
            ("live", ["--live", texture]),
            ("encode-live", ["--live", "--encode-live", texture]),
        ])
        report = self.manifest()
        self.assertEqual(report["status"], "PASS")
        self.assertEqual(report["display_fps_status"], "NOT_RUN")
        self.assertEqual(report["build_id"], "a" * 40)
        self.assertEqual(report["libwebrtc"], "b" * 40)
        self.assertEqual(report["gpu_driver"], ["0, Test GPU, 123.45"])
        self.assertEqual(len(report["sha256"][texture.name]), 64)
        for case in report["cases"].values():
            self.assertEqual(case["status"], "PASS")
            self.assertEqual(case["unique_qt_swaps"], 72)
            self.assertEqual(case["decode_fps"], 98.5)
            self.assertEqual(case["screen_hz"], 144)

    def test_all_tiers_run_incremental_encoding_in_separate_directories(self):
        run_suite(self.bin, "ffmpeg.exe", self.output, all_tiers=True)
        report = self.manifest()
        self.assertNotIn("target_fps", report)
        self.assertEqual(len(self.commands), 5)
        for tier, fps in (("1080p60", 60), ("720p30", 30)):
            name = f"encode-live-{tier}"
            self.assertIn((name, ["--tier", tier, "--live", "--encode-live",
                                  self.bin / "remote-m0-texture-probe.exe"]), self.commands)
            case = report["cases"][name]
            self.assertEqual(case["sender"]["sender_max_framerate"], fps)
            self.assertEqual(case["sample_seconds"], 120 // fps)
            self.assertEqual(case["status"], "PASS")

    def test_first_failure_retains_exit_code_and_skips_later_cases(self):
        self.failure = "live"
        with self.assertRaisesRegex(ValueError, "live exited with 7"):
            run_suite(self.bin, "ffmpeg.exe", self.output)
        report = self.manifest()
        self.assertEqual(report["status"], "FAIL")
        self.assertEqual([case["status"] for case in report["cases"].values()], ["PASS", "FAIL", "NOT_RUN"])
        self.assertEqual(report["cases"]["live"]["exit_code"], 7)
        self.assertEqual((self.output / "live.log").read_bytes(), b"probe failed")
        self.assertEqual(len(self.commands), 2)

    def test_missing_driver_tool_does_not_run_probes(self):
        self.failure = "driver"
        with self.assertRaises(FileNotFoundError):
            run_suite(self.bin, "ffmpeg.exe", self.output)
        self.assertEqual(self.manifest()["status"], "NOT_RUN")
        self.assertEqual(self.commands, [])

    def test_success_without_texture_report_is_not_a_pass(self):
        self.missing_report = True
        with self.assertRaises(FileNotFoundError):
            run_suite(self.bin, "ffmpeg.exe", self.output)
        self.assertEqual(self.manifest()["cases"]["rtp-replay"]["status"], "FAIL")

    def test_existing_evidence_is_not_overwritten(self):
        self.output.mkdir()
        manifest = self.output / "manifest.json"
        manifest.write_bytes(b"previous evidence")
        with self.assertRaises(FileExistsError):
            run_suite(self.bin, "ffmpeg.exe", self.output)
        self.assertEqual(manifest.read_bytes(), b"previous evidence")
        self.assertEqual(self.commands, [])


if __name__ == "__main__":
    unittest.main()
