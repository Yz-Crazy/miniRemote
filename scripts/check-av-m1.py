"""Generate an M1 desktop sync clip or measure flash/tone offsets in a single camera recording."""
import argparse
from array import array
import json
import math
from pathlib import Path
import re
import subprocess
import sys

from m1_camera import percentile_ms


RATE = 48000
BLOCK = RATE // 100
COUNT = 20
LIMIT_MS = 80
FFMPEG = ["ffmpeg", "-hide_banner", "-nostdin", "-nostats", "-xerror"]


def generate(path):
    if path.suffix.lower() != ".mp4":
        raise ValueError("Choose an .mp4 output file")
    # Each two-second cycle has a 100 ms low tone and a 250 ms high tone.
    # Use exact frame/sample indices so both tracks start each pulse together.
    video = ("color=black:s=1920x1080:r=60:d=24,"
             "drawbox=x=480:y=270:w=960:h=540:c=white:t=fill:"
             "enable='between(n,120,1319)*(lt(mod(n,120),6)+between(mod(n,120),60,74))'")
    audio = ("aevalsrc='0.04*between(n,96000,1055999)*("
             "lt(mod(n,96000),4800)*sin(2*PI*600*t)+"
             "between(mod(n,96000),48000,59999)*sin(2*PI*1000*t))':s=48000:d=24")
    subprocess.run(FFMPEG + ["-v", "error", "-n", "-f", "lavfi", "-i", video,
                             "-f", "lavfi", "-i", audio, "-c:v", "libx264", "-preset", "ultrafast",
                             "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "128k", str(path.resolve())],
                   check=True, timeout=120)


def decode(path):
    # Preserve stream offsets and individual video PTS, including variable camera frame intervals.
    video = "crop=iw/4:ih/4,scale=8:8:flags=area,format=gray,settb=1/48000,showinfo"
    audio = "aformat=sample_rates=48000:sample_fmts=s16:channel_layouts=mono,asettb=1/48000,ashowinfo"
    result = subprocess.run(FFMPEG + ["-copyts", "-t", "61", "-i", str(path.resolve()),
                                      "-map", "0:v:0", "-vf", video, "-fps_mode", "passthrough",
                                      "-f", "null", "-", "-map", "0:a:0", "-af", audio, "-f", "s16le", "-"],
                            capture_output=True, timeout=180)
    if result.returncode:
        raise ValueError("FFmpeg could not decode both camera tracks. Check the recording and FFmpeg filters.")
    log = result.stderr.decode("utf-8", errors="replace")
    frames = re.findall(r"Parsed_showinfo_\d+ .*? n:\s*\d+ .*?pts:\s*(-?\d+) .*?mean:\[(\d+)\]", log)
    packets = re.findall(r"Parsed_ashowinfo_\d+ .*?pts:\s*(-?\d+) .*?nb_samples:(\d+)", log)
    samples = array("h")
    samples.frombytes(result.stdout)
    if sys.byteorder != "little":
        samples.byteswap()
    if not frames or not packets:
        raise ValueError("Missing camera timestamps")
    start = int(packets[0][0])
    count = 0
    for pts, size in packets:
        # Containers with millisecond time bases round individual packet timestamps.
        if abs(int(pts) - start - count) > RATE // 1000:
            raise ValueError("Discontinuous audio timestamps")
        count += int(size)
    if count != len(samples):
        raise ValueError("Incomplete audio samples")
    return [(int(pts), int(level)) for pts, level in frames], start, samples


def tone(block):
    # Same narrow-band energy test as M1AudioTone.h, mono PCM in 10 ms blocks.
    energy = sum(x * x for x in block)
    if energy < 16 * 16 * BLOCK:
        return 0
    for hz in (600, 1000):
        coeff = 2 * math.cos(2 * math.pi * hz / RATE)
        previous = older = 0
        for sample in block:
            previous, older = sample + coeff * previous - older, previous
        power = previous ** 2 + older ** 2 - coeff * previous * older
        if 2 * power >= 0.8 * BLOCK * energy:
            return hz
    return 0


def pulses(observations, track):
    events = []
    active = 0
    first = previous = onset = None
    for stamp, value in observations:
        if first is None:
            first = stamp
            if value:
                raise ValueError(f"{track} starts inside a pulse")
        elif not 0 < stamp - previous <= RATE // 20:
            raise ValueError(f"Missing or reversed {track} timestamps")
        if stamp - first >= 60 * RATE:
            raise ValueError("Use a recording shorter than 60 seconds")
        previous = stamp
        if value == active:
            continue
        if active:
            duration = stamp - onset
            if value or not RATE // 20 <= duration <= RATE * 35 // 100:
                raise ValueError(f"Ambiguous {track} pulse at tick {onset}")
            expected = 600 if len(events) % 2 == 0 else 1000
            if (duration < RATE * 175 // 1000) != (expected == 600) or active not in (1, expected):
                raise ValueError(f"Wrong {track} sequence at event {len(events) + 1}")
            if events and not RATE // 2 < onset - events[-1] < RATE * 3 // 2:
                raise ValueError(f"Ambiguous {track} cadence at event {len(events) + 1}")
            events.append(onset)
        active, onset = value, stamp
    if active or len(events) != COUNT:
        raise ValueError(f"Expected {COUNT} complete {track} pulses, found {len(events)}")
    return events


def measure(frames, start, samples):
    if not frames or min(x for _, x in frames) > 64 or max(x for _, x in frames) < 192:
        raise ValueError("Insufficient black/white contrast in the center of the recording")
    flashes = pulses(((pts, int(level >= 128)) for pts, level in frames), "video")
    tones = pulses(((start + pos, tone(samples[pos:pos + BLOCK]))
                    for pos in range(0, len(samples) - BLOCK + 1, BLOCK)), "audio")
    offsets = [a - v for v, a in zip(flashes, tones)]
    p95 = percentile_ms([abs(x) for x in offsets], 95, RATE)
    return {"sync_status": "PASS" if p95 <= LIMIT_MS else "FAIL", "absolute_p95_ms": p95,
            "max_video_step_ms": max(b[0] - a[0] for a, b in zip(frames, frames[1:])) * 1000 / RATE,
            "audio_step_ms": BLOCK * 1000 / RATE,
            "events": [{"video_pts": v, "audio_pts": a, "audio_minus_video_ms": d * 1000 / RATE,
                        "absolute_ms": abs(d) * 1000 / RATE} for v, a, d in zip(flashes, tones, offsets)]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--generate", type=Path, help="write a 24 s 1080p60 MP4 with test tones")
    action.add_argument("--analyze", type=Path, help="read a camera file and print JSON metrics")
    args = parser.parse_args()
    report = {"case": "m1_a9_desktop_av", "A9": "NOT_RUN", "expected_events": COUNT,
              "max_absolute_p95_ms": LIMIT_MS, "ticks_per_second": RATE}
    try:
        if args.generate:
            generate(args.generate)
            return 0
        report.update(measure(*decode(args.analyze)))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        if args.generate:
            parser.exit(2, f"Could not generate clip: {error}\n")
        report.update(sync_status="NOT_RUN", reason=str(error))
    print(json.dumps(report, indent=2))
    return {"PASS": 0, "FAIL": 1, "NOT_RUN": 2}[report["sync_status"]]


if __name__ == "__main__":
    sys.exit(main())
