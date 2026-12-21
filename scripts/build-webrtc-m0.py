import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time


def generate(gn, source, output, overlay, tool_env):
    command = [str(gn), "gen", str(output), f"--root-target=//{overlay}",
               "--fail-on-unused-args", "--threads=1"]
    result = subprocess.run(command, cwd=source, env=tool_env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    sys.stdout.buffer.write(result.stdout)
    sys.stdout.buffer.flush()
    if result.returncode and re.search(
            rb"CreateFile failed for path [^\r\n]*[/\\]gn_logs\.txt: [^\r\n]*\(0x20\)", result.stdout):
        print(f"GN exited with {result.returncode}: gn_logs.txt sharing violation; retrying once in 1s.",
              flush=True)
        time.sleep(1)
        subprocess.run(command, cwd=source, env=tool_env, check=True)
    else:
        result.check_returncode()


def build(source):
    project = Path(__file__).resolve().parents[1]
    lock = (project / "third_party/versions.lock").read_text(encoding="utf-8")
    revision = re.search(r"^libwebrtc=([0-9a-f]{40})$", lock, re.MULTILINE)
    if not revision:
        raise ValueError("third_party/versions.lock needs a full libwebrtc commit")
    revision = revision.group(1)
    if not (source / ".gn").is_file() or not (source / "DEPS").is_file():
        raise ValueError("Pass the src directory of the WebRTC checkout")

    actual = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
    if actual != revision:
        raise ValueError(f"WebRTC HEAD is {actual}; sync src@{revision}")
    if subprocess.check_output(["git", "status", "--porcelain", "-uno"], cwd=source, text=True):
        raise ValueError("Build from a WebRTC checkout with clean tracked files")

    mac = sys.platform == "darwin"
    gn = source / ("buildtools/mac/gn" if mac else "buildtools/win/gn.exe")
    ninja = source / "third_party/ninja" / ("ninja" if mac else "ninja.exe")
    if not ninja.is_file():
        ninja = ninja.parent / "cipd" / ninja.name
    for tool in (gn, ninja):
        if not tool.is_file():
            raise ValueError(f"Missing {tool}; run gclient sync with hooks")

    output = source / ("out/miniremote-m1-mac" if mac else "out/miniremote-m0-win-x64")
    output.mkdir(parents=True, exist_ok=True)
    stamp = output / "miniremote-webrtc-revision.txt"
    stamp.unlink(missing_ok=True)

    inputs = project / "third_party/webrtc-m0"
    overlay = "out/miniremote_m0_source"
    shutil.copytree(inputs, source / overlay, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("args*.gn"))
    shutil.copyfile(inputs / ("args.mac.gn" if mac else "args.gn"), output / "args.gn")
    tool_env = os.environ.copy()
    if not mac:
        tool_env["DEPOT_TOOLS_WIN_TOOLCHAIN"] = "0"
    generate(gn, source, output, overlay, tool_env)
    target = "miniremote_m0_rtc" if mac else "m0"
    subprocess.run([str(ninja), "-C", str(output), target], cwd=source, env=tool_env, check=True)
    expected = ("libminiremote_m0_rtc.dylib",) if mac else (
        "miniremote_m0_rtc.dll", "miniremote_m0_rtc.dll.lib", "webrtc_lib_link_test.exe",
        "remote-m0-h264-peer-probe.exe")
    for name in expected:
        if not (output / name).is_file():
            raise ValueError(f"Missing expected GN output: {name}")
    stamp.write_text(revision + "\n", encoding="utf-8")
    print(f"MINIREMOTE_M0_RTC_DIR={output}")


def main():
    parser = argparse.ArgumentParser(description="Build pinned WebRTC video and Windows M0 probes")
    parser.add_argument("source", type=Path, help="Path to the WebRTC checkout's src directory")
    args = parser.parse_args()
    if sys.platform not in ("win32", "darwin"):
        parser.exit(2, "This build entry point requires Windows x64 or macOS.\n")
    try:
        build(args.source.resolve())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
