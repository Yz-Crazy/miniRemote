import argparse
import json
import math
from pathlib import Path


KEYBOARD = ["shift_down", "forward_down", "forward_up", "shift_up"]
MOUSE = ["right_down"] + ["move_right"] * 10 + ["right_up"]


def read_case(directory, name, expected_exit):
    report = json.loads((directory / f"{name}.json").read_bytes())
    stem = "dxgi" if name == "dxgi-capture" else name
    code = (directory / f"{stem}-exit-code.txt").read_text(encoding="utf-8-sig").strip()
    if code != str(expected_exit) or not isinstance(report, dict):
        raise ValueError(f"{name}: expected a JSON object and exit {expected_exit}, got exit {code}")
    return report


def positive_int(value):
    return type(value) is int and 0 < value < 2**63


def capture_metrics(report):
    texture = report.get("texture")
    source = report.get("source")
    if (report.get("case") != "m0_dxgi_capture" or report.get("status") != "PASS"
            or not isinstance(texture, dict) or not isinstance(source, dict)
            or not all(positive_int(texture.get(key)) for key in ("width", "height", "dxgi_format"))
            or not all(isinstance(source.get(key), str) and source[key].strip() for key in ("display", "adapter"))):
        raise ValueError("dxgi-capture: expected a successful capture with display, adapter and texture")
    frames = report.get("desktop_frames")
    elapsed = report.get("elapsed_seconds")
    requested = report.get("requested_seconds")
    fps = report.get("desktop_capture_fps")
    if (not positive_int(frames) or not positive_int(requested) or requested > 120
            or type(elapsed) not in (float, int) or not requested <= elapsed < 2**63
            or type(fps) not in (float, int) or not 0 < fps < 2**63 or not math.isclose(fps, frames / elapsed)):
        raise ValueError("dxgi-capture: invalid sampling duration, frame count or capture rate")
    frequency = report.get("qpc_frequency")
    samples = report.get("desktop_acquired_qpc_accumulated")
    if (not positive_int(frequency) or not isinstance(samples, list) or len(samples) != frames
            or any(not isinstance(row, list) or len(row) != 2
                   or not all(positive_int(value) for value in row) for row in samples)):
        raise ValueError("dxgi-capture: expected one acquisition timestamp and update count per desktop frame")
    additional = report.get("additional_accumulated_updates")
    if type(additional) is not int or additional != sum(count - 1 for _, count in samples):
        raise ValueError("dxgi-capture: inconsistent accumulated update count")
    intervals = sorted(current[0] - previous[0] for previous, current in zip(samples, samples[1:]))
    if intervals and (intervals[0] <= 0 or samples[-1][0] - samples[0][0] > elapsed * frequency):
        raise ValueError("dxgi-capture: acquisition times out of order or outside sample duration")
    return {
        "desktop_frames": frames, "desktop_capture_fps": frames / elapsed,
        "additional_accumulated_updates": additional,
        "capture_interval_p95_ms": intervals[(95 * len(intervals) - 1) // 100] * 1000 / frequency if intervals else None,
        "capture_interval_max_ms": intervals[-1] * 1000 / frequency if intervals else None,
    }


def check_input(name, report):
    scenario = report.get("scenario")
    events = report.get("accepted_sequence")
    count = report.get("accepted_events")
    if (report.get("scope") != "sendinput_sequence" or scenario not in ("keyboard", "mouse")
            or report.get("game_response_status") != "NOT_RUN"
            or not isinstance(events, list) or type(count) is not int or count != len(events)):
        raise ValueError(f"{name}: missing or inconsistent SendInput sequence")
    reason = report.get("reason")
    status = report.get("status")
    if name == "wrong-title":
        if status != "NOT_RUN" or reason != "foreground_title_mismatch" or events:
            raise ValueError("wrong-title: expected a rejected target without input")
        return
    for key in ("rejected_events", "release_failures", "unreleased_controls"):
        if type(report.get(key)) is not int or report[key] != 0:
            raise ValueError(f"{name}: expected {key}=0")
    if name == "interrupted":
        if status != "NOT_RUN" or reason not in ("foreground_changed", "cancelled"):
            raise ValueError("interrupted: expected focus loss or cancellation while held")
        if scenario == "keyboard":
            valid = events in (KEYBOARD, ["shift_down", "shift_up"])
        else:
            valid = 2 <= count < len(MOUSE) and events == MOUSE[:count - 1] + ["right_up"]
        if not valid:
            raise ValueError("interrupted: expected a held control and matching releases")
    elif (scenario != name or status != "PASS" or reason != "sequence_accepted"
          or events != (KEYBOARD if name == "keyboard" else MOUSE)):
        raise ValueError(f"{name}: incorrect input order or incomplete sequence")


def check_invalid_display(capture_dir):
    invalid = read_case(capture_dir, "dxgi-invalid-display", 1)
    if (invalid.get("case") != "m0_dxgi_capture" or invalid.get("status") != "FAIL"
            or invalid.get("operation") != "find_display" or invalid.get("hresult") != "0x887a0002"):
        raise ValueError("dxgi-invalid-display: expected find_display / 0x887a0002")


def verify(capture_dir, input_dir):
    metrics = capture_metrics(read_case(capture_dir, "dxgi-capture", 0))
    check_invalid_display(capture_dir)
    for name, code in (("keyboard", 0), ("mouse", 0), ("wrong-title", 2), ("interrupted", 2)):
        check_input(name, read_case(input_dir, name, code))
    return {"case": "m0_game_probes", "probe_status": "PASS", "game_response_status": "NOT_RUN", **metrics}


def main():
    parser = argparse.ArgumentParser(description="Verify M0 DXGI and SendInput reports without running probes")
    parser.add_argument("capture_dir", type=Path)
    parser.add_argument("input_dir", type=Path)
    args = parser.parse_args()
    try:
        result = verify(args.capture_dir, args.input_dir)
    except FileNotFoundError as error:
        parser.exit(2, f"NOT_RUN: {error}\n")
    except (OSError, ValueError) as error:
        parser.exit(1, f"FAIL: {error}\n")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
