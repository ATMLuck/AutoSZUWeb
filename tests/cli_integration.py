"""Run the CLI against an isolated profile and a disposable environment."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import uuid


def verify_background_start(command, profile, env, cli, *, terminal=False):
    """The foreground command must release the terminal and both output pipes."""
    requests = profile.parent / "background-requests.log"
    requests.unlink(missing_ok=True)
    env = {**env, "AUTOSZUWEB_FIXTURE_REQUEST_LOG": str(requests)}
    ready = profile / "resident" / "ready"
    assert not cli("status")["running"]
    with ExitStack() as stack:
        stdin = subprocess.DEVNULL
        if terminal:
            import fcntl
            master, stdin = os.openpty()
            stack.callback(os.close, master)
            stack.callback(os.close, stdin)
            # Hold initialization until the terminal has been handed back. Waiting
            # for resident readiness here would deadlock until the test times out.
            lock = stack.enter_context((profile / "maintenance.lock").open("a"))
            fcntl.flock(lock, fcntl.LOCK_EX)
        result = subprocess.run(command, cwd=profile.parent, env=env, stdin=stdin,
                                capture_output=True, check=True, timeout=4)
        assert result.stdout.strip() == (b"" if terminal else b"returned"), result
        assert not result.stderr, result
        if terminal:
            assert not ready.exists()

    deadline = time.monotonic() + 20
    while not cli("status")["ready"]:
        if time.monotonic() >= deadline:
            raise TimeoutError("No resident after no-argument launch")
        time.sleep(0.1)
    token = ready.read_bytes()
    if not terminal:
        duplicate = subprocess.run(command, cwd=profile.parent, env=env, stdin=subprocess.DEVNULL,
                                   capture_output=True, check=True, timeout=4)
        assert duplicate.stdout.strip() == b"returned" and not duplicate.stderr, duplicate
        assert ready.read_bytes() == token
    assert cli("resident", "stop")["running"] is False
    assert not ready.exists()
    if env.get("AUTOSZUWEB_FIXTURE_FEED"):
        assert requests.read_text().splitlines() == [
            "https://api.github.com/repos/ATMLuck/AutoSZUWeb/releases/latest"]


def verify(executable, root):
    env = {**os.environ, "AUTOSZUWEB_DATA_ROOT": str(root / "profile"),
           "AUTOSZUWEB_DESKTOP_ROOT": str(root / "desktop"),
           "AUTOSZUWEB_LAUNCH_AGENT_DIR": str(root / "agents")}
    profile = root / "profile" / "AutoSZUWeb"
    if os.name == "nt":
        import winreg
        registry = r"Software\AutoSZUWeb-CliTests-" + uuid.uuid4().hex
        env["AUTOSZUWEB_CLI_TEST_ENVIRONMENT"] = registry
    else:
        home = root / "home"
        home.mkdir()
        # Keep the runner's real HOME for Security.framework's keychain lookup.
        env.update(SHELL="/bin/zsh", ZDOTDIR=str(home), AUTOSZUWEB_CLI_TEST_ENVIRONMENT=str(home))

    def cli(*args, expected=0, secret=None, command=None, active_env=None):
        binary = command or executable
        result = subprocess.run([binary, "--cli", *args, "--json"],
                                input=secret, stdin=subprocess.DEVNULL if secret is None else None,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=root,
                                env=active_env or env, timeout=55)
        assert result.returncode == expected, (args, result.returncode, result.stdout, result.stderr)
        assert result.stderr == b"", (args, result.stderr)
        response = json.loads(result.stdout)
        assert response["ok"] is (expected == 0), response
        return response.get("data", response.get("error"))

    try:
        assert cli("status")["config_exists"] is False
        assert cli("path", "status")["enabled"] is True
        assert not profile.exists(), "read-only commands created the profile"
        assert cli("uninstall", expected=2)["code"] == "confirmation_required"
        assert cli("logs", "auth", "--date", "2025-02-29", expected=2)["code"] == "usage"
        secret = " -fixture-密码 ".encode()
        assert cli("config", "set-credentials", "--account", "00000000", "--password-stdin",
                   secret=secret + b"\n")["credentials_saved"]
        settings = profile / "setting.json"
        assert secret not in settings.read_bytes()
        assert cli("config", "show")["credentials_saved"]
        assert cli("config", "auto-auth", "off")["auto_auth"] is False
        assert cli("resident", "start")["running"]
        assert cli("status")["ready"]
        registered = cli("path", "status")
        assert registered["enabled"] and registered["registered"], registered
        if os.name == "nt":
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, registry) as key:
                path = winreg.QueryValueEx(key, "Path")[0]
            launcher = profile / "bin" / "AutoSZUWeb.exe"
            assert Path(path) == launcher.parent and launcher.is_file(), registered
            shell_env = {**env, "PATH": path + os.pathsep + env["PATH"]}
            visible = cli("path", "status", command=launcher, active_env=shell_env)
            assert visible["visible"] and Path(visible["resolved"]) == launcher, visible
            assert cli("config", "set-credentials", "--account", "测试 00000000", "--password-stdin",
                       command=launcher, secret=secret + b"\n")["credentials_saved"]
            assert cli("uninstall", command=launcher, expected=2)["code"] == "confirmation_required"
            assert cli("path", "enable", command=launcher)["registered"]
            # A GUI executable lets PowerShell print the next prompt and leaves LASTEXITCODE stale.
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", """
                AutoSZUWeb --cli version --json
                Write-Output "next=$LASTEXITCODE"
                AutoSZUWeb --cli invalid --json
                Write-Output "next=$LASTEXITCODE"
            """], env=shell_env, cwd=root, capture_output=True, timeout=30, check=True)
            lines = result.stdout.splitlines()
            assert len(lines) == 4 and lines[1::2] == [b"next=0", b"next=2"], result
            assert json.loads(lines[0])["ok"] and json.loads(lines[2])["error"]["code"] == "usage"
            start = ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", """
                AutoSZUWeb
                if ($LASTEXITCODE -ne 0) { exit 1 }
                Write-Output 'returned'
            """]
        else:
            launcher = home / ".local/bin/AutoSZUWeb"
            assert launcher.is_symlink() and launcher.resolve() == executable
            result = subprocess.run(["/bin/zsh", "-lc", "AutoSZUWeb --cli version --json"],
                                    capture_output=True, env={**env, "HOME": str(home)},
                                    cwd=root, check=True, timeout=30)
            assert json.loads(result.stdout)["ok"]
            shell_env = {**env, "PATH": str(launcher.parent) + os.pathsep + env["PATH"]}
            start = ["/bin/zsh", "-fc", "AutoSZUWeb && echo returned"]
        assert cli("path", "disable", command=launcher)["enabled"] is False
        assert cli("resident", "restart")["running"]
        disabled = cli("path", "status")
        assert not disabled["enabled"] and not disabled["registered"], disabled
        assert cli("path", "enable")["registered"]
        assert cli("resident", "stop")["running"] is False
        verify_background_start(start, profile, shell_env, cli)
        if os.name != "nt":
            verify_background_start([executable], profile, env, cli, terminal=True)
        print("PASS no-argument command releases terminal, starts one resident and stops cleanly")
        if os.name == "nt":
            # Simulate the old, owned Path entry. The launcher must also heal a damaged copy.
            state = profile / "global-cli.json"
            state.write_text(json.dumps({"path_entry": str(profile), "path_previously_missing": False}))
            launcher.write_bytes(b"damaged")
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, registry, 0, winreg.KEY_ALL_ACCESS) as key:
                original = ["%SystemRoot%", str(profile), r"C:\Other"]
                winreg.SetValueEx(key, "Path", 0, winreg.REG_EXPAND_SZ, os.pathsep.join(original))
                assert cli("path", "enable")["registered"]
                migrated = os.pathsep.join([original[0], path, original[2]])
                assert winreg.QueryValueEx(key, "Path") == (migrated, winreg.REG_EXPAND_SZ)
                assert cli("path", "disable", command=launcher)["enabled"] is False
                assert winreg.QueryValueEx(key, "Path")[0] == os.pathsep.join(original[::2])
                # A user-supplied installation directory must survive both operations.
                winreg.SetValueEx(key, "Path", 0, winreg.REG_SZ, str(profile))
                assert cli("path", "enable")["registered"]
                assert winreg.QueryValueEx(key, "Path")[0] == os.pathsep.join([path, str(profile)])
                assert cli("path", "disable")["enabled"] is False
                assert winreg.QueryValueEx(key, "Path") == (str(profile), winreg.REG_SZ)
        print("PASS CLI with isolated configuration, resident lifecycle and default PATH registration")
    finally:
        if profile.exists():
            cli("resident", "stop")
        if os.name == "nt":
            try:
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER, registry)
            except FileNotFoundError:
                pass


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="AutoSZUWeb-cli-") as directory:
        verify(Path(sys.argv[1]).resolve(), Path(directory).resolve())
