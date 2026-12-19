import argparse
import json
from pathlib import Path
import re
import subprocess


FRAME_COUNT = 120


def run(command, log, stdout):
    with stdout.open("wb") as output, log.open("wb") as errors:
        try:
            subprocess.run(command, stdout=output, stderr=errors, check=True, timeout=120)
        except subprocess.CalledProcessError as error:
            raise ValueError(f"Exit {error.returncode}. See {log}") from error
        except subprocess.TimeoutExpired as error:
            raise ValueError(f"Timed out after {error.timeout} seconds. See {log}") from error


def frame_hashes(ffmpeg, source, run_dir, fps=120, nvidia=False, dimensions="1920x1080"):
    output = run_dir / f"{source.stem}.framehash"
    if nvidia:
        decode = ["-hwaccel", "cuda", "-hwaccel_device", "0", "-hwaccel_output_format", "cuda"]
        pixels = ["-vf", "hwdownload,format=nv12", "-pix_fmt", "nv12", "-threads:v", "1"]
    else:
        decode = []
        pixels = ["-pix_fmt", "yuv420p"]
    run([ffmpeg, "-hide_banner", "-v", "verbose" if nvidia else "error", "-xerror", "-err_detect", "explode",
         *decode, "-f", "h264", "-framerate", str(fps), "-i", str(source), "-map", "0:v:0",
         *pixels, "-fps_mode", "passthrough", "-f", "framehash", "-hash", "sha256", "-"],
        run_dir / f"{source.stem}-decode.log", output)
    lines = output.read_text(encoding="ascii").splitlines()
    if f"#dimensions 0: {dimensions}" not in lines or "#hash: SHA256" not in lines:
        raise ValueError(f"Expected {dimensions} SHA-256 output in {output}")
    hashes = [line.rsplit(",", 1)[-1].strip() for line in lines if line and not line.startswith("#")]
    if any(not re.fullmatch(r"[0-9a-f]{64}", digest) for digest in hashes):
        raise ValueError(f"Invalid frame SHA-256 in {output}")
    return hashes


def check_headers(ffmpeg, source, run_dir, name="trace-headers"):
    log = run_dir / f"{name}.log"
    run([ffmpeg, "-hide_banner", "-v", "info", "-xerror", "-f", "h264", "-i", str(source),
         "-map", "0:v:0", "-c:v", "copy", "-bsf:v", "trace_headers", "-f", "null", "-"],
        log, run_dir / f"{name}.stdout")
    headers = log.read_text(encoding="utf-8", errors="replace")
    if set(re.findall(r"\bprofile_idc\s+[01]+\s*=\s*(\d+)", headers)) != {"100"}:
        raise ValueError(f"Expected H.264 High profile in {log}")
    if set(re.findall(r"\blevel_idc\s+[01]+\s*=\s*(\d+)", headers)) != {"51"}:
        raise ValueError(f"Expected H.264 Level 5.1 in {log}")
    slices = re.findall(r"\bslice_type\s+[01]+\s*=\s*(\d+)", headers)
    if not slices or any(int(value) not in (0, 2, 5, 7) for value in slices):
        raise ValueError(f"Expected only I and P slices in {log}")


def check_timestamps(stats):
    sequences = []
    for key in ("sent_rtp_timestamps", "received_rtp_timestamps"):
        timestamps = stats.get(key)
        if (not isinstance(timestamps, list) or len(timestamps) != FRAME_COUNT
                or any(type(value) is not int or not 0 <= value < 2**32 for value in timestamps)):
            raise ValueError(f"Expected {FRAME_COUNT} unsigned 32-bit values in {key}")
        intervals = [(current - previous) % 2**32 for previous, current in zip(timestamps, timestamps[1:])]
        if any(not 0 < delta < 2**31 for delta in intervals):
            raise ValueError(f"Repeated or out-of-order frame in {key}")
        sequences.append(intervals)
    if sequences[0] != sequences[1]:
        raise ValueError("RTP timestamp intervals changed in transit")
    return (FRAME_COUNT - 1) * 90000 / sum(sequences[0])


def check_peer_stats(stats, received_bytes, continuous):
    if (not isinstance(stats, dict) or stats.get("profile_level_id") != "640033"
            or any(type(stats.get(key)) is not int for key in (
                "packetization_mode", "level_asymmetry_allowed", "payload_type", "srtp_cipher_suite", "received_bytes"))
            or stats["packetization_mode"] != 1 or stats["level_asymmetry_allowed"] != 1
            or not 0 <= stats["payload_type"] <= 127 or stats["srtp_cipher_suite"] <= 0
            or not stats["received_bytes"] == received_bytes > 0):
        raise ValueError(f"Unexpected PeerConnection statistics: {stats}")
    return check_timestamps(stats) if continuous else None


def run_peer(probe, source, received, run_dir, continuous=False):
    probe_output = run_dir / "peer-stats.json"
    options = ["--stream"] if continuous else []
    run([str(probe), *options, str(source), str(received)], run_dir / "peer-probe.log", probe_output)
    stats = json.loads(probe_output.read_text(encoding="ascii"))
    return check_peer_stats(stats, received.stat().st_size, continuous)


def check_texture_report(report):
    expected = {"case": "m0_nvdec_texture", "source": "h264_annex_b", "status": "PASS",
                "backend": "d3d11", "width": 1920, "height": 1080, "target_fps": 120,
                "requested_seconds": 1, "transferred_frames": FRAME_COUNT, "rgba_gpu_copies": FRAME_COUNT}
    if not isinstance(report, dict) or any(report.get(key) != value for key, value in expected.items()):
        raise ValueError("Expected a successful 1080p120 NVDEC texture replay")
    start = report.get("start_qpc")
    frequency = report.get("qpc_frequency")
    swaps = report.get("swap_frame_id_qpc")
    if (type(start) is not int or start <= 0 or type(frequency) is not int or frequency <= 0
            or not isinstance(swaps, list) or len(swaps) != FRAME_COUNT):
        raise ValueError("Expected QPC timing and 120 NVDEC texture swaps")
    previous = start
    in_window = 0
    for frame, swap in enumerate(swaps):
        if (not isinstance(swap, list) or len(swap) != 2 or type(swap[0]) is not int
                or swap[0] != frame or type(swap[1]) is not int or swap[1] <= previous):
            raise ValueError(f"Invalid NVDEC texture swap at frame {frame}")
        previous = swap[1]
        if previous - start < frequency:
            in_window += 1
    if (not in_window or report.get("unique_qt_swaps") != in_window
            or report.get("unique_qt_swap_fps") != in_window):
        raise ValueError("Inconsistent first-second Qt swap count")
    return in_window


def check(probe, ffmpeg, run_dir, nvidia=False, peer_stream=False, texture_probe=None):
    run_dir.mkdir(parents=True)
    source = run_dir / "high51-1080p120.h264"
    received = run_dir / "reconstructed.h264"
    if nvidia:
        encoder = ["-c:v", "h264_nvenc", "-gpu", "0", "-preset", "p4", "-tune", "ull", "-rc", "cbr",
                   "-zerolatency", "1", "-rc-lookahead", "0", "-pix_fmt", "nv12",
                   "-bsf:v", "h264_metadata=aud=insert"]
    else:
        encoder = ["-c:v", "libx264", "-preset", "veryfast", "-tune", "zerolatency", "-pix_fmt", "yuv420p",
                   "-x264-params", "aud=1:repeat-headers=1"]
    run([ffmpeg, "-hide_banner", "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=120",
         "-frames:v", str(FRAME_COUNT), "-an", *encoder, "-profile:v", "high", "-level:v", "5.1",
         "-bf", "0", "-g", "120", "-b:v", "12M", "-maxrate", "12M", "-bufsize", "12M",
         "-f", "h264", str(source)],
        run_dir / "encode.log", run_dir / "encode.stdout")
    if nvidia or peer_stream:
        check_headers(ffmpeg, source, run_dir)
    if peer_stream:
        cadence = run_peer(probe, source, received, run_dir, continuous=True)
        print(f"RTP timestamp cadence: {cadence:.2f} fps (not display fps)")
        check_headers(ffmpeg, received, run_dir, "received-trace-headers")
    else:
        probe_output = run_dir / "rtp-stats.json"
        run([str(probe), str(source), str(received)], run_dir / "rtp-probe.log", probe_output)
        stats = json.loads(probe_output.read_text(encoding="ascii"))
        if (stats["frames"] != FRAME_COUNT or stats["packets"] <= FRAME_COUNT
                or stats["fu_a_packets"] <= 0 or stats["stap_a_packets"] <= 0
                or not 0 < stats["max_payload_bytes"] <= 1200):
            raise ValueError(f"Unexpected RTP statistics: {stats}")
    before = frame_hashes(ffmpeg, source, run_dir, nvidia=nvidia)
    after = frame_hashes(ffmpeg, received, run_dir, nvidia=nvidia)
    if len(before) != FRAME_COUNT or len(after) != FRAME_COUNT:
        raise ValueError(f"Expected {FRAME_COUNT} decoded frames per stream, got {len(before)} and {len(after)}")
    for frame, (original, reconstructed) in enumerate(zip(before, after), start=1):
        if original != reconstructed:
            raise ValueError(f"Decoded SHA-256 differs at frame {frame}")
    if peer_stream or texture_probe:
        metrics = {"target_fps": 120, "matching_decoded_frames": len(after)}
        if peer_stream:
            metrics["rtp_timestamp_fps"] = cadence
        if texture_probe:
            if not peer_stream:
                check_headers(ffmpeg, received, run_dir, "received-trace-headers")
            output = run_dir / "nvdec-texture.json"
            run([str(texture_probe), "--h264", str(received)], run_dir / "nvdec-stderr.log", output)
            metrics["unique_qt_swaps"] = check_texture_report(json.loads(output.read_bytes()))
            print(f"NVDEC replay: {metrics['unique_qt_swaps']} first-second Qt swaps (not display fps)")
        (run_dir / "metrics.json").write_text(json.dumps(metrics, indent=2) + "\n", encoding="ascii")


def check_peer_connection(probe, ffmpeg, run_dir):
    run_dir.mkdir(parents=True)
    source = run_dir / "single-idr-high51.h264"
    received = run_dir / "received.h264"
    run([ffmpeg, "-hide_banner", "-f", "lavfi", "-i", "testsrc2=size=320x240:rate=10",
         "-frames:v", "1", "-an", "-c:v", "libx264", "-threads", "1", "-tune", "zerolatency",
         "-profile:v", "high", "-level:v", "5.1", "-pix_fmt", "yuv420p", "-crf", "24",
         "-x264-params", "aud=1:repeat-headers=1:slices=1", "-f", "h264", str(source)],
        run_dir / "encode.log", run_dir / "encode.stdout")
    run_peer(probe, source, received, run_dir)
    before = frame_hashes(ffmpeg, source, run_dir, fps=10, dimensions="320x240")
    after = frame_hashes(ffmpeg, received, run_dir, fps=10, dimensions="320x240")
    if len(before) != 1 or len(after) != 1:
        raise ValueError(f"Expected one decoded frame per stream, got {len(before)} and {len(after)}")
    if before != after:
        raise ValueError("Decoded SHA-256 differs at frame 1")


def main():
    parser = argparse.ArgumentParser(description="Verify M0 H.264 RTP with a synthetic stream")
    parser.add_argument("probe", type=Path, help="Path to the built RTP or PeerConnection probe")
    parser.add_argument("run_dir", type=Path, help="New directory for logs and bitstreams")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable with the requested codecs and filters")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--peer-connection", action="store_true",
                      help="Run the PeerConnection probe with a single 320x240 High 5.1 keyframe")
    mode.add_argument("--peer-stream", action="store_true",
                      help="Run the PeerConnection probe with 120 High 5.1 frames at 1080p120")
    parser.add_argument("--nvidia", action="store_true",
                        help="Use NVENC and CUDA NVDEC on device 0 for 1080p120 modes")
    parser.add_argument("--texture-probe", type=Path,
                        help="Replay the verified NVIDIA stream with remote-m0-texture-probe on a visible desktop")
    args = parser.parse_args()
    if args.texture_probe and not args.nvidia:
        parser.error("--texture-probe requires --nvidia")
    if args.peer_connection and args.nvidia:
        parser.error("Use --peer-stream for the 1080p120 NVIDIA PeerConnection probe")
    try:
        probe = args.probe.resolve(strict=True)
        run_dir = args.run_dir.resolve()
        if args.peer_connection:
            check_peer_connection(probe, args.ffmpeg, run_dir)
        else:
            texture = args.texture_probe.resolve(strict=True) if args.texture_probe else None
            check(probe, args.ffmpeg, run_dir, nvidia=args.nvidia, peer_stream=args.peer_stream, texture_probe=texture)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"FAIL: {error}\n")
    expected_frames = 1 if args.peer_connection else FRAME_COUNT
    decoder = "NVDEC " if args.nvidia else ""
    print(f"PASS: {expected_frames} {decoder}decoded frame hashes match; evidence in {args.run_dir}")


if __name__ == "__main__":
    main()
