import argparse
import hashlib
import json
from pathlib import Path
import platform
import subprocess
import sys


def tool_info(command, output):
    with output.open("wb") as stream:
        subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, timeout=15, check=True)
    lines = output.read_text(encoding="utf-8", errors="replace").strip().splitlines()
    if not lines:
        raise ValueError(f"No version or device information in {output.name}")
    return lines


def run_suite(bin_dir, ffmpeg, run_dir, all_tiers=False):
    texture = bin_dir / "remote-m0-texture-probe.exe"
    rtp = bin_dir / "remote-m0-h264-rtp-probe.exe"
    verifier = Path(__file__).with_name("check-h264-rtp-m0.py")
    cases = {
        "rtp-replay": ["--texture-probe", texture, rtp],
        "live": ["--live", texture],
        "encode-live": ["--live", "--encode-live", texture],
    }
    if all_tiers:
        for tier in ("1080p60", "720p30"):
            cases[f"encode-live-{tier}"] = ["--tier", tier, "--live", "--encode-live", texture]
    manifest = {
        "run_id": run_dir.name, "system": platform.platform(), "python": platform.python_version(),
        "topology": "local_synthetic_loopback", "target_fps": 120, "display_fps_status": "NOT_RUN",
        "cases": {name: {"status": "NOT_RUN"} for name in cases},
        "status": "NOT_RUN",
    }
    if all_tiers:
        del manifest["target_fps"]
    run_dir.mkdir(parents=True)
    current = None
    try:
        files = [texture, rtp, bin_dir / "remote-m0-h264-peer-probe.exe", bin_dir / "miniremote_m0_rtc.dll",
                 verifier, verifier.with_name("m0_markers.py")]
        manifest["sha256"] = {path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in files}
        for key, filename in (("revision", "miniremote-revision.txt"), ("libwebrtc", "miniremote-webrtc-revision.txt")):
            stamp = bin_dir / filename
            if stamp.is_file():
                manifest[key] = stamp.read_text(encoding="ascii").strip()
        manifest["build_id"] = manifest.get("revision", manifest["sha256"][texture.name])
        manifest["ffmpeg"] = tool_info([ffmpeg, "-version"], run_dir / "ffmpeg-version.txt")[0]
        manifest["gpu_driver"] = tool_info(
            ["nvidia-smi", "--query-gpu=index,name,driver_version", "--format=csv,noheader"],
            run_dir / "gpu-driver.txt")

        for name, arguments in cases.items():
            print(f"Starting {name}", flush=True)
            current = manifest["cases"][name]
            directory = run_dir / name
            log = run_dir / f"{name}.log"
            with log.open("wb") as stream:
                result = subprocess.run([sys.executable, "-B", verifier, "--nvidia", "--ffmpeg", ffmpeg,
                                         *arguments, directory], stdout=stream, stderr=subprocess.STDOUT)
            current["exit_code"] = result.returncode
            if result.returncode:
                raise ValueError(f"{name} exited with {result.returncode}; see {log}")
            metrics = json.loads((directory / "metrics.json").read_bytes())
            report = "nvdec-texture.json" if name == "rtp-replay" else "nvdec-live.json"
            texture_info = json.loads((directory / report).read_bytes())
            current.update(adapter=texture_info["adapter"], screen_hz=texture_info["screen_hz"],
                           decode_adapter=metrics["decode_adapter"], decode_fps=metrics["decode_fps"],
                           unique_qt_swaps=metrics["unique_qt_swaps"])
            if all_tiers:
                current.update(tier=metrics["tier"], target_fps=metrics["target_fps"],
                               sample_seconds=metrics["sample_seconds"])
                if name != "rtp-replay":
                    current.update(sender=metrics["sender"], rtp_timestamp_fps=metrics["rtp_timestamp_fps"])
            if "presentation_mode" in metrics:
                current.update(presentation_mode=metrics["presentation_mode"],
                               superseded_frames=metrics["superseded_frames"], swap_samples=metrics["swap_samples"])
            current["status"] = "PASS"
            print(f"{name} passed: NVDEC {current['decode_fps']:.2f} fps, "
                  f"{current['unique_qt_swaps']} in-window Qt swaps (not display fps)")
        manifest["status"] = "PASS"
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError, KeyboardInterrupt) as error:
        manifest["error"] = str(error) or "Interrupted"
        if current is not None:
            current["status"] = manifest["status"] = "FAIL"
        raise
    finally:
        (run_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description="Run M0 NVIDIA replay and live loopbacks on a visible Windows desktop")
    parser.add_argument("run_dir", type=Path, help="New evidence directory")
    parser.add_argument("--bin-dir", type=Path, default=Path(__file__).resolve().parents[1] / "bin",
                        help="Extracted m0-rtc bin directory")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable with NVENC and CUDA support")
    parser.add_argument("--all-tiers", action="store_true", help="Also run 1080p60 and 720p30 live encoding")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("Requires Windows and a visible NVIDIA desktop")
    try:
        run_suite(args.bin_dir.resolve(), args.ffmpeg, args.run_dir.resolve(), args.all_tiers)
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        parser.exit(1, f"M0 NVIDIA checks stopped: {error}\n")
    print(f"Functional checks passed. See {args.run_dir / 'manifest.json'}")


if __name__ == "__main__":
    main()
