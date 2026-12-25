"""A2 optical measurements from a single fixed-rate camera filming the LED and viewer."""
import json

from m0_markers import CELLS, decode_marker


LIMITS = {"min_display_fps": 57, "max_interval_p95_ms": 25, "max_input_p50_ms": 45,
          "max_input_p95_ms": 75, "min_feedback": 100, "timeout_ms": 1000, "max_failures": 0}
WARMUP, SECONDS, TAIL = 10, 120, 1


def percentile_ms(frames, rank, fps):
    if not frames:
        return None
    return sorted(frames)[(rank * len(frames) - 1) // 100] * 1000 / fps


def fixture_ids(report):
    expected = {"case": "m1_a2_fixture", "status": "PASS", "backend": "d3d11",
                "width": 1920, "height": 1080, "target_fps": 120, "requested_seconds": 150}
    if not isinstance(report, dict) or any(report.get(k) != v for k, v in expected.items()):
        raise ValueError("Expected a completed --a2 desktop fixture")
    swaps = report.get("swap_frame_id_qpc")
    if not isinstance(swaps, list) or not swaps:
        raise ValueError("Missing fixture swaps")
    ids = set()
    last_id, last_tick = -1, 0
    for pair in swaps:
        if (not isinstance(pair, list) or len(pair) != 2 or any(type(v) is not int for v in pair)
                or not last_id < pair[0] < 150 * 120 or pair[1] <= last_tick):
            raise ValueError("Invalid fixture swap sequence")
        last_id, last_tick = pair
        ids.add(last_id)
    return ids


def measure(report, screen, led, fps):
    if type(fps) is not int or fps < 240:
        raise ValueError("Use the actual fixed camera rate of at least 240 fps")
    start, end = WARMUP * fps, (WARMUP + SECONDS) * fps
    count = end + TAIL * fps
    width = CELLS + 2
    if len(screen) != count * width or len(led) != count:
        raise ValueError("Expected 131 seconds of aligned 38-cell screen and one-cell LED samples")
    submitted = fixture_ids(report)
    first_seen, triggers, changes = [], [], []
    previous_id, lit, feedback = -1, False, False
    for index, light in enumerate(led):
        row = screen[index * width:(index + 1) * width]
        frame = decode_marker(row[2:], index)
        if frame not in submitted or frame < previous_id:
            raise ValueError(f"Unknown or reversed frame ID at camera frame {index}")
        if abs(row[0] - row[1]) < 64 or 64 < light < 192:
            raise ValueError(f"Ambiguous feedback or LED at camera frame {index}")
        current = row[0] > row[1]
        if frame == previous_id and current != feedback:
            raise ValueError(f"Feedback changed without a new source frame at {index}")
        if start <= index < end and frame != previous_id:
            first_seen.append((frame, index))
        if light >= 192 and not lit:
            if not start <= index < end:
                raise ValueError("Keep the trigger LED off before and after the measurement window")
            if triggers and index - triggers[-1] <= fps:
                raise ValueError("Separate triggers by more than one second for unambiguous matching")
            triggers.append(index)
        if current != feedback:
            if index < start:
                raise ValueError("Unexpected feedback during warmup")
            changes.append(index)
        previous_id, lit, feedback = frame, light >= 192, current

    # Non-overlapping response windows. Never shift later responses to cover a missed trigger.
    pairs, unexpected = [], []
    cursor = 0
    for trigger in triggers:
        while cursor < len(changes) and changes[cursor] < trigger:
            unexpected.append(changes[cursor])
            cursor += 1
        response = None
        if cursor < len(changes) and changes[cursor] <= trigger + fps:
            response = changes[cursor]
            cursor += 1
        pairs.append((trigger, response))
    unexpected.extend(changes[cursor:])
    delays = [response - trigger for trigger, response in pairs if response is not None]
    intervals = [b[1] - a[1] for a, b in zip(first_seen, first_seen[1:])]
    interval = percentile_ms(intervals, 95, fps)
    median, p95 = (percentile_ms(delays, rank, fps) for rank in (50, 95))
    failures = len(pairs) - len(delays)
    rate = len(first_seen) / SECONDS
    checks = {"display_fps": rate >= LIMITS["min_display_fps"],
              "interval_p95_ms": interval is not None and interval <= LIMITS["max_interval_p95_ms"],
              "input_p50_ms": median is not None and median <= LIMITS["max_input_p50_ms"],
              "input_p95_ms": p95 is not None and p95 <= LIMITS["max_input_p95_ms"],
              "feedback_count": len(delays) >= LIMITS["min_feedback"],
              "failures": failures <= LIMITS["max_failures"]}
    if failures or not checks["display_fps"] or not checks["interval_p95_ms"]:
        status = "FAIL"
    elif unexpected or not checks["feedback_count"]:
        status = "NOT_RUN"
    else:
        status = "PASS" if all(checks.values()) else "FAIL"
    return {"camera_status": status, "checks": checks, "capture_fps": fps,
            "camera_step_ms": 1000 / fps, "unique_frames": len(first_seen), "display_fps": rate,
            "interval_p95_ms": interval, "feedback_count": len(delays), "failures": failures,
            "input_p50_ms": median, "input_p95_ms": p95, "unexpected_feedback": unexpected,
            "first_seen_frame_id_camera_index": first_seen, "trigger_response_camera_indices": pairs}


def analyze_round(directory, fps, screen):
    fixture = json.loads((directory / "fixture.json").read_text(encoding="utf-8-sig"))
    return measure(fixture, screen, (directory / "led.gray").read_bytes(), fps)
