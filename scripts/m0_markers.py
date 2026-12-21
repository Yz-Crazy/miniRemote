FRAME_COUNT = 120
CELLS = 36
TIERS = {
    "1080p120": (1920, 1080, 120, "12M"),
    "1080p60": (1920, 1080, 60, "8M"),
    "720p30": (1280, 720, 30, "3M"),
}


def decode_marker(row, index):
    value = 0
    for cell in range(0, CELLS, 2):
        contrast = row[cell] - row[cell + 1]
        if abs(contrast) < 64 or (cell == 0 and contrast > 0) or (cell == CELLS - 2 and contrast < 0):
            raise ValueError(f"Unreadable marker at frame {index}, cell {cell}")
        if 0 < cell < CELLS - 2:
            value = (value << 1) | (contrast > 0)
    return value


def marker_rows():
    return b"".join(b"\xff\x00" if bit == "1" else b"\x00\xff"
                    for frame in range(FRAME_COUNT) for bit in f"0{frame:016b}1")


def check_decoded_markers(rows):
    if len(rows) != CELLS * FRAME_COUNT:
        raise ValueError("Expected exactly 120 decoded frame markers")
    for frame in range(FRAME_COUNT):
        row = rows[frame * CELLS:(frame + 1) * CELLS]
        if decode_marker(row, frame) != frame:
            raise ValueError(f"Wrong decoded marker at frame {frame}")


def submitted_ids(report, live):
    if "presentation_mode" not in report:
        return list(range(FRAME_COUNT))
    refresh = report.get("screen_hz")
    submitted = report.get("submitted_frame_ids")
    peak = report.get("queue_peak")
    if (not live or report["presentation_mode"] != "latest_per_render"
            or type(refresh) not in (int, float) or not 0 < refresh < report.get("target_fps", 120)
            or not isinstance(submitted, list) or not submitted or submitted[-1] != FRAME_COUNT - 1
            or type(peak) is not int or not 1 <= peak <= 8
            or type(report.get("superseded_frames")) is not int
            or report["superseded_frames"] != FRAME_COUNT - len(submitted)
            or any(type(frame) is not int or not 1 <= frame - previous <= peak
                   for previous, frame in zip([-1] + submitted, submitted))):
        raise ValueError("Invalid low-refresh live presentation batches")
    return submitted


def check_texture_report(report, live=False, tier="1080p120"):
    width, height, fps, _ = TIERS[tier]
    seconds = FRAME_COUNT // fps
    expected = {"case": "m0_nvdec_live" if live else "m0_nvdec_texture",
                "source": "peer_connection" if live else "h264_annex_b", "status": "PASS",
                "backend": "d3d11", "width": width, "height": height, "target_fps": fps,
                "requested_seconds": seconds, "transferred_frames": FRAME_COUNT, "rgba_gpu_copies": FRAME_COUNT}
    if not isinstance(report, dict) or any(report.get(key) != value for key, value in expected.items()):
        raise ValueError(f"Expected a successful {tier} NVDEC texture replay")
    start = report.get("start_qpc")
    frequency = report.get("qpc_frequency")
    swaps = report.get("swap_frame_id_qpc")
    submitted = submitted_ids(report, live)
    if (type(start) is not int or start <= 0 or type(frequency) is not int or frequency <= 0
            or not isinstance(swaps, list) or len(swaps) != len(submitted)):
        raise ValueError("Expected QPC timing and one NVDEC swap per submitted frame")
    previous = start
    in_window = 0
    for frame, swap in zip(submitted, swaps):
        if (not isinstance(swap, list) or len(swap) != 2 or type(swap[0]) is not int
                or swap[0] != frame or type(swap[1]) is not int or swap[1] <= previous):
            raise ValueError(f"Invalid NVDEC texture swap at frame {frame}")
        previous = swap[1]
        if previous - start < frequency * seconds:
            in_window += 1
    if (not in_window or report.get("unique_qt_swaps") != in_window
            or report.get("unique_qt_swap_fps") != in_window / seconds):
        raise ValueError("Inconsistent sampling-window Qt swap count")
    if live:
        first = report.get("first_transfer_qpc")
        last = report.get("last_arrival_qpc")
        stats = report.get("peer_stats")
        received = stats.get("last_receive_qpc") if isinstance(stats, dict) else None
        peak = report.get("queue_peak")
        if (type(first) is not int or type(last) is not int or type(received) is not int
                or not start <= first < received <= last <= previous
                or first > swaps[0][1] or type(peak) is not int or not 1 <= peak <= 8):
            raise ValueError("Expected bounded live delivery overlapping GPU transfer")
    return in_window
