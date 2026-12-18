import io
from pathlib import Path
import runpy
import subprocess
import unittest
from unittest.mock import patch


generate = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/build-webrtc-m0.py"))["generate"]
sharing_error = (b"[ERROR:file_writer.cc(45)] CreateFile failed for path D:/rtc/out/gn_logs.txt: "
                 b"The process cannot access the file because it is being used by another process. (0x20)\r\n")


class WebRTCBuildTest(unittest.TestCase):
    def setUp(self):
        self.run_gn = patch("subprocess.run").start()
        self.sleep = patch("time.sleep").start()
        self.stdout = patch("sys.stdout", new=io.TextIOWrapper(io.BytesIO())).start()
        self.addCleanup(patch.stopall)

    def generate(self, code, output):
        self.run_gn.return_value = subprocess.CompletedProcess(["gn", "gen"], code, output)
        generate("gn", "src", "out/m0", "out/overlay", {})

    def test_single_worker_preserves_strict_generation(self):
        self.generate(0, b"Done.\n")
        self.run_gn.assert_called_once()
        self.assertEqual(self.run_gn.call_args.args[0], ["gn", "gen", "out/m0", "--root-target=//out/overlay",
                                                       "--fail-on-unused-args", "--threads=1"])
        self.sleep.assert_not_called()

    def test_sharing_violation_retries_same_command_once(self):
        self.generate(1, sharing_error)
        self.assertIn(sharing_error, self.stdout.buffer.getvalue())
        self.sleep.assert_called_once_with(1)
        first, retry = self.run_gn.call_args_list
        self.assertEqual(first.args, retry.args)
        self.assertTrue(retry.kwargs["check"])

    def test_failed_retry_propagates(self):
        self.run_gn.side_effect = [subprocess.CompletedProcess(["gn"], 1, sharing_error),
                                   subprocess.CalledProcessError(2, ["gn"])]
        with self.assertRaises(subprocess.CalledProcessError) as failure:
            generate("gn", "src", "out/m0", "out/overlay", {})
        self.assertEqual(failure.exception.returncode, 2)
        self.assertEqual(self.run_gn.call_count, 2)

    def test_other_errors_fail_immediately(self):
        for error in (sharing_error.replace(b"0x20", b"0x5"), sharing_error.replace(b"gn_logs.txt", b"other.txt"),
                      b"ERROR: Build argument has no effect."):
            with self.subTest(error=error), self.assertRaises(subprocess.CalledProcessError):
                self.generate(1, error)
        self.sleep.assert_not_called()


if __name__ == "__main__":
    unittest.main()
