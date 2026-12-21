import argparse
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import time

from m0_markers import CELLS, FRAME_COUNT, TIERS, check_decoded_markers, check_texture_report, marker_rows, submitted_ids


def run(command, log, stdout, timeout=120):
    try:
        with stdout.open("wb") as output, log.open("wb") as errors:
            subprocess.run(command, stdout=output, stderr=errors, check=True, timeout=timeout)
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        reason = (f"Exit {error.returncode}" if isinstance(error, subprocess.CalledProcessError)
                  else f"Timed out after {error.timeout} seconds")
        message = f"{reason}. See {log}"
        try:
            with log.open("rb") as stream:
                stream.seek(max(0, log.stat().st_size - 4096))
                tail = stream.read(4096).decode("utf-8", errors="replace").strip()
            if tail:
                message += f"\n{tail}"
        except OSError:
            pass  # Preserve the original failure if the log is unavailable.
        raise ValueError(message) from error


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


def peer_timing_metrics(stats, pipe=False, texture=None):
    frequency = stats.get("qpc_frequency")
    if type(frequency) is not int or not 0 < frequency < 2**63:
        raise ValueError("Missing or invalid PeerConnection QPC frequency")

    def series(report, key, batched=False):
        ticks = report.get(key)
        if (not isinstance(ticks, list) or len(ticks) != FRAME_COUNT
                or any(type(value) is not int or not 0 < value < 2**63 for value in ticks)
                or any(end < start or (not batched and end == start) for start, end in zip(ticks, ticks[1:]))):
            raise ValueError(f"Invalid timings in {key}")
        return ticks

    timings = {}

    def stage(name, starts, ends):
        durations = sorted(end - start for start, end in zip(starts, ends))
        if durations[0] < 0:
            raise ValueError(f"Out-of-order timestamps in {name}")
        timings[name] = {label: durations[(percent * len(durations) - 1) // 100] * 1000 / frequency
                         for label, percent in (("p50", 50), ("p95", 95), ("max", 100))}

    sent = series(stats, "send_qpc")
    received = series(stats, "receive_qpc")
    stage("send_interval", sent[:-1], sent[1:])
    stage("receive_interval", received[:-1], received[1:])
    stage("rtc_loopback", sent, received)
    if pipe or texture is not None:
        arrivals = series(stats, "pipe_qpc", batched=True)
        if (stats.get("first_pipe_frame_qpc") != arrivals[0] or stats.get("last_receive_qpc") != received[-1]
                or arrivals[0] >= received[-1]):
            raise ValueError("Inconsistent live pipe overlap")
        stage("receive_to_pipe", received, arrivals)
    if texture is not None:
        starts = series(texture, "decode_start_qpc")
        transfers = series(texture, "transfer_qpc")
        submitted = submitted_ids(texture, live=True)
        rows = texture["swap_frame_id_qpc"]
        if [row[0] for row in rows] != submitted:
            raise ValueError("Wrong source IDs in live texture swaps")
        swaps = [row[1] for row in rows]
        if (texture["qpc_frequency"] != frequency or texture["start_qpc"] != arrivals[0]
                or texture["last_arrival_qpc"] != arrivals[-1] or texture["first_transfer_qpc"] != transfers[0]
                or any(start < previous for start, previous in zip(starts[1:], transfers))
                or any(starts[frame + 1] < tick for frame, tick in rows[:-1])):
            raise ValueError("Inconsistent live texture timeline")
        if "presentation_mode" in texture:
            for previous, frame in zip([-1] + submitted, submitted):
                if arrivals[frame] > starts[previous + 1]:
                    raise ValueError("Frame arrived after the render batch began")
        stage("pipe_to_decode", arrivals, starts)
        stage("decode_and_transfer", starts, transfers)
        stage("transfer_to_swap", [transfers[frame] for frame in submitted], swaps)
        stage("send_to_swap", [sent[frame] for frame in submitted], swaps)
        for key, ticks in (("decode_and_transfer_ms", sum(transfers) - sum(starts)),
                           ("last_transfer_ms", transfers[-1] - arrivals[0])):
            reported = texture.get(key)
            if (type(reported) not in (float, int) or not 0 < reported < 2**71
                    or not math.isclose(reported, ticks * 1000 / frequency)):
                raise ValueError(f"Inconsistent {key} in live texture report")
    return timings


def check_sender(stats, tier):
    width, height, fps, _ = TIERS[tier]
    expected = {"sender_width": width, "sender_height": height, "sender_max_framerate": fps,
                "scale_resolution_down_by": 1, "degradation_preference": "maintain_framerate_and_resolution"}
    if any(stats.get(key) != value or isinstance(stats.get(key), bool) for key, value in expected.items()):
        raise ValueError(f"Sender configuration does not match {tier}")
    return expected


def run_peer(probe, source, received, run_dir, continuous=False, pipe_probe=None, incremental=False, tier="1080p120"):
    probe_output = run_dir / "peer-stats.json"
    if not incremental:
        options = ["--tier", tier] if continuous else []
        command = ([str(pipe_probe), *options, str(probe)] if pipe_probe else
                   [str(probe), *options, *(["--stream"] if continuous else [])])
        run([*command, str(source), str(received)], run_dir / "peer-probe.log", probe_output)
    stats = json.loads(probe_output.read_bytes())
    cadence = check_peer_stats(stats, received.stat().st_size, continuous)
    if pipe_probe and stats.get("matching_pipe_frames") != FRAME_COUNT:
        raise ValueError("Expected 120 live pipe frames matching the received stream")
    if incremental:
        check_encoding_overlap(stats)
    return cadence, stats


def check_received_markers(ffmpeg, received, run_dir, width=1920, height=1080):
    cell = width // (CELLS + 4)
    output = run_dir / "decoded-markers.gray"
    run([ffmpeg, "-hide_banner", "-v", "error", "-xerror", "-f", "h264", "-i", str(received),
         "-vf", f"crop={cell * CELLS}:16:{2 * cell}:{height // 2 - 8},scale={CELLS}:1:flags=area,format=gray",
         "-fps_mode", "passthrough", "-f", "rawvideo", "-"], run_dir / "decode-markers.log", output)
    check_decoded_markers(output.read_bytes())


def decode_metrics(report):
    if (not isinstance(report, dict) or report.get("case") != "m0_nvdec_decode_only"
            or report.get("status") != "PASS" or report.get("decoded_frames") != FRAME_COUNT
            or not isinstance(report.get("adapter"), str) or not report["adapter"].strip()):
        raise ValueError("Expected 120 completed NVDEC frames and an adapter")
    ticks = report.get("decode_qpc")
    frequency = report.get("qpc_frequency")
    if (type(frequency) is not int or not 0 < frequency < 2**63
            or not isinstance(ticks, list) or len(ticks) != FRAME_COUNT + 1
            or any(type(value) is not int or not 0 <= value < 2**63 for value in ticks)):
        raise ValueError("Invalid NVDEC timing samples")
    intervals = [end - start for start, end in zip(ticks, ticks[1:])]
    if min(intervals) <= 0:
        raise ValueError("NVDEC timestamps must increase")
    fps = FRAME_COUNT * frequency / (ticks[-1] - ticks[0])
    reported = report.get("decode_fps")
    if type(reported) not in (float, int) or not 0 < reported < 2**71 or not math.isclose(reported, fps):
        raise ValueError("NVDEC throughput does not match the raw timing samples")
    return {"decode_adapter": report["adapter"], "decode_fps": fps,
            "decode_elapsed_ms": (ticks[-1] - ticks[0]) * 1000 / frequency,
            "decode_first_frame_ms": intervals[0] * 1000 / frequency,
            "decode_p95_ms": sorted(intervals)[(95 * FRAME_COUNT - 1) // 100] * 1000 / frequency}


def assemble_source(directory, source):
    expected = {f"{index}.h264" for index in range(FRAME_COUNT)}
    if {path.name for path in directory.iterdir()} != expected:
        raise ValueError("Expected exactly 120 published access units")
    stream = bytearray()
    for index in range(FRAME_COUNT):
        with (directory / f"{index}.h264").open("rb") as unit:
            data = unit.read(2 * 1024 * 1024 + 1)
        if not 0 < len(data) <= 2 * 1024 * 1024 or len(stream) + len(data) > 8 * 1024 * 1024:
            raise ValueError(f"Invalid encoded size at frame {index}")
        stream.extend(data)
    source.write_bytes(stream)


def check_encoding_overlap(stats):
    if not isinstance(stats, dict) or stats.get("first_receive_before_final_source") is not True:
        raise ValueError("Missing evidence of overlapping encoding and reception")
    times = [stats.get(key) for key in ("first_source_read_us", "first_forward_check_us", "last_source_read_us")]
    if any(type(value) is not int for value in times) or not 0 < times[0] < times[1] < times[2]:
        raise ValueError("Invalid source and forwarding times")


def encode_live(command, peer, directory, log, output):
    if directory.exists():
        raise ValueError("Expected a new live source directory")
    with output.open("wb") as stats, log.open("wb") as errors:
        with subprocess.Popen(peer, stdout=stats, stderr=errors) as process:
            try:
                deadline = time.monotonic() + 30
                while not directory.is_dir():
                    if process.poll() is not None:
                        raise ValueError(f"Peer exited before encoding (exit {process.returncode}). See {log}")
                    if time.monotonic() >= deadline:
                        raise ValueError(f"Peer did not request frames within 30 seconds. See {log}")
                    time.sleep(0.005)
                run([*command, "-f", "image2", "-start_number", "0", "-atomic_writing", "1",
                     str(directory / "%d.h264")], directory.parent / "encode.log", directory.parent / "encode.stdout",
                    timeout=15)
                if process.wait(timeout=30):
                    raise ValueError(f"Peer exit {process.returncode}. See {log}")
            except subprocess.TimeoutExpired as error:
                raise ValueError(f"Peer did not finish within 30 seconds. See {log}") from error
            finally:
                if process.poll() is None:
                    process.kill()


def check(probe, ffmpeg, run_dir, nvidia=False, peer_stream=False, texture_probe=None, live=False, pipe_probe=None,
          incremental=False, tier="1080p120"):
    width, height, fps, bitrate = TIERS[tier]
    dimensions = f"{width}x{height}"
    cell = width // (CELLS + 4)
    options = ["--tier", tier]
    run_dir.mkdir(parents=True)
    source = run_dir / f"high51-{tier}.h264"
    received = run_dir / "reconstructed.h264"
    markers = run_dir / "source-markers.gray"
    markers.write_bytes(marker_rows())
    if nvidia:
        encoder = ["-c:v", "h264_nvenc", "-gpu", "0", "-preset", "p4", "-tune", "ull", "-rc", "cbr",
                   "-zerolatency", "1", "-rc-lookahead", "0", "-pix_fmt", "nv12",
                   "-bsf:v", "h264_metadata=aud=insert"]
    else:
        encoder = ["-c:v", "libx264", "-preset", "veryfast", "-tune", "zerolatency", "-pix_fmt", "yuv420p",
                   "-x264-params", "aud=1:repeat-headers=1"]
    command = [
        ffmpeg, "-hide_banner", *(["-re"] if incremental else []),
        "-f", "lavfi", "-i", f"testsrc2=size={dimensions}:rate={fps}",
        "-f", "rawvideo", "-pixel_format", "gray", "-video_size", f"{CELLS}x1",
        "-framerate", str(fps), "-i", str(markers),
        "-filter_complex", f"[1:v]scale={cell * CELLS}:{4 * cell}:flags=neighbor[bar];"
                           f"[0:v][bar]overlay={2 * cell}:{height // 2 - 2 * cell}:shortest=1",
        "-frames:v", str(FRAME_COUNT), "-an", *encoder, "-profile:v", "high", "-level:v", "5.1",
        "-bf", "0", "-g", "120", "-b:v", bitrate, "-maxrate", bitrate, "-bufsize", bitrate,
    ]
    if incremental:
        directory = run_dir / "encoded-frames"
        if live:
            peer = [str(probe), *options, "--encode-live", str(directory), "--live", str(received)]
        else:
            peer = [str(pipe_probe), *options, "--encode-live", str(probe), str(directory), str(received)]
        encode_live(command, peer, directory, run_dir / ("live-stderr.log" if live else "peer-probe.log"),
                    run_dir / ("nvdec-live.json" if live else "peer-stats.json"))
        assemble_source(directory, source)
    else:
        run([*command, "-f", "h264", str(source)], run_dir / "encode.log", run_dir / "encode.stdout")
    if nvidia or peer_stream:
        check_headers(ffmpeg, source, run_dir)
    if peer_stream or live:
        if live:
            output = run_dir / "nvdec-live.json"
            if not incremental:
                run([str(probe), *options, "--h264", str(source), "--live", str(received)], run_dir / "live-stderr.log", output)
            report = json.loads(output.read_bytes())
            swaps = check_texture_report(report, live=True, tier=tier)
            stats = report["peer_stats"]
            cadence = check_peer_stats(stats, received.stat().st_size, continuous=True)
            if incremental:
                check_encoding_overlap(stats)
        else:
            cadence, stats = run_peer(probe, source, received, run_dir, continuous=True, pipe_probe=pipe_probe,
                                      incremental=incremental, tier=tier)
        sender = check_sender(stats, tier)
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
    before = frame_hashes(ffmpeg, source, run_dir, fps, nvidia, dimensions)
    after = frame_hashes(ffmpeg, received, run_dir, fps, nvidia, dimensions)
    if len(before) != FRAME_COUNT or len(after) != FRAME_COUNT:
        raise ValueError(f"Expected {FRAME_COUNT} decoded frames per stream, got {len(before)} and {len(after)}")
    for frame, (original, reconstructed) in enumerate(zip(before, after), start=1):
        if original != reconstructed:
            raise ValueError(f"Decoded SHA-256 differs at frame {frame}")
    check_received_markers(ffmpeg, received, run_dir, width, height)
    if peer_stream or texture_probe or live:
        metrics = {"tier": tier, "target_fps": fps, "sample_seconds": FRAME_COUNT // fps, "matching_decoded_frames": len(after)}
        if incremental:
            metrics.update(encoder="h264_nvenc" if nvidia else "libx264", first_receive_before_final_source=True)
        if peer_stream or live:
            metrics["sender"] = sender
            metrics["rtp_timestamp_fps"] = cadence
            if live or sys.platform == "win32" or "qpc_frequency" in stats:
                metrics["peer_timing_ms"] = peer_timing_metrics(stats, pipe=bool(pipe_probe),
                                                               texture=report if live else None)
        if live:
            metrics["unique_qt_swaps"] = swaps
            metrics["queue_peak"] = report["queue_peak"]
            if "presentation_mode" in report:
                metrics.update(presentation_mode=report["presentation_mode"],
                               superseded_frames=report["superseded_frames"],
                               swap_samples=len(report["submitted_frame_ids"]))
                print(f"Low-refresh compatibility: {metrics['superseded_frames']} frames superseded before Qt")
            print(f"Live PeerConnection: {swaps} in-window Qt swaps (not display fps)")
        if texture_probe:
            if not peer_stream:
                check_headers(ffmpeg, received, run_dir, "received-trace-headers")
            output = run_dir / "nvdec-texture.json"
            run([str(texture_probe), *options, "--h264", str(received)], run_dir / "nvdec-stderr.log", output)
            metrics["unique_qt_swaps"] = check_texture_report(json.loads(output.read_bytes()), tier=tier)
            print(f"NVDEC replay: {metrics['unique_qt_swaps']} in-window Qt swaps (not display fps)")
        if live or texture_probe:
            decoder = probe if live else texture_probe
            output = run_dir / "nvdec-decode-only.json"
            run([str(decoder), *options, "--h264", str(received), "--decode-only"], run_dir / "nvdec-decode-only.log", output)
            metrics.update(decode_metrics(json.loads(output.read_bytes())))
            print(f"Unpaced NVDEC: {metrics['decode_fps']:.2f} fps on {metrics['decode_adapter']}")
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
    parser.add_argument("probe", type=Path, help="RTP or PeerConnection probe, or the texture probe for --live")
    parser.add_argument("run_dir", type=Path, help="New directory for logs and bitstreams")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable with the requested codecs and filters")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--peer-connection", action="store_true",
                      help="Run the PeerConnection probe with a single 320x240 High 5.1 keyframe")
    mode.add_argument("--peer-stream", action="store_true",
                      help="Run the PeerConnection probe with 120 High 5.1 frames at the selected tier")
    mode.add_argument("--live", action="store_true",
                      help="Use the texture probe as the entry point for live PeerConnection NVDEC display")
    parser.add_argument("--nvidia", action="store_true",
                        help="Use NVENC and CUDA NVDEC on device 0 for stream modes")
    parser.add_argument("--texture-probe", type=Path,
                        help="Replay the verified NVIDIA stream with remote-m0-texture-probe on a visible desktop")
    parser.add_argument("--pipe-probe", type=Path,
                        help="Use the Qt live pipe verifier with --peer-stream (no GPU required)")
    parser.add_argument("--encode-live", action="store_true",
                        help="Publish paced access units while the connected peer is running")
    parser.add_argument("--tier", choices=TIERS, default="1080p120")
    args = parser.parse_args()
    if args.tier != "1080p120" and not (args.live or args.peer_stream):
        parser.error("Additional tiers require --live or --peer-stream")
    if args.encode_live and not (args.live or (args.peer_stream and args.pipe_probe)):
        parser.error("--encode-live requires --live or --peer-stream with --pipe-probe")
    if args.pipe_probe and not args.peer_stream:
        parser.error("--pipe-probe requires --peer-stream")
    if args.live and (not args.nvidia or args.texture_probe):
        parser.error("--live requires --nvidia and the texture probe as the positional executable")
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
            pipe = args.pipe_probe.resolve(strict=True) if args.pipe_probe else None
            check(probe, args.ffmpeg, run_dir, nvidia=args.nvidia, peer_stream=args.peer_stream,
                  texture_probe=texture, live=args.live, pipe_probe=pipe, incremental=args.encode_live, tier=args.tier)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"FAIL: {error}\n")
    expected_frames = 1 if args.peer_connection else FRAME_COUNT
    decoder = "NVDEC " if args.nvidia else ""
    print(f"PASS: {expected_frames} {decoder}decoded frame hashes match; evidence in {args.run_dir}")


if __name__ == "__main__":
    main()
