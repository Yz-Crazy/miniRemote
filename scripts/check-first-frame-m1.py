"""Summarize authorization-to-first-frame samples from MINIREMOTE_VIDEO_TRACE logs."""
import argparse
import json
from pathlib import Path
import sys


DEFAULT_ATTEMPTS = 10
DEFAULT_LIMIT_MS = 2000.0


def percentile(values, rank=95):
    ordered = sorted(values)
    return ordered[(rank * len(ordered) - 1) // 100]


def load(path):
    rows = []
    with Path(path).open(encoding="utf-8-sig") as stream:
        for number, line in enumerate(stream, 1):
            try:
                row = json.loads(line)
            except json.JSONDecodeError as error:
                raise ValueError(f"{path}:{number}: invalid JSON") from error
            if not isinstance(row, dict):
                raise ValueError(f"{path}:{number}: expected an object")
            rows.append(row)
    return rows


def measure(paths, attempts=DEFAULT_ATTEMPTS, limit_ms=DEFAULT_LIMIT_MS):
    starts = {}
    swaps = {}
    builds = set()
    timing_event = None
    for path in paths:
        for row in load(path):
            if row.get("role") != "viewer":
                continue
            event = row.get("event")
            session = row.get("session_id")
            attempt = row.get("attempt_id")
            if event not in ("video_start", "video_first_swap", "video_first_present"):
                continue
            if not isinstance(session, str) or not session or not isinstance(attempt, str) or not attempt:
                raise ValueError(f"{path}: {event} is missing session_id or attempt_id")
            key = (session, attempt)
            stamp = row.get("monotonic_us")
            if type(stamp) is not int or stamp < 0:
                raise ValueError(f"{path}: {event} has an invalid monotonic_us")
            if event == "video_start":
                if key in starts:
                    raise ValueError(f"{path}: duplicate video_start for {key}")
                starts[key] = row
                build = row.get("build_id")
                if isinstance(build, str) and build:
                    builds.add(build)
            else:
                if timing_event and event != timing_event:
                    raise ValueError("Cannot combine DXGI submission and Qt swap timings")
                timing_event = event
                timing = "present" if event == "video_first_present" else "swap"
                if key in swaps:
                    raise ValueError(f"{path}: duplicate {event} for {key}")
                value = row.get(f"authorization_to_first_{timing}_ms")
                click = row.get(f"click_to_first_{timing}_ms")
                if (type(value) not in (int, float) or not 0 <= value < 120_000 or
                        type(click) not in (int, float) or not 0 <= click < 120_000):
                    raise ValueError(f"{path}: invalid first-frame timing for {key}")
                if row.get("gpu_texture") not in (True, False):
                    raise ValueError(f"{path}: invalid gpu_texture for {key}")
                swaps[key] = row

    if not starts:
        return {"first_frame_status": "NOT_RUN", "reason": "No viewer video_start events",
                "expected_attempts": attempts, "attempts": 0, "samples": []}
    missing = sorted(set(starts) - set(swaps))
    unexpected = sorted(set(swaps) - set(starts))
    if unexpected:
        raise ValueError(f"first-frame events without video_start: {unexpected}")
    native = timing_event == "video_first_present"
    authorization = "authorization_to_first_present_ms" if native else "authorization_to_first_swap_ms"
    click = "click_to_first_present_ms" if native else "click_to_first_swap_ms"
    samples = []
    for key in sorted(swaps, key=lambda item: swaps[item]["monotonic_us"]):
        row = swaps[key]
        samples.append({"session_id": key[0], "attempt_id": key[1],
                        authorization: row[authorization], click: row[click],
                        "gpu_texture": row["gpu_texture"]})
    status = "NOT_RUN"
    p95 = None
    if not missing and len(samples) == attempts:
        p95 = percentile([sample[authorization] for sample in samples])
        # DXGI submission is diagnostic only. Keep the M1 Qt timing gate unchanged.
        if not native:
            status = "PASS" if p95 <= limit_ms else "FAIL"
    return {"first_frame_status": status, "expected_attempts": attempts,
            "attempts": len(starts), "samples": samples, "missing_attempts": missing,
            f"p95_{authorization}": p95, f"max_{authorization}":
            max((sample[authorization] for sample in samples), default=None),
            "limit_ms": limit_ms, "builds": sorted(builds)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", nargs="+", type=Path, help="viewer JSONL trace files")
    parser.add_argument("--attempts", type=int, default=DEFAULT_ATTEMPTS)
    parser.add_argument("--limit-ms", type=float, default=DEFAULT_LIMIT_MS)
    args = parser.parse_args()
    if args.attempts < 1 or args.limit_ms <= 0:
        parser.error("--attempts must be positive and --limit-ms must be greater than zero")
    try:
        report = {"case": "m1_a9_first_frame", "A9": "NOT_RUN"}
        report.update(measure(args.trace, args.attempts, args.limit_ms))
        report["A9"] = report["first_frame_status"]
        print(json.dumps(report, indent=2))
        return {"PASS": 0, "FAIL": 1, "NOT_RUN": 2}[report["first_frame_status"]]
    except (OSError, ValueError) as error:
        print(json.dumps({"case": "m1_a9_first_frame", "A9": "NOT_RUN",
                          "first_frame_status": "NOT_RUN", "reason": str(error)}, indent=2))
        return 2


if __name__ == "__main__":
    sys.exit(main())
