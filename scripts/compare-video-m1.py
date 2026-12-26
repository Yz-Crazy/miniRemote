"""Record Windows M1 diagnostics, compare stages or measure three A2 camera runs."""
import argparse
import datetime
import json
import os
from pathlib import Path
import re
import subprocess
import sys


BIN = Path(__file__).resolve().parents[1] / "bin"
CPU = "cpu_readback reason=forced"
GPU = "d3d11_nv12_nvenc"
HOST = ("acquire_us", "readback_us", "queue_us", "submit_us", "encoder_wait_us",
        "encode_us", "send_delay_us", "replaced")
VIEWER = ("receive_fps", "qt_fps", "swap_ms", "dxgi_present_fps", "dxgi_present_ms", "frame_ms", "rtt_ms", "loss_percent",
          "video_mbps", "jitter_buffer_ms", "decode_ms", "sink_wait_ms", "sink_replaced")


def record(mode, output):
    build = (BIN / "miniremote-revision.txt").read_text(encoding="ascii").strip()
    if not re.fullmatch("[0-9a-f]{40}", build):
        raise ValueError("Expected a Windows full package with a commit ID")
    role = "viewer" if mode == "viewer" else "host"
    exe = BIN / f"remote-{role}.exe"
    env = dict(os.environ, MINIREMOTE_VIDEO_TRACE="1", QT_FORCE_STDERR_LOGGING="1",
               QT_MESSAGE_PATTERN="%{message}", MINIREMOTE_FORCE_CPU_CAPTURE="1" if mode == "cpu" else "0")
    directory = output / build / datetime.datetime.now().strftime(f"video-{mode}-%Y%m%d-%H%M%S-%f")
    directory.mkdir(parents=True)
    path = directory / f"{role}.jsonl"
    print("Connect once, select 1080p60, keep motion for at least 135 s, then exit the app.", flush=True)
    print(path, flush=True)
    with path.open("x", encoding="utf-8") as stream:
        def write(data):
            print(json.dumps(data), file=stream, flush=True)

        write({"build_id": build, "mode": mode})
        with subprocess.Popen([str(exe)], env=env, stderr=subprocess.PIPE) as child:
            for line in child.stderr:
                if line.startswith(b"video_trace="):
                    write(json.loads(line.split(b"=", 1)[1]))
                elif line.startswith(b"capture_path="):
                    route = line.split(b"=", 1)[1].strip().decode("ascii")
                    write({"capture_path": route})
                    print("capture_path", route, flush=True)
            code = child.wait()
        write({"exit_code": code})
    if code:
        raise ValueError(f"{exe.name} exited with {code}")
    summary = read_trace(path, mode)
    print("Recorded", summary["samples"], "intervals for session", summary["session_id"])


def read_trace(path, mode):
    role = "viewer" if mode == "viewer" else "host"
    with path.open(encoding="utf-8-sig") as stream:
        rows = [json.loads(line) for line in stream]
    if len(rows) < 4 or not all(isinstance(row, dict) for row in rows):
        raise ValueError(f"{path}: incomplete recording")
    header, start, *samples, end = rows
    build = header.get("build_id")
    if (header.get("mode") != mode or not isinstance(build, str) or not re.fullmatch("[0-9a-f]{40}", build)
            or start.get("event") != "video_start" or end != {"exit_code": 0}):
        raise ValueError(f"{path}: expected one completed {mode} recording")
    if start.get("hardware_h264") is not True or start.get("loopback") is not False or type(start.get("audio")) is not bool:
        raise ValueError(f"{path}: expected a two-PC hardware H.264 session")
    ids = {key: start.get(key) for key in ("run_id", "session_id", "attempt_id")}
    if not all(isinstance(value, str) and value for value in ids.values()) or start.get("role") != role:
        raise ValueError(f"{path}: missing identifiers or wrong role")
    paths = [row["capture_path"] for row in samples if "capture_path" in row]
    expected = {"cpu": [CPU], "auto": [GPU], "viewer": []}[mode]
    if paths != expected:
        raise ValueError(f"{path}: expected {expected}, observed {paths}. Check fallback or reconnect.")
    previous = start.get("monotonic_us")
    window = []
    first = None
    for row in samples:
        if "capture_path" in row:
            continue
        if row.get("event") in ("video_first_swap", "video_first_present", "video_end"):
            continue
        stamp = row.get("monotonic_us")
        if (row.get("event") != "video_sample" or row.get("role") != role
                or any(row.get(key) != value for key, value in ids.items())
                or type(previous) is not int or type(stamp) is not int or stamp <= previous):
            raise ValueError(f"{path}: mixed sessions or invalid sample order")
        if first is not None and previous - first < 130_000_000 and stamp - previous > 2_000_000:
            raise ValueError(f"{path}: gap in 1080p60 diagnostics at {stamp} us")
        previous = stamp
        if row.get("quality_index") != 2:
            if first is not None:
                raise ValueError(f"{path}: quality changed after selecting 1080p60")
            continue
        if first is None:
            first = stamp
        # Select by report timestamp, using only this process's clock.
        if 10_000_000 < stamp - first <= 130_000_000:
            if role == "viewer" and (row.get("width"), row.get("height"), row.get("gpu_texture")) != (1920, 1080, True):
                raise ValueError(f"{path}: expected 1920x1080 GPU presentation")
            window.append(row)
    if first is None or previous - first < 130_000_000 or not window:
        raise ValueError(f"{path}: need 10 s warmup and 120 s of 1080p60 diagnostics")
    metrics = {}
    for key in HOST if role == "host" else VIEWER:
        values = [row[key] for row in window if key in row]
        if not values:
            continue
        if not all(type(v) in (int, float) and 0 <= v < 2**63 for v in values):
            raise ValueError(f"{path}: invalid {key}")
        values.sort()
        metrics[key] = {"n": len(values), "mean": sum(values) / len(values),
                        "p95": values[(95 * len(values) - 1) // 100]}
        if key in ("replaced", "sink_replaced"):
            metrics[key]["total"] = sum(values)
    required = ("queue_us", "submit_us", "encode_us")
    if role == "viewer":
        native = "dxgi_present_fps" in metrics or "dxgi_present_ms" in metrics
        if native and ("qt_fps" in metrics or "swap_ms" in metrics):
            raise ValueError(f"{path}: mixed DXGI and Qt measurements")
        timing = ("dxgi_present_fps", "dxgi_present_ms") if native else ("qt_fps", "swap_ms")
        required = ("receive_fps", "decode_ms", *timing)
    if any(key not in metrics for key in required) or (mode == "cpu" and "readback_us" not in metrics):
        raise ValueError(f"{path}: missing stage measurements")
    if mode == "auto" and "readback_us" in metrics:
        raise ValueError(f"{path}: unexpected CPU readback on GPU path")
    return {"build_id": build, **ids, "audio": start["audio"], "capture_path": paths[0] if paths else None,
            "window_start_us": first + 10_000_000, "window_end_us": first + 130_000_000,
            "samples": len(window), "metrics": metrics}


def compare(files):
    cpu, viewer1, auto, viewer2 = [read_trace(path, mode) for path, mode in
                                  zip(files, ("cpu", "viewer", "auto", "viewer"))]
    for host, viewer in ((cpu, viewer1), (auto, viewer2)):
        if any(host[key] != viewer[key] for key in ("session_id", "attempt_id")):
            raise ValueError("Host and viewer logs belong to different connections")
    if cpu["session_id"] == auto["session_id"] or any(
            row[key] != cpu[key] for row in (viewer1, auto, viewer2) for key in ("build_id", "audio")):
        raise ValueError("Expected two separate sessions with the same build and audio setting")
    if ("dxgi_present_fps" in viewer1["metrics"]) != ("dxgi_present_fps" in viewer2["metrics"]):
        raise ValueError("Viewer recordings use different presentation paths")
    delta = {}
    for before, after in ((cpu, auto), (viewer1, viewer2)):
        for key, metric in before["metrics"].items():
            if key in after["metrics"]:
                delta[key] = after["metrics"][key]["mean"] - metric["mean"]
    return {"case": "m1_video_diagnostics", "A2": "NOT_RUN", "warmup_s": 10, "window_s": 120,
            "cpu": {"host": cpu, "viewer": viewer1}, "gpu": {"host": auto, "viewer": viewer2},
            "gpu_minus_cpu_mean": delta}


def camera_rounds(directories, fps, mode):
    from m1_camera import LIMITS, SECONDS, WARMUP, analyze_round

    if len(directories) != 3:
        raise ValueError("Expected three camera rounds")
    rounds = []
    sessions, sources = set(), set()
    for directory in directories:
        host = read_trace(directory / "host.jsonl", mode)
        viewer = read_trace(directory / "viewer.jsonl", "viewer")
        if any(host[key] != viewer[key] for key in ("session_id", "attempt_id", "build_id", "audio")):
            raise ValueError(f"{directory}: mismatched host and viewer recordings")
        if rounds and any(host[key] != rounds[0]["host"][key] for key in ("build_id", "audio")):
            raise ValueError("Use the same build and audio setting in all three rounds")
        if host["session_id"] in sessions:
            raise ValueError("Expected three distinct sessions")
        sessions.add(host["session_id"])
        try:
            source = (directory / "screen.gray").read_bytes()
            if source in sources:
                raise ValueError("Repeated camera recording")
            sources.add(source)
            result = analyze_round(directory, fps, source)
        except (ValueError, OSError) as error:
            result = {"camera_status": "NOT_RUN", "reason": str(error)}
        rounds.append({"host": host, "viewer": viewer, **result})
    statuses = [row["camera_status"] for row in rounds]
    status = "FAIL" if "FAIL" in statuses else "NOT_RUN" if "NOT_RUN" in statuses else "PASS"
    return {"case": "m1_a2_camera", "camera_status": status, "mode": mode, "limits": LIMITS,
            "warmup_s": WARMUP, "window_s": SECONDS, "rounds": rounds}


def save_metrics(root, name, build, metrics):
    run_id = datetime.datetime.now().strftime(name + "-%Y%m%d-%H%M%S-%f")
    directory = root / build / run_id
    directory.mkdir(parents=True)
    path = directory / "metrics.json"
    path.write_text(json.dumps(metrics, indent=2) + "\n", encoding="utf-8")
    print(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--record", choices=("cpu", "auto", "viewer"), help="launch one installed Windows client")
    action.add_argument("--compare", nargs=4, type=Path, metavar=("CPU_HOST", "CPU_VIEWER", "AUTO_HOST", "AUTO_VIEWER"))
    action.add_argument("--camera", nargs=3, type=Path, metavar=("ROUND1", "ROUND2", "ROUND3"))
    parser.add_argument("--capture-fps", type=int, help="actual camera rate for --camera, at least 240")
    parser.add_argument("--cpu", action="store_true", help="measure three CPU baseline rounds with --camera")
    parser.add_argument("--out", type=Path, default=Path("artifacts"))
    args = parser.parse_args()
    if not args.camera and (args.cpu or args.capture_fps is not None):
        parser.error("--cpu and --capture-fps require --camera")
    if args.camera and (args.capture_fps is None or args.capture_fps < 240):
        parser.error("--camera requires --capture-fps of at least 240")
    try:
        if args.record:
            if sys.platform != "win32":
                parser.error("Record on Windows using the installed full package.")
            record(args.record, args.out)
        elif args.camera:
            metrics = camera_rounds(args.camera, args.capture_fps, "cpu" if args.cpu else "auto")
            save_metrics(args.out, "a2-camera", metrics["rounds"][0]["host"]["build_id"], metrics)
            for index, row in enumerate(metrics["rounds"], 1):
                if "reason" in row:
                    print("Round", index, row["camera_status"], row["reason"])
                    continue
                print("Round", index, row["camera_status"], {k: row[k] for k in
                      ("display_fps", "interval_p95_ms", "input_p50_ms", "input_p95_ms", "feedback_count", "failures")})
            return {"PASS": 0, "FAIL": 1, "NOT_RUN": 2}[metrics["camera_status"]]
        else:
            metrics = compare(args.compare)
            save_metrics(args.out, "video-compare", metrics["cpu"]["host"]["build_id"], metrics)
            print("GPU minus CPU (means of interval readings, not end-to-end)")
            for name, delta in metrics["gpu_minus_cpu_mean"].items():
                print(f"{name:24} {delta:+.3f}")
    except (OSError, ValueError) as error:
        parser.exit(2, f"NOT_RUN: {error}\n")


if __name__ == "__main__":
    sys.exit(main())
