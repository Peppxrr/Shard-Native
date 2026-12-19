#!/usr/bin/env python3
"""Writes THIRD-PARTY-NOTICES.txt for a packaged app from packaging/third-party.json.

Licence texts of vcpkg components come from the installed tree that was
linked (share/<port>/copyright) and their versions from vcpkg's status file,
so the notice cannot drift from the binaries. A missing text is an error.

Usage: make_notices.py --platform windows|linux --vcpkg <vcpkg_installed/<triplet>>
                       [--ffmpeg <vendor/ffmpeg/bin>] --out <file>
"""

import argparse
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def vcpkg_versions(installed):
    """Port name -> version from vcpkg's status database."""
    status = installed.parent / "vcpkg" / "status"
    versions, entry = {}, {}
    for line in status.read_text(encoding="utf-8").splitlines() + [""]:
        if not line.strip():
            if entry.get("Package") and "Feature" not in entry and "install ok installed" in entry.get("Status", ""):
                version = entry.get("Version", "")
                if entry.get("Port-Version", "0") != "0":
                    version += "#" + entry["Port-Version"]
                versions[entry["Package"]] = version
            entry = {}
            continue
        key, _, value = line.partition(":")
        entry[key.strip()] = value.strip()
    return versions


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--platform", choices=["windows", "linux"], required=True)
    parser.add_argument("--vcpkg", type=pathlib.Path, required=True)
    parser.add_argument("--ffmpeg", type=pathlib.Path)
    parser.add_argument("--out", type=pathlib.Path, required=True)
    arguments = parser.parse_args()

    config = json.loads((ROOT / "packaging" / "third-party.json").read_text(encoding="utf-8"))
    versions = vcpkg_versions(arguments.vcpkg)
    problems = []
    parts = [
        "THIRD-PARTY NOTICES",
        "===================",
        "",
        "Shard is free software under the GNU General Public License version 2",
        "(LICENSE). It includes the third-party components below. Each entry names",
        "the files that contain it, its licence and the full licence text.",
        "",
    ]
    for component in config["components"]:
        if arguments.platform not in component.get("platforms", ["windows", "linux"]):
            continue
        texts = []
        version = component.get("version", "")
        if "vcpkg" in component:
            port = component["vcpkg"]
            version = versions.get(port)
            if version is None:
                problems.append(f"{port} is not installed in {arguments.vcpkg}")
                continue
            copyright_file = arguments.vcpkg / "share" / port / "copyright"
            if not copyright_file.is_file():
                problems.append(f"no licence text for {port}: {copyright_file}")
                continue
            texts.append((f"share/{port}/copyright", copyright_file.read_text(encoding="utf-8", errors="replace")))
        for name in component.get("texts", []):
            path = ROOT / name
            if not path.is_file():
                problems.append(f"no licence text for {component['name']}: {path}")
                continue
            texts.append((name, path.read_text(encoding="utf-8", errors="replace")))
        if component.get("ffmpegLicenses"):
            folder = arguments.ffmpeg and arguments.ffmpeg.parent / "licenses"
            if folder and folder.is_dir():
                for path in sorted(p for p in folder.rglob("*") if p.is_file()):
                    texts.append((str(path.relative_to(folder.parent)), path.read_text(encoding="utf-8", errors="replace")))
            else:
                # Revision 1 of Shard's FFmpeg archive predates the licences
                # folder; scripts/ffmpeg/build-windows.sh adds it from the next
                # revision on.
                texts.append(("(not in this FFmpeg archive)",
                              "The licence files of these packages are published with their sources at\n"
                              "https://repo.msys2.org/mingw/sources/ and in each upstream project.\n"))
        if version and version.startswith("from FFmpeg-README") and arguments.ffmpeg:
            readme = (arguments.ffmpeg / "README.txt").read_text(encoding="utf-8", errors="replace")
            version = readme.splitlines()[0]
        parts += [
            "-" * 78,
            f"{component['name']} {version}".rstrip(),
            f"Licence: {component['license']}",
            f"Project: {component['url']}",
            "In: linked into the executables" if arguments.platform == "linux" and "vcpkg" in component
            else f"In: {component['files']}",
        ]
        for source, text in texts:
            parts += ["", f"--- {source} ---", text.rstrip()]
        parts.append("")
    if problems:
        sys.exit("make_notices: " + "\n  ".join(problems))
    arguments.out.write_text("\n".join(parts) + "\n", encoding="utf-8", newline="\n")
    print(f"wrote {arguments.out} ({arguments.out.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
