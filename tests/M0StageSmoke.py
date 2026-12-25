import argparse
import os
from pathlib import Path
import subprocess
import sys


def check_stage(stage, variant):
    env = os.environ.copy()
    root = Path(os.environ["SystemRoot"])
    env["PATH"] = f"{root / 'System32'};{root}"
    for key in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH"):
        env.pop(key, None)
    env.update(QT_QPA_PLATFORM="windows", QT_QUICK_BACKEND="software", QT_FORCE_STDERR_LOGGING="1")

    programs = [("remote-host", "--smoke-test"), ("remote-viewer", "--smoke-test"),
                ("remote-m1-audio-probe", "--help")]
    if variant == "full":
        for module in ("m0_markers.py", "m1_camera.py"):
            if not (stage.parent / "scripts" / module).is_file():
                raise FileNotFoundError(module)
        programs.extend([("remote-m0-h264-probe",), ("remote-m0-h264-rtp-probe", "--self-test"),
                         ("remote-m0-dxgi-probe", "--help"), ("m1-h264-tests", "--help")])
        for script in ("run-video-m1.py", "compare-video-m1.py", "check-av-m1.py", "check-first-frame-m1.py",
                       "check-stability-m1.py"):
            subprocess.run([sys.executable, "-B", stage.parent / "scripts" / script, "--help"],
                           cwd=stage, env=env, timeout=20, check=True)

    for name, *arguments in programs:
        print("Starting", name, *arguments, flush=True)
        subprocess.run([stage / f"{name}.exe", *arguments], cwd=stage, env=env,
                       stdout=sys.stdout, stderr=sys.stderr, timeout=20, check=True)
        print(name, "passed", flush=True)


def main():
    parser = argparse.ArgumentParser(description="Smoke test staged Windows clients without developer paths.")
    parser.add_argument("stage_bin", type=Path)
    parser.add_argument("--variant", choices=("clients", "full"), required=True)
    args = parser.parse_args()
    if sys.platform != "win32" or not args.stage_bin.is_dir():
        parser.error("Expected an installed bin directory on Windows")
    try:
        check_stage(args.stage_bin.resolve(), args.variant)
    except (OSError, subprocess.SubprocessError) as error:
        sys.exit(f"Staged startup failed: {error}")


if __name__ == "__main__":
    main()
