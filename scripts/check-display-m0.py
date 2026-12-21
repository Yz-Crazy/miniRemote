import argparse
import json
from pathlib import Path

from m0_markers import CELLS, TIERS, check_decoded_markers, check_texture_report, decode_marker


def measure(report, samples, capture_fps, decoded_markers=None):
    if not isinstance(report, dict) or report.get("status") != "PASS":
        raise ValueError("Expected a completed M0 D3D11 texture run")
    live = report.get("case") == "m0_nvdec_live"
    replay = report.get("case") == "m0_nvdec_texture"
    if live or replay:
        tier = next((name for name, values in TIERS.items() if values[2] == report.get("target_fps")), None)
        if not tier:
            raise ValueError("Unsupported NVDEC tier")
        check_texture_report(report, live=live, tier=tier)
        if decoded_markers is None:
            raise ValueError("NVDEC replay requires --decoded-markers from the same RTP run")
        check_decoded_markers(decoded_markers)
    elif report.get("case") != "m0_d3d11_texture" or decoded_markers is not None:
        raise ValueError("Unexpected texture source or decoded markers")
    seconds = report.get("requested_seconds")
    if type(seconds) is not int or not 1 <= seconds <= 120 or capture_fps < 240:
        raise ValueError("Expected 1..120 seconds and at least 240 camera frames per second")
    swaps = report.get("swap_frame_id_qpc")
    if not isinstance(swaps, list) or not swaps or any(
            not isinstance(pair, list) or len(pair) != 2 or type(pair[0]) is not int
            or not 0 <= pair[0] < seconds * 120 for pair in swaps):
        raise ValueError("Missing or invalid source frame IDs")
    submitted = {pair[0] for pair in swaps}
    first_seen = []
    for index in range(seconds * capture_fps):
        row = samples.read(CELLS)
        if len(row) != CELLS:
            raise ValueError(f"Incomplete camera sample at frame {index}")
        frame_id = decode_marker(row, index)
        if frame_id not in submitted or (first_seen and frame_id < first_seen[-1][0]):
            raise ValueError(f"Unexpected source ID {frame_id} at camera frame {index}")
        if not first_seen or frame_id != first_seen[-1][0]:
            first_seen.append((frame_id, index))
    if samples.read(1):
        raise ValueError("Camera sample exceeds the requested duration")
    intervals = sorted(current[1] - previous[1] for previous, current in zip(first_seen, first_seen[1:]))
    return {
        "case": "m0_nvdec_live_display" if live else "m0_nvdec_replay_display" if replay else "m0_synthetic_display",
        "capture_fps": capture_fps, "sample_seconds": seconds,
        "unique_displayed_frames": len(first_seen), "display_fps": len(first_seen) / seconds,
        "interval_p95_ms": intervals[(95 * len(intervals) - 1) // 100] * 1000 / capture_fps if intervals else None,
        "first_seen_frame_id_camera_index": first_seen,
    }


def main():
    parser = argparse.ArgumentParser(description="Measure unique displayed M0 fixture IDs from a fixed-rate camera recording")
    parser.add_argument("report", type=Path, help="JSON from remote-m0-texture-probe")
    parser.add_argument("samples", type=Path, help="36x1 gray8 marker samples, one row per camera frame")
    parser.add_argument("--decoded-markers", type=Path, help="decoded-markers.gray from the NVDEC replay run")
    parser.add_argument("--capture-fps", type=int, required=True, help="Real camera capture rate, not slow-motion playback rate")
    args = parser.parse_args()
    try:
        report = json.loads(args.report.read_text(encoding="utf-8-sig"))
        with args.samples.open("rb") as samples:
            markers = args.decoded_markers.read_bytes() if args.decoded_markers else None
            result = measure(report, samples, args.capture_fps, markers)
    except (OSError, ValueError) as error:
        parser.exit(1, f"FAIL: {error}\n")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
