"""Assemble the Windows update and any notarized macOS packages."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys


def assemble(tag, directory, key):
    if not re.fullmatch(r"v(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)", tag):
        raise ValueError("Expected stable vX.Y.Z tag")
    version = tag[1:]
    # RFC 8410 SubjectPublicKeyInfo for an unparameterized Ed25519 key.
    public = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout", "-outform", "DER"])
    if public != bytes.fromhex("302a300506032b6570032100" + os.environ["AUTOSZUWEB_UPDATE_KEY"]):
        raise ValueError("Release signing key differs from the public key embedded by CI")
    files = {"Windows-x64": directory / "AutoSZUWeb.exe"}
    macos = {"macOS-" + arch: directory / f"AutoSZUWeb-{version}-macOS-{arch}.dmg"
             for arch in ("arm64", "x86_64")}
    incoming = set(directory.iterdir())
    if incoming.intersection(macos.values()):
        files.update(macos)
    if incoming != set(files.values()):
        raise ValueError("Expected Windows and, when notarized, both macOS architectures")
    assets = {}
    for platform, path in files.items():
        if platform == "Windows-x64":
            path = path.rename(directory / f"AutoSZUWeb-{version}-{platform}.exe")
        size = path.stat().st_size
        if not 0 < size <= 256 * 1024 * 1024:
            raise ValueError(f"Invalid artifact size: {path.name}")
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        assets[platform] = {"name": path.name, "size": size, "sha256": digest}
    manifest = directory / "update-manifest.json"
    manifest.write_bytes(json.dumps({"schema": 1, "version": version, "assets": assets},
                                    indent=2).encode("utf-8"))
    subprocess.run(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", key,
                    "-in", manifest, "-out", directory / "update-manifest.sig"], check=True)


if __name__ == "__main__":
    assemble(sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]))
