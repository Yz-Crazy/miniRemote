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


def frame_hashes(ffmpeg, source, run_dir, fps=120, nvidia=False):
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
    if nvidia and "#dimensions 0: 1920x1080" not in lines:
        raise ValueError(f"Expected 1920x1080 NVDEC output in {output}")
    return [line.rsplit(",", 1)[-1].strip() for line in lines if line and not line.startswith("#")]


def check_nvidia_headers(ffmpeg, source, run_dir):
    log = run_dir / "trace-headers.log"
    run([ffmpeg, "-hide_banner", "-v", "info", "-xerror", "-f", "h264", "-i", str(source),
         "-map", "0:v:0", "-c:v", "copy", "-bsf:v", "trace_headers", "-f", "null", "-"],
        log, run_dir / "trace-headers.stdout")
    headers = log.read_text(encoding="utf-8", errors="replace")
    if set(re.findall(r"\bprofile_idc\s+[01]+\s*=\s*(\d+)", headers)) != {"100"}:
        raise ValueError(f"Expected H.264 High profile in {log}")
    if set(re.findall(r"\blevel_idc\s+[01]+\s*=\s*(\d+)", headers)) != {"51"}:
        raise ValueError(f"Expected H.264 Level 5.1 in {log}")
    slices = re.findall(r"\bslice_type\s+[01]+\s*=\s*(\d+)", headers)
    if not slices or any(int(value) not in (0, 2, 5, 7) for value in slices):
        raise ValueError(f"Expected only I and P slices in {log}")


def check(probe, ffmpeg, run_dir, nvidia=False):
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
    if nvidia:
        check_nvidia_headers(ffmpeg, source, run_dir)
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


def check_peer_connection(probe, ffmpeg, run_dir):
    run_dir.mkdir(parents=True)
    source = run_dir / "single-idr-high51.h264"
    received = run_dir / "received.h264"
    run([ffmpeg, "-hide_banner", "-f", "lavfi", "-i", "testsrc2=size=320x240:rate=10",
         "-frames:v", "1", "-an", "-c:v", "libx264", "-threads", "1", "-tune", "zerolatency",
         "-profile:v", "high", "-level:v", "5.1", "-pix_fmt", "yuv420p", "-crf", "24",
         "-x264-params", "aud=1:repeat-headers=1:slices=1", "-f", "h264", str(source)],
        run_dir / "encode.log", run_dir / "encode.stdout")
    probe_output = run_dir / "peer-stats.json"
    run([str(probe), str(source), str(received)], run_dir / "peer-probe.log", probe_output)
    stats = json.loads(probe_output.read_text(encoding="ascii"))
    if (not isinstance(stats, dict) or stats.get("profile_level_id") != "640033"
            or any(type(stats.get(key)) is not int for key in (
                "packetization_mode", "level_asymmetry_allowed", "payload_type", "srtp_cipher_suite", "received_bytes"))
            or stats["packetization_mode"] != 1 or stats["level_asymmetry_allowed"] != 1
            or not 0 <= stats["payload_type"] <= 127 or stats["srtp_cipher_suite"] <= 0
            or not stats["received_bytes"] == received.stat().st_size > 0):
        raise ValueError(f"Unexpected PeerConnection statistics: {stats}")
    before = frame_hashes(ffmpeg, source, run_dir, fps=10)
    after = frame_hashes(ffmpeg, received, run_dir, fps=10)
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
    mode.add_argument("--nvidia", action="store_true",
                      help="Run the 1080p120 RTP probe with NVENC and CUDA NVDEC on device 0")
    args = parser.parse_args()
    try:
        probe = args.probe.resolve(strict=True)
        run_dir = args.run_dir.resolve()
        if args.peer_connection:
            check_peer_connection(probe, args.ffmpeg, run_dir)
        else:
            check(probe, args.ffmpeg, run_dir, nvidia=args.nvidia)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"FAIL: {error}\n")
    expected_frames = 1 if args.peer_connection else FRAME_COUNT
    decoder = "NVDEC " if args.nvidia else ""
    print(f"PASS: {expected_frames} {decoder}decoded frame hashes match; evidence in {args.run_dir}")


if __name__ == "__main__":
    main()
