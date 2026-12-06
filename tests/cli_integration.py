"""Run the CLI against an isolated profile and a disposable environment."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid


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
            visible = cli("path", "status", command=str(profile / "AutoSZUWeb.exe"),
                          active_env={**env, "PATH": env["PATH"] + os.pathsep + path})
            assert visible["visible"], visible
        else:
            assert (home / ".local/bin/AutoSZUWeb").is_symlink()
            result = subprocess.run(["/bin/zsh", "-lc", "AutoSZUWeb --cli version --json"],
                                    capture_output=True, env={**env, "HOME": str(home)},
                                    cwd=root, check=True, timeout=30)
            assert json.loads(result.stdout)["ok"]
        assert cli("path", "disable")["enabled"] is False
        assert cli("resident", "restart")["running"]
        disabled = cli("path", "status")
        assert not disabled["enabled"] and not disabled["registered"], disabled
        assert cli("path", "enable")["registered"]
        assert cli("resident", "stop")["running"] is False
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
