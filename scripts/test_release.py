#!/usr/bin/env python3
"""Tests scripts/release.py with made-up files and a GitHub that is a class.

Usage: python -I scripts/test_release.py
"""

import contextlib
import hashlib
import io
import json
import pathlib
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import release as tool  # noqa: E402

VERSION = "0.2.1"
TAG = "v0.2.1"


class FakeGitHub:
    def __init__(self, folder):
        self.folder, self.releases, self.log, self.interfere = folder, {}, [], None

    def add(self, tag, files, draft=False):
        store = self.folder / tag
        store.mkdir(parents=True)
        for name, content in files.items():
            (store / name).write_bytes(content)
        self.releases[tag] = {"draft": draft, "store": store}

    def view(self, tag=None):
        if tag is None:
            public = [name for name, data in self.releases.items() if not data["draft"]]
            if not public:
                return None
            tag = max(public, key=lambda name: tool.numbers(name[1:]))
        if tag not in self.releases:
            return None
        data = self.releases[tag]
        assets = [{"name": path.name, "size": path.stat().st_size} for path in data["store"].iterdir()]
        return {"tagName": tag, "isDraft": data["draft"], "isPrerelease": False, "assets": assets}

    def download(self, tag, names, folder):
        for name in names:
            path = self.releases[tag]["store"] / name
            if not path.is_file():
                raise tool.ReleaseError(f"no asset {name}")
            shutil.copyfile(path, folder / name)

    def create_draft(self, tag, notes):
        self.log.append("draft")
        self.add(tag, {}, draft=True)

    def upload(self, tag, files):
        assert self.releases[tag]["draft"], "changed a public release"
        self.log.append("upload")
        for file in files:
            shutil.copyfile(file, self.releases[tag]["store"] / file.name)
        if self.interfere:
            self.interfere(self.releases[tag])

    def publish(self, tag, notes):
        self.log.append("publish")
        self.releases[tag]["draft"] = False


def sha(content):
    return hashlib.sha256(content).hexdigest()


def checksums(files):
    return "".join(f"{sha(content)}  {name}\n" for name, content in files.items()).encode()


class ReleaseTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="shard-release-test-")
        self.addCleanup(temporary.cleanup)
        self.dir = pathlib.Path(temporary.name)
        self.github = FakeGitHub(self.dir / "github")
        quiet = contextlib.redirect_stdout(io.StringIO())
        quiet.__enter__()
        self.addCleanup(quiet.__exit__, None, None, None)

    def refuses(self, reason, function, *arguments):
        with self.assertRaisesRegex(tool.ReleaseError, reason):
            function(*arguments)

    def fill(self, name, files):
        folder = self.dir / name
        folder.mkdir(parents=True)
        for file, content in files.items():
            (folder / file).write_bytes(content)
        (folder / "SHA256SUMS.txt").write_bytes(checksums(files))
        return folder

    def platform(self, channel, change=lambda files: None):
        suffix = "" if channel == "win" else "-linux"
        package = f"package for {channel}".encode()
        feed = {"Assets": [
            {"PackageId": "Shard", "Version": "0.2.0", "Type": "Full", "FileName": f"Shard-0.2.0{suffix}-full.nupkg",
             "Size": 3, "SHA256": sha(b"old")},
            {"PackageId": "Shard", "Version": VERSION, "Type": "Full", "FileName": f"Shard-{VERSION}{suffix}-full.nupkg",
             "Size": len(package), "SHA256": sha(package).upper()}]}
        files = {f"Shard-{VERSION}{suffix}-full.nupkg": package}
        files.update({"Shard-win-Setup.exe": b"setup", "Shard-win-Portable.zip": b"zip"} if channel == "win"
                     else {"Shard.AppImage": b"image"})
        files[f"releases.{channel}.json"] = json.dumps(feed).encode("utf-8-sig")
        change(files)
        return files

    def assembled(self):
        out = self.dir / "all"
        tool.assemble(VERSION, [self.fill("win", self.platform("win"))], out,
                      self.fill("linux", self.platform("linux")))
        return out

    def test_downloads_are_named(self):
        # Without a name, download-artifact makes a folder for each build only
        # when there are several, so the next step looks in the wrong place.
        for workflow in (tool.ROOT / ".github/workflows").glob("*.yml"):
            steps = workflow.read_text(encoding="utf-8").split("\n      - ")
            for step in steps:
                if "actions/download-artifact@" in step:
                    self.assertRegex(step, r"\n {10}name: \S", workflow.name)

    def test_preflight(self):
        self.github.add("v0.2.0", {})
        tool.preflight(self.github, TAG, VERSION)
        self.refuses("does not fit", tool.preflight, self.github, "v0.2.2", VERSION)
        self.refuses("not a release version", tool.preflight, self.github, "v0.2.1-beta", "0.2.1-beta")
        self.refuses("not newer", tool.preflight, self.github, "v0.1.19", "0.1.19")
        self.github.add(TAG, {}, draft=True)
        tool.preflight(self.github, TAG, VERSION)
        self.github.releases[TAG]["draft"] = False
        self.refuses("already published", tool.preflight, self.github, TAG, VERSION)

    def test_previous(self):
        tool.previous(self.github, "win", self.dir / "none")  # the first release
        self.assertEqual(list((self.dir / "none").iterdir()), [])
        feed = {"Assets": [{"Type": "Full", "Version": "0.2.0", "FileName": "Shard-0.2.0-full.nupkg"},
                           {"Type": "Delta", "Version": "0.2.0", "FileName": "Shard-0.2.0-delta.nupkg"}]}
        self.github.add("v0.2.0", {"releases.win.json": json.dumps(feed).encode("utf-8-sig"), "Shard-0.2.0-full.nupkg": b"p"})
        tool.previous(self.github, "win", self.dir / "some")
        self.assertEqual(sorted(path.name for path in (self.dir / "some").iterdir()), ["Shard-0.2.0-full.nupkg", "releases.win.json"])
        feed["Assets"][0]["FileName"] = "../evil.nupkg"
        (self.github.releases["v0.2.0"]["store"] / "releases.win.json").write_text(json.dumps(feed))
        self.refuses("unsafe file name", tool.previous, self.github, "win", self.dir / "unsafe")

    def test_assemble(self):
        out = self.assembled()
        self.assertEqual(set(tool.read_checksums(out / "SHA256SUMS.txt")), {path.name for path in out.iterdir()} - {"SHA256SUMS.txt"})
        self.refuses("is not empty", tool.assemble, VERSION, [], out)

        def attempt(reason, change):
            number = len(list(self.dir.iterdir()))
            files = self.platform("win", change)
            sources = [self.fill(f"win{number}", files)]
            self.refuses(reason, tool.assemble, VERSION, sources, self.dir / f"out{number}", self.dir / "linux")

        attempt("missing release files: Shard-win-Setup.exe", lambda files: files.pop("Shard-win-Setup.exe"))
        attempt("does not match releases.win.json", lambda files: files.update({f"Shard-{VERSION}-full.nupkg": b"package for wix"}))
        attempt("lists the newer 0.2.2", lambda files: files.update(
            {"releases.win.json": files["releases.win.json"].replace(b'"0.2.0"', b'"0.2.2"')}))
        attempt("comes from two folders", lambda files: files.update({"Shard.AppImage": b"x"}))
        stray = self.fill("stray", self.platform("win"))
        (stray / "extra.txt").write_text("x")
        self.refuses("differ", tool.assemble, VERSION, [stray], self.dir / "stray-out")

        # Windows alone, as in the first release. A Linux build has to be whole.
        windows = [self.dir / "win"]
        tool.assemble(VERSION, windows, self.dir / "windows-only")
        self.assertFalse([path.name for path in (self.dir / "windows-only").iterdir() if "linux" in path.name or "AppImage" in path.name])
        part = self.fill("part", self.platform("linux", lambda files: files.pop("Shard.AppImage")))
        self.refuses("missing release files: Shard.AppImage", tool.assemble, VERSION, windows, self.dir / "half", part)

    def test_publish(self):
        folder = self.assembled()
        notes = self.dir / "notes.md"
        notes.write_text("notes")
        self.github.interfere = lambda release: (release["store"] / "Shard.AppImage").write_bytes(b"cut")
        self.refuses("not uploaded completely", tool.publish, self.github, TAG, VERSION, folder, notes)
        self.assertEqual(self.github.log, ["draft", "upload"])
        self.assertTrue(self.github.releases[TAG]["draft"])
        self.github.interfere = None

        image = (folder / "Shard.AppImage").read_bytes()
        (folder / "Shard.AppImage").write_bytes(b"changed")
        self.refuses("Shard.AppImage does not match", tool.publish, self.github, TAG, VERSION, folder, notes)
        self.assertEqual(self.github.log, ["draft", "upload"])
        (folder / "Shard.AppImage").write_bytes(image)

        # Running again finishes the draft.
        tool.publish(self.github, TAG, VERSION, folder, notes)
        self.assertEqual(self.github.log, ["draft", "upload", "upload", "publish"])
        self.assertFalse(self.github.releases[TAG]["draft"])

        before = list(self.github.log)
        self.refuses("already published", tool.publish, self.github, TAG, VERSION, folder, notes)
        self.refuses("does not fit", tool.publish, self.github, "v0.2.2", VERSION, folder, notes)
        self.assertEqual(self.github.log, before)

    def test_publish_never_moves_latest_back(self):
        folder = self.assembled()
        notes = self.dir / "notes.md"
        notes.write_text("notes")
        # A newer release appears while the files are uploaded.
        self.github.interfere = lambda release: self.github.add("v0.2.2", {})
        self.refuses("0.2.1 is not newer than the latest release 0.2.2", tool.publish, self.github, TAG, VERSION, folder, notes)
        self.assertEqual(self.github.log, ["draft", "upload"])

        # Later the failed job is run again: nothing is even uploaded.
        self.github.interfere = None
        self.refuses("not newer", tool.publish, self.github, TAG, VERSION, folder, notes)
        self.assertEqual(self.github.log, ["draft", "upload"])
        self.assertTrue(self.github.releases[TAG]["draft"])

    def test_publish_refuses_a_foreign_draft(self):
        folder = self.assembled()
        notes = self.dir / "notes.md"
        notes.write_text("notes")
        self.github.add(TAG, {"Other.exe": b"x"}, draft=True)
        self.refuses("holds other files", tool.publish, self.github, TAG, VERSION, folder, notes)
        self.assertNotIn("publish", self.github.log)


if __name__ == "__main__":
    unittest.main()
