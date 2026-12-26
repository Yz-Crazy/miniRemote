"""Verify a 30-minute M1 desktop or game session from host and viewer trace JSONL files."""
import argparse
import json
from pathlib import Path
import sys


DEFAULT_DURATION_S = 1800
DEFAULT_MAX_GAP_MS = 2500


class StabilityFailure(ValueError):
    pass


def read(path):
    rows = []
    with Path(path).open(encoding="utf-8-sig") as stream:
        for index, line in enumerate(stream, 1):
            try:
                row = json.loads(line)
            except json.JSONDecodeError as error:
                raise ValueError(f"{path}:{index}: invalid JSON") from error
            if not isinstance(row, dict):
                raise ValueError(f"{path}:{index}: expected a JSON object")
            rows.append(row)
    if len(rows) < 4 or "exit_code" not in rows[-1]:
        raise ValueError(f"{path}: expected a complete recording with an exit code")
    if rows[-1]["exit_code"] != 0:
        raise StabilityFailure(f"{path}: client process exited with code {rows[-1]['exit_code']}")
    return rows[0], rows[1:-1]


def analyze(path, role, mode, required_route, duration_s, max_gap_ms):
    header, rows = read(path)
    if header.get("mode") != mode:
        raise ValueError(f"{path}: expected recording mode {mode}")
    build = header.get("build_id")
    if not isinstance(build, str) or len(build) != 40 or any(char not in "0123456789abcdef" for char in build):
        raise ValueError(f"{path}: invalid build_id")
    events = [row for row in rows if row.get("event") in ("video_start", "video_sample", "video_end")]
    capture_paths = [row.get("capture_path") for row in rows if "capture_path" in row]
    if not events or events[0]["event"] != "video_start":
        raise ValueError(f"{path}: invalid video event order, expected video_start first")
    start = events[0]
    end = events[-1] if events[-1]["event"] == "video_end" else None
    samples = events[1:-1] if end else events[1:]
    if any(row["event"] != "video_sample" for row in samples):
        raise ValueError(f"{path}: invalid video event order")
    if not samples:
        raise ValueError(f"{path}: expected one video_start and continuous video_sample events")
    if (start.get("role") != role or start.get("hardware_h264") is not True or
            start.get("loopback") is not False):
        raise ValueError(f"{path}: expected a two-PC hardware H.264 session for {role}")
    ids = {key: start.get(key) for key in ("run_id", "session_id", "attempt_id")}
    if not all(isinstance(value, str) and value for value in ids.values()):
        raise ValueError(f"{path}: video_start is missing session identifiers")
    if start.get("audio") is not True:
        raise ValueError(f"{path}: video_start must confirm shared system audio")
    if mode == "auto" and (capture_paths != ["d3d11_nv12_nvenc"]):
        raise ValueError(f"{path}: expected exactly one d3d11_nv12_nvenc capture path")
    if mode == "viewer" and capture_paths:
        raise ValueError(f"{path}: viewer log must not contain a host capture path")

    previous = start.get("monotonic_us")
    if type(previous) is not int or previous < 0:
        raise ValueError(f"{path}: invalid video_start timestamp")
    intervals = []
    fps_values = []
    fps_key = "dxgi_present_fps" if "dxgi_present_fps" in samples[0] else "qt_fps"
    zero_fps = 0
    routes = {}
    quality = {}
    for row in samples:
        stamp = row.get("monotonic_us")
        if (row.get("role") != role or any(row.get(key) != value for key, value in ids.items()) or
                type(stamp) is not int or stamp <= previous):
            raise ValueError(f"{path}: mixed sessions or invalid sample order")
        if stamp - previous > max_gap_ms * 1000:
            raise StabilityFailure(f"{path}: video sample gap exceeds {max_gap_ms} ms")
        intervals.append(stamp - previous)
        previous = stamp
        tier = row.get("quality_index")
        if type(tier) is not int or tier < 0:
            raise ValueError(f"{path}: invalid quality_index")
        quality[tier] = quality.get(tier, 0) + 1
        if role == "viewer":
            if (type(row.get("width")) is not int or row["width"] <= 0 or
                    type(row.get("height")) is not int or row["height"] <= 0 or
                    row.get("gpu_texture") is not True):
                raise ValueError(f"{path}: viewer sample lacks a GPU-presented video frame")
            fps = row.get("receive_fps")
            if type(fps) not in (int, float) or not 0 <= fps < 1000:
                raise ValueError(f"{path}: invalid receive_fps")
            presented = row.get(fps_key)
            if "qt_fps" in row and "dxgi_present_fps" in row:
                raise ValueError(f"{path}: mixed DXGI and Qt measurements")
            if type(presented) not in (int, float) or not 0 <= presented < 1000:
                raise ValueError(f"{path}: invalid {fps_key}")
            if fps <= 0 or presented <= 0:
                zero_fps += 1
            fps_values.append({"receive_fps": fps, fps_key: presented})
            route = row.get("route")
            if route not in ("direct_udp", "relay"):
                raise ValueError(f"{path}: sample is missing a recognized selected ICE route")
            routes[route] = routes.get(route, 0) + 1
            if required_route != "any" and route != required_route:
                raise StabilityFailure(f"{path}: selected ICE route changed to {route}")

    if end:
        if end.get("role") != role or any(end.get(key) != value for key, value in ids.items()):
            raise ValueError(f"{path}: video_end belongs to another session")
        end_stamp = end.get("monotonic_us")
        if type(end_stamp) is not int or end_stamp < previous:
            raise ValueError(f"{path}: invalid video_end timestamp")
        if end_stamp - previous > max_gap_ms * 1000:
            raise StabilityFailure(f"{path}: video sample gap before video_end exceeds {max_gap_ms} ms")
        intervals.append(end_stamp - previous)
        if end_stamp - start["monotonic_us"] < duration_s * 1_000_000:
            raise StabilityFailure(f"{path}: video session ended before {duration_s} s")
        previous = end_stamp

    duration_us = previous - start["monotonic_us"]
    if duration_us < duration_s * 1_000_000:
        raise ValueError(f"{path}: sampled session lasted only {duration_us / 1e6:.3f} s")
    if zero_fps:
        raise StabilityFailure(f"{path}: {zero_fps} viewer samples had zero receive or presentation FPS")
    return {"build_id": build, "role": role, "mode": mode, **ids, "audio": start["audio"],
            "duration_s": duration_us / 1_000_000, "sample_count": len(samples),
            "max_sample_gap_ms": max(intervals) / 1000,
            "zero_fps_samples": zero_fps, "quality_samples": quality, "end_trigger":
            end.get("trigger") if end else None, "routes": routes, "capture_paths": capture_paths,
            "min_receive_fps": min((row["receive_fps"] for row in fps_values), default=None),
            f"min_{fps_key}": min((row[fps_key] for row in fps_values), default=None)}


def measure(host_path, viewer_path, required_route="any", duration_s=DEFAULT_DURATION_S,
            max_gap_ms=DEFAULT_MAX_GAP_MS):
    host = analyze(host_path, "host", "auto", required_route, duration_s, max_gap_ms)
    viewer = analyze(viewer_path, "viewer", "viewer", required_route, duration_s, max_gap_ms)
    for key in ("session_id", "attempt_id", "audio"):
        if host[key] != viewer[key]:
            raise ValueError(f"host and viewer have different {key}")
    if host["build_id"] != viewer["build_id"]:
        raise ValueError("host and viewer use different builds")
    return {"case": "m1_a9_stability", "stability_status": "PASS",
            "required_route": required_route, "minimum_duration_s": duration_s,
            "maximum_sample_gap_ms": max_gap_ms, "host": host, "viewer": viewer,
            "physical_freeze_check": "NOT_RUN", "A9": "NOT_RUN"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path, help="host JSONL produced by compare-video-m1.py --record auto")
    parser.add_argument("viewer", type=Path, help="viewer JSONL produced by compare-video-m1.py --record viewer")
    parser.add_argument("--route", choices=("direct_udp", "relay", "any"), default="any")
    parser.add_argument("--duration-s", type=int, default=DEFAULT_DURATION_S)
    parser.add_argument("--max-gap-ms", type=int, default=DEFAULT_MAX_GAP_MS)
    args = parser.parse_args()
    if args.duration_s < 1 or args.max_gap_ms < 1000:
        parser.error("--duration-s must be positive and --max-gap-ms at least 1000")
    try:
        report = measure(args.host, args.viewer, args.route, args.duration_s, args.max_gap_ms)
        report["reason"] = "Physical camera evidence is required to verify sustained display freezes"
        print(json.dumps(report, indent=2))
        return 0
    except StabilityFailure as error:
        print(json.dumps({"case": "m1_a9_stability", "A9": "FAIL",
                          "stability_status": "FAIL", "reason": str(error)}, indent=2))
        return 1
    except (OSError, ValueError) as error:
        print(json.dumps({"case": "m1_a9_stability", "A9": "NOT_RUN",
                          "stability_status": "NOT_RUN", "reason": str(error)}, indent=2))
        return 2


if __name__ == "__main__":
    sys.exit(main())
