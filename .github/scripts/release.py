#!/usr/bin/env python3
"""Validate release inputs and assemble an allowlisted, verified upload directory."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import zipfile


def read_version(path):
    version = path.read_text(encoding="utf-8").strip()
    number = r"(0|[1-9][0-9]*)"
    identifier = r"[0-9A-Za-z-]+"
    match = re.fullmatch(
        rf"{number}\.{number}\.{number}(?:-({identifier}(?:\.{identifier})*))?"
        rf"(?:\+{identifier}(?:\.{identifier})*)?", version, flags=re.ASCII)
    if not match:
        raise ValueError("VERSION must contain one valid SemVer version")
    if any(int(part) > 65535 for part in match.group(1, 2, 3)):
        raise ValueError("Windows version components must be <= 65535")
    prerelease = match.group(4)
    if prerelease and any(part.isdigit() and len(part) > 1 and part.startswith("0")
                          for part in prerelease.split(".")):
        raise ValueError("Numeric prerelease identifiers must not have leading zeroes")
    return version, bool(prerelease)


def check_build(platform, version, prerelease, commit):
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    if head != commit or subprocess.check_output(["git", "status", "--porcelain"]):
        raise ValueError(f"{platform}: expected a clean checkout at {commit}")
    expected = {"version": version, "pointer_size": "8"}
    if platform == "windows":
        config = Path("build/release-mingw/packaging-config.json")
        expected.update(compiler_id="GNU", qt_version="6.8.3", prerelease="TRUE" if prerelease else "FALSE")
    else:
        config = Path("cmake-build-linux-release/linux-packaging-config.json")
        expected.update(system_name="Linux", qt_version="6.8.2", debian_version=read_debian_version())
    values = json.loads(config.read_text(encoding="utf-8"))
    for key, value in expected.items():
        if values.get(key) != value:
            raise ValueError(f"{platform}: unexpected {key}: {values.get(key)!r}, expected {value!r}")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read_debian_version():
    # Reuse the project's encoding, including mixed prerelease identifiers and build metadata.
    with tempfile.TemporaryDirectory(prefix="foradeck-version-") as temporary:
        directory = Path(temporary)
        result = directory / "version.txt"
        script = directory / "version.cmake"
        source = Path("cmake/version.cmake").resolve().as_posix()
        script.write_text(f'include([==[{source}]==])\n'
                          f'file(WRITE [==[{result.as_posix()}]==] "${{FORADECK_DEBIAN_VERSION}}")\n',
                          encoding="utf-8")
        subprocess.run(["cmake", "-P", str(script)], check=True)
        return result.read_text(encoding="utf-8")


def check_sums(directory, names):
    entries = {}
    for line in (directory / "SHA256SUMS.txt").read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([^/\\]+)", line)
        if not match or match[2] in entries:
            raise ValueError(f"Invalid or duplicate checksum entry: {line!r}")
        entries[match[2]] = match[1]
    if set(entries) != set(names):
        raise ValueError(f"Unexpected package list in {directory}/SHA256SUMS.txt")
    for name, expected in entries.items():
        path = directory / name
        if not path.is_file() or path.is_symlink() or path.stat().st_size == 0 or digest(path) != expected:
            raise ValueError(f"Missing, empty or corrupt package: {path}")


def assemble(artifacts, output, version, commit):
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("Expected a full source commit SHA")
    windows = artifacts / "windows"
    linux = artifacts / "linux"
    debian_version = read_debian_version()
    windows_names = [f"Fora.Deck-{version}-windows-x64-mingw-{suffix}"
                     for suffix in ("portable.zip", "setup.exe")]
    linux_names = [f"Fora.Deck-{version}-linux-x86_64.AppImage", f"foradeck_{debian_version}_amd64.deb"]
    check_sums(windows, windows_names)
    check_sums(linux, linux_names)
    root = windows_names[0].removesuffix(".zip")
    with zipfile.ZipFile(windows / windows_names[0]) as archive:
        if any(name.lower().endswith((".pdb", ".ilk", ".obj")) for name in archive.namelist()):
            raise ValueError("Debug/intermediate files in portable ZIP")
        if f"{root}/foradeck.exe" not in archive.namelist():
            raise ValueError("Missing portable executable")
        if any(Path(name).name.lower() == "build-info.json" for name in archive.namelist()):
            raise ValueError("Unexpected build-info.json in portable ZIP")
    deb = linux / linux_names[1]
    for field, expected in (("Package", "foradeck"), ("Version", debian_version), ("Architecture", "amd64")):
        actual = subprocess.check_output(["dpkg-deb", "--field", str(deb), field], text=True).strip()
        if actual != expected:
            raise ValueError(f"DEB {field} mismatch: {actual!r}")
    output.mkdir(parents=True, exist_ok=False)
    for directory, names in ((windows, windows_names), (linux, linux_names)):
        for name in names:
            shutil.copyfile(directory / name, output / name)
    names = sorted(windows_names + linux_names)
    (output / "SHA256SUMS.txt").write_text(
        "".join(f"{digest(output / name)}  {name}\n" for name in names), encoding="ascii")
    check_sums(output, names)
    print(f"Verified four packages from {commit}; upload directory: {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("version", "windows", "linux", "assemble"))
    parser.add_argument("--artifacts", type=Path, default=Path("artifacts"))
    parser.add_argument("--output", type=Path, default=Path("release-upload"))
    options = parser.parse_args()
    version, prerelease = read_version(Path("VERSION"))
    if options.command == "version":
        outputs = f"version={version}\ntag=v{version}\nprerelease={str(prerelease).lower()}\n"
        print(outputs, end="")
        if "GITHUB_OUTPUT" in os.environ:
            with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as stream:
                stream.write(outputs)
    elif options.command in ("windows", "linux"):
        check_build(options.command, version, prerelease, os.environ["SOURCE_SHA"])
    else:
        assemble(options.artifacts, options.output, version, os.environ["SOURCE_SHA"])


if __name__ == "__main__":
    main()
