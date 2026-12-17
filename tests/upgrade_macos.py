"""Verify the macOS startup reminder with a local feed and disposable Keychain."""
import json
import os
from pathlib import Path
import plistlib
import secrets
import shutil
import subprocess
import sys
import tempfile
import time


REPO = Path(__file__).resolve().parents[1]
APP = "AutoSZUWeb.app"
BIN = Path("Contents/MacOS/AutoSZUWeb")
LATEST = "https://api.github.com/repos/ATMLuck/AutoSZUWeb/releases/latest"


def build_fixture(root):
    source = root / "src-copy"
    for name in ("src", "include", "res"):
        shutil.copytree(REPO / name, source / name)
    for name in ("CMakeLists.txt", "Info.plist.in"):
        shutil.copy2(REPO / name, source / name)
    for fixture, destination in {
        "web.cpp": "src/web.cpp",
        "update_http.cpp": "src/update_http.cpp",
        "network.cpp": "src/posix/network.cpp",
        "update_notice_ui.mm": "src/macos/ui.mm",
    }.items():
        shutil.copy2(REPO / "tests/fixtures" / fixture, source / destination)
    # No Ed25519 public key or Developer ID is needed for the reminder.
    env = {**os.environ, "GITHUB_REF_TYPE": "", "AUTOSZUWEB_UPDATE_KEY": ""}
    prefixes = [subprocess.check_output(["brew", "--prefix", formula], text=True).strip()
                for formula in ("curl", "openssl@3", "nlohmann-json")]
    build = root / "build"
    subprocess.run(["cmake", "-S", source, "-B", build, "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=Release", "-DAUTOSZUWEB_BUILD_TESTS=OFF",
                    "-DCMAKE_PREFIX_PATH=" + ";".join(prefixes)], env=env, check=True)
    subprocess.run(["cmake", "--build", build, "--parallel", "4"], check=True)
    app = root / "installation with spaces" / APP
    app.parent.mkdir()
    subprocess.run(["/usr/bin/ditto", build / APP, app], check=True)
    subprocess.run(["/usr/bin/codesign", "--force", "--sign", "-", app], check=True)
    return app


def wait_until(predicate, process):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"Resident exited with code {process.returncode}")
        if predicate():
            return
        time.sleep(0.2)
    raise TimeoutError("No startup check or reminder observed")


def verify(root):
    app = build_fixture(root)
    version = plistlib.loads((app / "Contents/Info.plist").read_bytes())["CFBundleShortVersionString"]
    major, minor, patch = map(int, version.split("."))
    newer = f"v{major}.{minor}.{patch + 1}"
    feed = root / "feed"
    feed.mkdir()
    data = root / "profile" / "AutoSZUWeb"
    data.mkdir(parents=True)
    service = "com.autoszuweb.upgrade-fixture." + root.name
    keychain = os.environ["AUTOSZUWEB_TEST_KEYCHAIN"]
    secret = secrets.token_hex(16)
    subprocess.run(["security", "add-generic-password", "-s", service,
                    "-a", "credential-encryption-key", "-A", "-w", secret, keychain], check=True)
    ciphertext = subprocess.check_output(["/usr/bin/swift", REPO / "tests/fixtures/encrypt_macos.swift",
                                          secret], text=True).strip()
    settings = data / "setting.json"
    settings.write_text(json.dumps({"Account": ciphertext, "Password": ciphertext, "AutoAuth": False}))
    baseline = settings.read_bytes()
    agent_dir = root / "agents"
    notice_log = root / "notice.log"
    requests = root / "requests.log"
    env = {**os.environ, "AUTOSZUWEB_DATA_ROOT": str(data.parent),
           "AUTOSZUWEB_FIXTURE_FEED": str(feed), "AUTOSZUWEB_LAUNCH_AGENT_DIR": str(agent_dir),
           "AUTOSZUWEB_KEYCHAIN_SERVICE": service,
           "AUTOSZUWEB_FIXTURE_REQUEST_LOG": str(requests), "AUTOSZUWEB_FIXTURE_NOTICE_LOG": str(notice_log)}

    def set_release(tag):
        (feed / "release.json").write_text(json.dumps({
            "tag_name": tag, "draft": False, "prerelease": False, "assets": []}))

    def verify_startup(initial_tag, expected_notice, observe_monitor=False):
        requests.unlink(missing_ok=True)
        notice_log.unlink(missing_ok=True)
        set_release(initial_tag)
        # As with a LaunchAgent, the supervisor tracks the executable itself.
        process = subprocess.Popen([app / BIN], env=env, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            wait_until(requests.exists, process)
            if expected_notice:
                wait_until(lambda: notice_log.exists() and newer in notice_log.read_text(), process)
                assert "GitHub Releases" in notice_log.read_text()
            elif observe_monitor:
                # A newer release appears during this session, after startup.
                wait_until(lambda: requests.read_text().splitlines() == [LATEST], process)
                time.sleep(0.5)
                set_release(newer)
                time.sleep(11)
            assert requests.read_text().splitlines() == [LATEST]
            assert notice_log.exists() == expected_notice
            assert not (data / "updates").exists()
            assert settings.read_bytes() == baseline
            assert process.poll() is None
        finally:
            process.terminate()
            process.wait(timeout=5)

    verify_startup("v" + version, False, observe_monitor=True)
    verify_startup(newer, True)
    print("PASS macOS checks once per startup and renders a manual-update reminder without fetching assets")
    set_release("v" + version)
    # A terminal launch without credentials must still run the normal first-use flow.
    desktop = root / "desktop"
    first_env = {**env, "AUTOSZUWEB_DATA_ROOT": str(root / "new-user"),
                 "AUTOSZUWEB_DESKTOP_ROOT": str(desktop)}
    master, slave = os.openpty()
    try:
        subprocess.run([app / BIN], env=first_env, stdin=slave, capture_output=True, check=True, timeout=4)
    finally:
        os.close(slave)
        os.close(master)
    deadline = time.monotonic() + 10
    while not (desktop / "userdata.txt").is_file():
        if time.monotonic() >= deadline:
            raise TimeoutError("First-use template missing after terminal launch")
        time.sleep(0.1)
    print("PASS terminal startup preserves first-use configuration")
    subprocess.run([sys.executable, REPO / "tests/cli_integration.py", app / BIN], env=env, check=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="AutoSZUWeb-notice-") as directory:
        root = Path(directory).resolve()
        try:
            verify(root)
        except Exception:
            for path in (root / "notice.log", root / "requests.log",
                         root / "profile/AutoSZUWeb/logs/update.log"):
                if path.exists():
                    print(path.read_text(errors="replace"))
            raise
