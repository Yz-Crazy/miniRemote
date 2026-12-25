"""Windows M1 video checks. Run with --help. Only local probes and operator observations."""
import argparse
import datetime
import json
import math
import os
from pathlib import Path
import platform
import subprocess
import sys


ROOT = Path(__file__).resolve().parent.parent
DXGI = "remote-m0-dxgi-probe.exe"
H264 = "m1-h264-tests.exe"
PASS, FAIL, SKIP = "PASS", "FAIL", "NOT_RUN"


def capture_result(code, output):
    if code is None:
        return SKIP
    if code:
        return FAIL
    try:
        data = json.loads(output)
    except ValueError:
        return SKIP
    if not isinstance(data, dict):
        return SKIP
    value = data.get("desktop_frames")
    if type(value) not in (float, int) or not math.isfinite(value):
        return SKIP
    return PASS if value > 0 else FAIL


def texture_result(log):
    marker = "D3D11 BGRA -> scaled NV12 -> NVENC/NVDEC"
    if "FAIL: " + marker in log:
        return FAIL
    return PASS if "PASS: " + marker + ", texture lease and rate update" in log else SKIP


def hardware_results(code, log):
    # The combined test can exit successfully without opening NVENC.
    if code in (None, 77):
        return SKIP, SKIP
    loop = "NVENC/NVDEC loopback"
    encoder = SKIP
    if "FAIL: " + loop in log or texture_result(log) == FAIL:
        encoder = FAIL
    elif "PASS: " + loop + " and rate update" in log:
        encoder = PASS
    if code:
        # An encoder failure ends the probe before it checks D3D11.
        return encoder, SKIP if encoder == FAIL else FAIL
    markers = ("H.264 High 4.2 320x180 red IDR/P/IDR",
               "hardware decoder 320x180 -> 640x360 -> 320x180",
               "CUDA to D3D11 RGBA texture",
               "retained surface after resize and decoder shutdown")
    decoder = PASS if all("PASS: " + m in log for m in markers) else SKIP
    return encoder, decoder


def run_probe(directory, name, arguments, timeout, output, records):
    exe = directory / name
    command = [str(exe)] + arguments
    record = {"command": command, "exit_code": None}
    records.append(record)
    print("Running", name, flush=True)
    if not exe.is_file():
        record["error"] = "Missing probe. Supply --bin or use a Windows full source build with BUILD_TESTING=ON."
        print(record["error"], exe)
        return None, "", ""
    env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1")
    try:
        process = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 timeout=timeout, env=env)
        stdout, stderr = process.stdout, process.stderr
        record["exit_code"] = process.returncode
    except subprocess.TimeoutExpired as error:
        stdout, stderr = error.stdout or b"", error.stderr or b""
        record.update(exit_code=-1, error="timeout")
    except OSError as error:
        record["error"] = str(error)
        print(error)
        return None, "", ""
    (output / (exe.stem + ".stdout")).write_bytes(stdout)
    (output / (exe.stem + ".stderr")).write_bytes(stderr)
    return record["exit_code"], stdout.decode("utf-8-sig", "replace"), stderr.decode("utf-8", "replace")


def observed(prompt):
    while True:
        try:
            answer = input(prompt + " [y/n/s=skip] ").strip().lower()
        except EOFError:
            return SKIP
        if answer in ("y", "n", "s"):
            return {"y": PASS, "n": FAIL, "s": SKIP}[answer]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, help="folder containing Windows probe executables")
    parser.add_argument("--seconds", type=int, default=10, choices=range(1, 121), metavar="1..120")
    parser.add_argument("--display", help=r"DXGI display, for example \\.\DISPLAY2")
    parser.add_argument("--session", action="store_true", help="record manual observations from a live two-PC session")
    parser.add_argument("--build-id", help="build label or short commit for both PCs")
    parser.add_argument("--out", type=Path, default=Path("artifacts"))
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("Run on Windows with an interactive desktop.")
    if args.session and (args.bin or args.display):
        parser.error("--bin and --display apply only to local probes")
    if args.build_id and (not all(ord(c) < 128 for c in args.build_id) or not all(c.isalnum() or c in "-_" for c in args.build_id)):
        parser.error("Use letters, digits, '-' or '_' in --build-id")
    build = args.build_id or "m1-local"
    mode = "session" if args.session else "probe"
    run_id = "video-678-" + mode + datetime.datetime.now().strftime("-%Y%m%d-%H%M%S-%f")
    output = (args.out / build / run_id).resolve()
    output.mkdir(parents=True)
    report = {"build_id": build, "run_id": run_id, "system": platform.platform(),
              "mode": mode, "commands": [], "results": {}}
    results = report["results"]
    if args.session:
        print("Use the same full build on two PCs. Connect normally to the real Windows desktop.")
        print("Play a moving video on the host. Check Session Info on the viewer and GPU engines in Task Manager.")
        print("Record only what you saw. Use s if evidence is missing.")
        results["06_dxgi"] = observed("DXGI desktop selected and real desktop motion visible on viewer?")
        results["07_nvenc"] = observed("H.264 hardware encoding and NVIDIA Video Encode active on host?")
        results["08_nvdec_d3d11"] = observed("H.264 hardware decoding, NVIDIA Video Decode active on viewer,"
                                               " GPU D3D11 texture and correct moving picture?")
    else:
        directory = args.bin or ROOT / "out" / "build" / "windows-release"
        if not args.bin and not directory.is_dir() and (ROOT / "bin").is_dir():
            directory = ROOT / "bin"
        directory = directory.resolve()
        print("Keep the selected desktop moving during capture.", flush=True)
        options = ["--seconds", str(args.seconds)]
        if args.display:
            options += ["--display", args.display]
        code, stdout, _ = run_probe(directory, DXGI, options, args.seconds + 15, output, report["commands"])
        results["06_dxgi"] = capture_result(code, stdout)
        code, stdout, stderr = run_probe(directory, H264, [], 30, output, report["commands"])
        log = stdout + "\n" + stderr
        results["07_nvenc"], results["08_nvdec_d3d11"] = hardware_results(code, log)
        report["texture_input"] = texture_result(log)
        print("texture_input", report["texture_input"])
    exit_code = 1 if FAIL in results.values() else 2 if SKIP in results.values() else 0
    report["exit_code"] = exit_code
    manifest = output / "manifest.json"
    manifest.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    for name, result in results.items():
        print(name, result)
    print(manifest)
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
