"""Exercise the macOS updater with two local test builds and a throwaway Keychain."""
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import secrets
import shutil
import signal
import subprocess
import tempfile
import time


REPO = Path(__file__).resolve().parents[1]
APP = "AutoSZUWeb.app"
BIN = Path("Contents/MacOS/AutoSZUWeb")
PLIST = Path("Contents/Info.plist")
PLATFORM = "macOS-" + os.uname().machine


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def wait_until(predicate, timeout=50):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.2)
    raise TimeoutError("Timed out waiting for update transaction")


def fixture_processes(root):
    processes = subprocess.check_output(["ps", "-axo", "pid=,command="], text=True)
    for line in processes.splitlines():
        fields = line.split(None, 1)
        if len(fields) == 2 and fields[1].startswith(str(root) + "/") and ("/" + str(BIN)) in fields[1]:
            yield int(fields[0]), fields[1]


def stop_residents(root, arguments=None):
    def matching():
        return [(pid, cmd) for pid, cmd in fixture_processes(root)
                if arguments is None or cmd.endswith(arguments)]

    for pid, _ in matching():
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    wait_until(lambda: not matching(), timeout=5)


def build_fixtures(root, openssl, public_key):
    source = root / "src-copy"
    for name in ("src", "include", "tests", "res"):
        shutil.copytree(REPO / name, source / name)
    for name in ("CMakeLists.txt", "Info.plist.in"):
        shutil.copy2(REPO / name, source / name)
    for fixture, destination in {
        "web.cpp": "src/web.cpp",
        "update_http.cpp": "src/update_http.cpp",
        "network.cpp": "src/posix/network.cpp",
        "update_signature.cpp": "src/macos/update_signature.cpp",
    }.items():
        shutil.copy2(REPO / "tests/fixtures" / fixture, source / destination)
    definition = source / "CMakeLists.txt"
    cmake = definition.read_text()
    current = re.search(r"project\(AutoSZUWeb VERSION (\d+\.\d+\.\d+) ", cmake)[1]
    major, minor, patch = map(int, current.split("."))
    next_version = f"{major}.{minor}.{patch + 1}"
    build = root / "build"
    prefixes = [subprocess.check_output(["brew", "--prefix", formula], text=True).strip()
                for formula in ("curl", "nlohmann-json")]
    prefixes.append(str(openssl.parent.parent))
    run("cmake", "-S", source, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", "-DAUTOSZUWEB_BUILD_TESTS=OFF",
        "-DAUTOSZUWEB_UPDATE_KEY=" + public_key, "-DCMAKE_PREFIX_PATH=" + ";".join(prefixes))
    originals = []
    for version in (current, next_version):
        definition.write_text(cmake.replace(f"VERSION {current} ", f"VERSION {version} ", 1))
        run("cmake", "--build", build, "--parallel", "4")
        target = root / version / APP
        target.parent.mkdir()
        run("/usr/bin/ditto", build / APP, target)
        run("/usr/bin/codesign", "--force", "--sign", "-", target)
        originals.append(target)
    return current, next_version, *originals


def publish_fixture(feed, candidate, version, openssl, key):
    name = f"AutoSZUWeb-{version}-{PLATFORM}.dmg"
    image = feed / name
    image.unlink(missing_ok=True)
    run("/usr/bin/hdiutil", "create", "-quiet", "-volname", "AutoSZUWebFixture",
        "-srcfolder", candidate.parent, "-format", "UDZO", image)
    manifest = feed / "update-manifest.json"
    signature = feed / "update-manifest.sig"
    manifest.write_text(json.dumps({"schema": 1, "version": version, "assets": {
        PLATFORM: {"name": name, "size": image.stat().st_size,
                   "sha256": hashlib.sha256(image.read_bytes()).hexdigest()}}}))
    run(openssl, "pkeyutl", "-sign", "-rawin", "-inkey", key, "-in", manifest, "-out", signature)
    tag = "v" + version
    assets = [{"name": path.name, "browser_download_url":
               f"https://github.com/ATMLuck/AutoSZUWeb/releases/download/{tag}/{path.name}"}
              for path in (image, manifest, signature)]
    (feed / "release.json").write_text(json.dumps({
        "tag_name": tag, "draft": False, "prerelease": False, "assets": assets}))


def rehearse(root, log):
    openssl = Path(subprocess.check_output(["brew", "--prefix", "openssl@3"], text=True).strip()) / "bin/openssl"
    key = root / "release.pem"
    run(openssl, "genpkey", "-algorithm", "ED25519", "-out", key)
    raw = subprocess.check_output([openssl, "pkey", "-in", key, "-pubout", "-outform", "DER"])
    os.environ.pop("GITHUB_REF_TYPE", None)
    current, next_version, old, new = build_fixtures(root, openssl, raw[-32:].hex())

    app = root / "installation with spaces" / APP
    app.parent.mkdir()
    run("/usr/bin/ditto", old, app)
    feed = root / "feed"
    feed.mkdir()
    profile = root / "profile"
    data = profile / "AutoSZUWeb"
    data.mkdir(parents=True)
    agent_dir = root / "agents"
    service = "com.autoszuweb.upgrade-fixture." + root.name
    keychain = os.environ["AUTOSZUWEB_TEST_KEYCHAIN"]
    secret = secrets.token_hex(16)
    run("security", "add-generic-password", "-s", service, "-a", "credential-encryption-key",
        "-A", "-w", secret, keychain)
    ciphertext = subprocess.check_output(["/usr/bin/swift", REPO / "tests/fixtures/encrypt_macos.swift",
                                          secret], text=True).strip()
    settings = data / "setting.json"
    settings.write_text(json.dumps({"Account": ciphertext, "Password": ciphertext, "AutoAuth": True}))
    baseline = settings.read_bytes()
    env = {**os.environ, "AUTOSZUWEB_DATA_ROOT": str(profile), "AUTOSZUWEB_FIXTURE_FEED": str(feed),
           "AUTOSZUWEB_KEYCHAIN_SERVICE": service, "AUTOSZUWEB_LAUNCH_AGENT_DIR": str(agent_dir)}
    failures = data / "updates/failed"
    journal = data / "updates/pending"
    recovery_agent = agent_dir / "com.autoszuweb.AutoSZUWeb.recovery.plist"

    def finish(process):
        wait_until(lambda: process.poll() is not None and not journal.exists())
        assert process.returncode == 0, process.returncode
        assert settings.read_bytes() == baseline
        assert not recovery_agent.exists()
        wait_until(lambda: any(cmd in (str(app / BIN), str(app / BIN) + " --update-trial")
                               for _, cmd in fixture_processes(root)))
        return plistlib.loads((app / PLIST).read_bytes())["CFBundleShortVersionString"]

    def start():
        return subprocess.Popen([app / BIN], env=env, stdout=log, stderr=log)

    broken = root / "broken" / APP
    broken.parent.mkdir()
    run("/usr/bin/ditto", new, broken)
    stub = root / "early-exit.c"
    stub.write_text("""
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(void) {
    const char *marker = getenv("AUTOSZUWEB_FIXTURE_TRIAL_MARKER");
    if (marker) {
        FILE *file = fopen(marker, "w");
        if (file) fclose(file);
        sleep(120);
    }
    return 1;
}
""")
    # Replace the signed Mach-O with a real executable that exits before health confirmation.
    (broken / BIN).unlink()
    run("cc", stub, "-o", broken / BIN)
    run("/usr/bin/codesign", "--force", "--sign", "-", broken)
    publish_fixture(feed, broken, next_version, openssl, key)
    assert finish(start()) == current
    assert failures.read_text() == "v" + next_version
    assert (app / BIN).read_bytes() == (old / BIN).read_bytes()
    print("PASS macOS failed trial restored the old bundle")
    stop_residents(root)

    failures.unlink()
    marker = root / "trial-started"
    env["AUTOSZUWEB_FIXTURE_TRIAL_MARKER"] = str(marker)
    interrupted = start()
    wait_until(marker.exists)
    assert interrupted.poll() == 0 and journal.exists()
    recovery_args = plistlib.loads(recovery_agent.read_bytes())["ProgramArguments"]
    stop_residents(root, " --apply-update")
    stop_residents(root, " --update-trial")
    env.pop("AUTOSZUWEB_FIXTURE_TRIAL_MARKER")
    restored = subprocess.Popen(recovery_args, env=env, stdout=log, stderr=log)
    assert finish(restored) == current
    assert (app / BIN).read_bytes() == (old / BIN).read_bytes()
    print("PASS macOS interrupted post-swap transaction recovered from its backup")
    stop_residents(root)

    failures.unlink()
    publish_fixture(feed, new, next_version, openssl, key)
    assert finish(start()) == next_version
    assert (app / BIN).read_bytes() == (new / BIN).read_bytes()
    agent = plistlib.loads((agent_dir / "com.autoszuweb.AutoSZUWeb.plist").read_bytes())
    assert agent["ProgramArguments"] == [str(app / BIN)]
    print(f"PASS macOS {current} -> {next_version}: original bundle path, Keychain and settings")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="AutoSZUWeb-upgrade-") as directory:
        root = Path(directory).resolve()
        log_path = root / "processes.log"
        with log_path.open("w") as log:
            try:
                rehearse(root, log)
            except BaseException:
                print(log_path.read_text(errors="replace"))
                for update_log in root.glob("profile/AutoSZUWeb/logs/update.log"):
                    print(update_log.read_text(errors="replace"))
                raise
            finally:
                stop_residents(root)
