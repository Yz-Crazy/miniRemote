import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "out/build/macos-rtc"
ARCHIVE = ROOT / "out/miniRemote-macos-x64-apps.zip"
ROLES = ("host", "viewer")
RTC = "libminiremote_m0_rtc.dylib"


def output(*command):
    return subprocess.check_output(command, text=True).strip()


def dependencies(binary):
    return re.findall(r"^\t(.+?) \(compatibility version", output("otool", "-L", binary), re.M)


def deploy(app, role, ssl_library, plugins):
    print(f"Deploying {app.name}", flush=True)
    subprocess.run(["ditto", BUILD / app.name, app], check=True)
    contents = app / "Contents"
    executable = contents / "MacOS" / app.stem
    frameworks = contents / "Frameworks"
    changes = []
    for dep in dependencies(executable):
        if dep.startswith("/") and "/lib/Qt" in dep and ".framework/" in dep:
            changes.extend(["-change", dep, "@rpath/" + dep.rsplit("/lib/", 1)[1]])
    if changes:
        subprocess.run(["install_name_tool", *changes, executable], check=True)

    subprocess.run(["macdeployqt", app, f"-qmldir={ROOT / 'apps' / role}", "-no-strip",
                    "-codesign=-"], check=True)
    ssl = frameworks / "libssl.3.dylib"
    shutil.copyfile(ssl_library, ssl)
    crypto = next((dep for dep in dependencies(ssl) if dep.endswith("/libcrypto.3.dylib")), None)
    if not crypto:
        raise RuntimeError(f"{ssl_library} does not link to libcrypto.3.dylib")
    subprocess.run(["install_name_tool", "-id", "@rpath/libssl.3.dylib",
                    "-change", crypto, "@loader_path/libcrypto.3.dylib", ssl], check=True)
    offscreen = contents / "PlugIns/platforms/libqoffscreen.dylib"
    shutil.copyfile(plugins / "platforms" / offscreen.name, offscreen)
    for target in (ssl, offscreen, frameworks / RTC, app):
        subprocess.run(["codesign", "--force", "--sign", "-", target], check=True)


def check_deployment_target(app, target):
    contents = app / "Contents"
    frameworks = contents / "Frameworks"
    binaries = [contents / "MacOS" / app.stem]
    binaries.extend(path for path in contents.rglob("*.dylib") if not path.is_symlink())
    binaries.extend(path / path.stem for path in frameworks.glob("*.framework"))
    commands = output("otool", "-arch", "x86_64", "-l", *binaries)

    def version_tuple(value):
        return tuple(map(int, (value + ".0.0").split(".")[:3]))

    checked = set()
    for section in re.split(r"(?=^/)", commands, flags=re.M):
        minimum = re.search(r"cmd LC_(?:BUILD_VERSION|VERSION_MIN_MACOSX)\s+cmdsize \d+\s+"
                            r"(?:platform \S+\s+)?(?:minos|version) ([0-9.]+)", section)
        if not minimum:
            continue
        binary = Path(section.partition("\n")[0].removesuffix(":").split(" (architecture ")[0])
        if version_tuple(minimum[1]) > version_tuple(target):
            raise RuntimeError(f"{binary} requires macOS {minimum[1]}, target is {target}")
        checked.add(binary)
    missing = set(binaries) - checked
    if missing:
        raise RuntimeError(f"Could not verify minimum macOS version for {missing}")
    print(f"{app.name}: verified {len(checked)} x86_64 binaries for macOS {target}")


def verify(app, target=None):
    print(f"Checking extracted {app.name}", flush=True)
    contents = app / "Contents"
    executable = contents / "MacOS" / app.stem
    frameworks = contents / "Frameworks"
    for required in (frameworks / RTC, frameworks / "libcrypto.3.dylib", frameworks / "libssl.3.dylib",
                     contents / "PlugIns/platforms/libqcocoa.dylib", contents / "Resources/qt.conf"):
        if not required.is_file() or not required.resolve().is_relative_to(contents):
            raise RuntimeError(f"Missing bundled dependency: {required}")
    subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
    if target:
        check_deployment_target(app, target)
    env = {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "LC_ALL": "en_US.UTF-8",
           "QT_QPA_PLATFORM": "offscreen", "QT_QUICK_BACKEND": "software",
           "QT_FORCE_STDERR_LOGGING": "1", "DYLD_PRINT_LIBRARIES": "1"}
    result = subprocess.run([executable, "--smoke-test"], env=env, cwd=app.parent, timeout=30,
                            stderr=subprocess.PIPE, text=True)
    if result.returncode:
        print(result.stderr)
        result.check_returncode()
    for library in (RTC, "libcrypto.3.dylib", "QtCore.framework/"):
        if f"{frameworks}/{library}" not in result.stderr:
            raise RuntimeError(f"{app.name} did not load bundled {library}")
    for line in result.stderr.splitlines():
        if not line.startswith("dyld") or str(contents) + "/" in line:
            continue
        if any(marker in line for marker in ("/usr/local/", "/opt/homebrew/", "/Qt", "/libssl.3.dylib")):
            raise RuntimeError(f"External library: {line}")
    print(f"{app.name} passed signature, runtime dependency and startup checks")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check-deployment-target", action="store_true",
                        help="Require every bundled x86_64 binary to support the CMake deployment target")
    args = parser.parse_args()
    os.environ["LC_ALL"] = "en_US.UTF-8"
    cache = (BUILD / "CMakeCache.txt").read_text()
    target = None
    if args.check_deployment_target:
        entry = re.search(r"^CMAKE_OSX_DEPLOYMENT_TARGET:[^=]+=([0-9.]+)$", cache, re.M)
        if not entry:
            raise RuntimeError("Missing CMake macOS deployment target")
        target = entry[1]
    ssl_entry = re.search(r"^OPENSSL_SSL_LIBRARY:FILEPATH=(.+)$", cache, re.M)
    if not ssl_entry or not ssl_entry[1].endswith(".dylib"):
        raise RuntimeError("Configure macos-rtc with shared OpenSSL 3 libraries before packaging")
    ssl_library = Path(ssl_entry[1]).resolve(strict=True)
    plugins = Path(output("qmake", "-query", "QT_INSTALL_PLUGINS"))
    with tempfile.TemporaryDirectory(dir=ARCHIVE.parent) as folder:
        stage = Path(folder) / "stage"
        archive = Path(folder) / ARCHIVE.name
        extracted = Path(folder) / "Installed Apps"
        for role in ROLES:
            deploy(stage / f"remote-{role}.app", role, ssl_library, plugins)
        subprocess.run(["ditto", "-c", "-k", "--norsrc", stage, archive], check=True)
        subprocess.run(["ditto", "-x", "-k", archive, extracted], check=True)
        for role in ROLES:
            verify(extracted / f"remote-{role}.app", target)
        archive.replace(ARCHIVE)
    print(ARCHIVE)


if __name__ == "__main__":
    main()
