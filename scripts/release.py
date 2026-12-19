#!/usr/bin/env python3
"""Steps of .github/workflows/release.yml that talk to GitHub releases.

  preflight --tag v<version>        the tag fits VERSION, is newer than the
                                    latest release and is not public yet
  previous --channel win --out DIR  feed and newest full package of the latest
                                    release, for a delta; nothing if it has none
  assemble --out DIR --from DIR..   one folder with everything, checked
  publish --tag v<version> --folder DIR --notes FILE
                                    draft, upload, compare, then publish

Only `publish` writes. It refuses a release that is already public: a
published build is fixed with a new version. Uses the gh command line tool
with GH_TOKEN and GH_REPO from the environment.
"""

import argparse
import hashlib
import json
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CHECKSUMS = "SHA256SUMS.txt"


class ReleaseError(Exception):
    pass


class GitHub:
    """The few gh commands this needs; tests replace it."""

    def _run(self, *arguments):
        return subprocess.run(["gh", *arguments], capture_output=True, text=True, encoding="utf-8")

    def _must(self, *arguments):
        result = self._run(*arguments)
        if result.returncode != 0:
            raise ReleaseError(f"gh {' '.join(arguments[:2])} failed: {result.stderr.strip()}")
        return result.stdout

    def view(self, tag=None):
        """The release of a tag, drafts included, or the latest public one."""
        arguments = ["release", "view"] + ([tag] if tag else []) + ["--json", "tagName,isDraft,isPrerelease,assets"]
        result = self._run(*arguments)
        if result.returncode != 0:
            # Anything else, such as a network error, must not look like "none".
            if "release not found" in result.stderr.lower():
                return None
            raise ReleaseError(f"gh release view failed: {result.stderr.strip()}")
        return json.loads(result.stdout)

    def download(self, tag, names, folder):
        patterns = [part for name in names for part in ("--pattern", name)]
        self._must("release", "download", tag, "--dir", str(folder), *patterns)

    def create_draft(self, tag, notes):
        self._must("release", "create", tag, "--verify-tag", "--draft", "--title", f"Shard {tag}", "--notes-file", str(notes))

    def upload(self, tag, files):
        self._must("release", "upload", tag, "--clobber", *[str(file) for file in files])

    def publish(self, tag, notes):
        self._must("release", "edit", tag, "--notes-file", str(notes), "--draft=false", "--latest")


def digest(path, name="sha256"):
    value = hashlib.new(name)
    with open(path, "rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            value.update(block)
    return value


def need(condition, message):
    if not condition:
        raise ReleaseError(message)


def numbers(version):
    need(re.fullmatch(r"\d+\.\d+\.\d+", version), f"not a release version: {version!r}")
    return tuple(int(part) for part in version.split("."))


def read_checksums(path):
    sums = {}
    for line in path.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]{64})[ ][ *]([^/\\]+)", line)
        need(match, f"unexpected line in {path}: {line!r}")
        need(match[2] not in sums, f"{match[2]} is listed twice in {path}")
        sums[match[2]] = match[1].lower()
    return sums


def asset_names(release):
    return [asset["name"] for asset in release["assets"]]


def preflight(github, tag, version):
    numbers(version)
    need(tag == f"v{version}", f"the tag {tag} does not fit VERSION {version}")
    release = github.view(tag)
    need(release is None or release["isDraft"], f"{tag} is already published; use a new version")
    latest = github.view()
    if latest:
        newest = latest["tagName"].removeprefix("v")
        need(numbers(version) > numbers(newest), f"{version} is not newer than the latest release {newest}")
    print(f"{tag} can be released")


def previous(github, channel, out):
    out.mkdir(parents=True, exist_ok=True)
    latest = github.view()
    feed = f"releases.{channel}.json"
    if not latest or feed not in asset_names(latest):
        print(f"the latest release has no {feed}; no delta package")
        return
    github.download(latest["tagName"], [feed], out)
    entries = json.loads((out / feed).read_text(encoding="utf-8-sig"))["Assets"]
    full = [entry for entry in entries if entry["Type"] == "Full"]
    need(full, f"{feed} of {latest['tagName']} lists no full package")
    name = max(full, key=lambda entry: numbers(entry["Version"]))["FileName"]
    need(re.fullmatch(r"[A-Za-z0-9._-]+", name), f"unsafe file name in {feed}: {name}")
    github.download(latest["tagName"], [name], out)
    print(f"delta against {name} of {latest['tagName']}")


def check_feed(folder, channel, version):
    """Every package the feed lists for this version is there and intact."""
    feed = json.loads((folder / f"releases.{channel}.json").read_text(encoding="utf-8-sig"))
    entries = [entry for entry in feed["Assets"] if entry["Version"] == version]
    need(any(entry["Type"] == "Full" for entry in entries), f"releases.{channel}.json has no full package for {version}")
    for entry in feed["Assets"]:
        need(numbers(entry["Version"]) <= numbers(version), f"releases.{channel}.json lists the newer {entry['Version']}")
    for entry in entries:
        package = folder / entry["FileName"]
        need(package.name == entry["FileName"] and package.is_file(), f"releases.{channel}.json lists the missing {entry['FileName']}")
        need(package.stat().st_size == entry["Size"] and digest(package).hexdigest() == entry["SHA256"].lower(),
             f"{package.name} does not match releases.{channel}.json")


def assemble(version, sources, out, linux=None):
    sources = [*sources, *([linux] if linux else [])]
    need(not out.exists() or not any(out.iterdir()), f"{out} is not empty")
    out.mkdir(parents=True, exist_ok=True)
    total = {}
    for source in sources:
        sums = read_checksums(source / CHECKSUMS)
        present = {path.name for path in source.iterdir()} - {CHECKSUMS}
        need(present == set(sums), f"{source} and its {CHECKSUMS} differ: {sorted(present ^ set(sums))}")
        for name, expected in sums.items():
            need(name not in total, f"{name} comes from two folders")
            shutil.copyfile(source / name, out / name)
            need(digest(out / name).hexdigest() == expected, f"{name} does not match {source / CHECKSUMS}")
            total[name] = expected
    required = ["Shard-win-Setup.exe", "Shard-win-Portable.zip", "releases.win.json", f"Shard-{version}-full.nupkg"]
    if linux:
        required += ["Shard.AppImage", "releases.linux.json", f"Shard-{version}-linux-full.nupkg"]
    missing = [name for name in required if name not in total]
    need(not missing, f"missing release files: {', '.join(missing)}")
    for channel in ("win", "linux") if linux else ("win",):
        check_feed(out, channel, version)
    (out / CHECKSUMS).write_text("".join(f"{total[name]}  {name}\n" for name in sorted(total)), encoding="ascii", newline="\n")
    for name in sorted(total):
        print(f"{(out / name).stat().st_size:>12,}  {name}")


def publish(github, tag, version, folder, notes):
    # Again, and not only in the first job: GitHub can run the last job of an
    # old, failed release once more on its own, and "latest" must not go back
    # to it. Every installed Shard reads its updates from the latest release.
    preflight(github, tag, version)
    files = sorted(path for path in folder.iterdir())
    sums = read_checksums(folder / CHECKSUMS)
    need({path.name for path in files} == set(sums) | {CHECKSUMS}, f"{folder} and its {CHECKSUMS} differ")
    for name, expected in sums.items():
        need(digest(folder / name).hexdigest() == expected, f"{name} does not match {CHECKSUMS}")

    # A run that stopped halfway leaves a draft, which nobody has seen.
    if github.view(tag) is None:
        github.create_draft(tag, notes)
    github.upload(tag, files)

    release = github.view(tag)
    need(release and release["isDraft"], f"{tag} is no draft any more; nothing was published")
    uploaded = {asset["name"]: asset for asset in release["assets"]}
    need(set(uploaded) == {path.name for path in files},
         f"the draft holds other files than this build: {sorted(set(uploaded) ^ {path.name for path in files})}")
    for path in files:
        asset = uploaded[path.name]
        need(asset["size"] == path.stat().st_size, f"{path.name} was not uploaded completely")
        if asset.get("digest"):
            need(asset["digest"] == f"sha256:{digest(path).hexdigest()}", f"the uploaded {path.name} differs")
    preflight(github, tag, version)  # the upload takes minutes
    github.publish(tag, notes)
    print(f"published {tag} with {len(files)} files")


def main():
    parser = argparse.ArgumentParser()
    commands = parser.add_subparsers(dest="command", required=True)
    for name, options in {"preflight": ["tag"], "previous": ["channel", "out"], "assemble": ["out"],
                          "publish": ["tag", "folder", "notes"]}.items():
        command = commands.add_parser(name)
        for option in options:
            command.add_argument(f"--{option}", required=True, type=str if option in ("tag", "channel") else pathlib.Path)
        if name == "assemble":
            command.add_argument("--from", dest="sources", nargs="+", required=True, type=pathlib.Path)
            command.add_argument("--linux", type=pathlib.Path, help="the folder of the Linux build, if it is released")
    arguments = parser.parse_args()
    version = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
    github = GitHub()
    if arguments.command == "preflight":
        preflight(github, arguments.tag, version)
    elif arguments.command == "previous":
        previous(github, arguments.channel, arguments.out)
    elif arguments.command == "assemble":
        assemble(version, arguments.sources, arguments.out, arguments.linux)
    else:
        publish(github, arguments.tag, version, arguments.folder, arguments.notes)


if __name__ == "__main__":
    try:
        main()
    except ReleaseError as error:
        sys.exit(f"release: {error}")
