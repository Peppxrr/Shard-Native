# Releasing Shard

## Versions

`VERSION` is the single source (`major.minor.patch`, for example `0.2.0`). CMake reads it for all executables and Windows version resources; tags are `v<version>`. No four-part versions, no suffixes, no `+metadata`. It stays above 0.1.x, the versions of the Electron app.

The app id `Shard`, the shortcut name `Shard`, the AppUserModelID `com.shard.app` and the user data folders (`%APPDATA%\Shard`, `~/.config/Shard`) never change.

## Making a release

1. Set `VERSION`. Write the release notes as a section `## <version>` in `CHANGELOG.md`; the updater and the GitHub release show them.
2. Run `scripts/verify.* release`, commit, and push the tag `v<version>`.
3. `release.yml` does the rest:

| Job | What it does | May write |
| --- | --- | --- |
| `check` | the tag fits `VERSION`, is newer than the latest release and not public yet | no |
| `build` | both platforms: build, all tests, payload gate, package checks; then vpk with a delta against the latest release, and on Windows a real install, update and uninstall of a test program, and a check that the packed `shard.exe` can update itself | no |
| `assemble` | one folder with every file, each compared with its checksum and with the update feed; sizes in the run's summary | no |
| `publish` | the checks of `check` again, draft, upload, compare names, sizes and hashes, publish as latest | yes |

Running it again finishes a draft. It refuses to touch a public release: fix a published build with a new version. It also refuses once a newer version is the latest release, even when only the last job of an old run is started again; "latest" never goes back. Started by hand it only builds and packs, also when a tag is selected, and the files are the run's artifacts.

`scripts/check-updater.ps1` starts the packed `shard.exe` in a temporary installation. It has to answer the installer's hooks, and `shard --check-updater` has to report that the app opened the update service (`openUpdateService()` and `beforeLaunch()`, before the window). A version that cannot replace itself would leave everyone who installs it without updates, so a release build fails on it. The package tests do not ask for it.

## Files of a release

| File | For |
| --- | --- |
| `Shard-win-Setup.exe` | new installs: one click, current user only, `%LOCALAPPDATA%\Shard` |
| `Shard-win-Portable.zip` | a folder that updates itself; no shortcuts, no uninstall entry |
| `releases.win.json`, `Shard-<version>-full.nupkg`, `Shard-<version>-delta.nupkg` | the updater on Windows |
| `Shard.AppImage` | Linux, not in the first release; updates itself in place |
| `releases.linux.json`, `Shard-<version>-linux-full.nupkg`, `-delta.nupkg` | the updater on Linux |
| `SHA256SUMS.txt` | every file above |

The first release is for Windows only. `release.yml` says what to change when Linux follows.

The updater reads the feed of the **latest** release, so every release that becomes the latest must carry it. Packages are read from the release of their own version.

## Packaging

```powershell
powershell -File scripts/dev.ps1 -Reconfigure -Define SHARD_UI_USE_SOURCE_ASSETS=OFF
powershell -File scripts/package.ps1 -StageOnly     # dist/<version>/app, checked
powershell -File scripts/fetch-vpk.ps1              # once; into tmp/tools
powershell -File scripts/package.ps1                # dist/<version>/release
powershell -File scripts/test-update-roundtrip.ps1  # a test program updates itself for real
```

`scripts/package.sh` is the Linux twin (`--stage-only`, `scripts/fetch-vpk.sh`).

- `packaging/windows/layout.json` lists every file of the app folder. The script refuses a missing one, anything extra, a library that nothing uses or that is missing from the notices, and a payload that does not pass the gate. `scripts/test-package.ps1` proves it.
- `packaging/size-budget.json` holds the size limits. Raise one only on purpose.
- `packaging/third-party.json` is the source of `THIRD-PARTY-NOTICES.txt`; licence texts of vcpkg packages come from the installed tree.
- vpk 1.2.161 is pinned with its SHA-256 in `runtime-dependencies.json`. It needs the .NET 10 runtime and is not installed anywhere outside `tmp/tools`.
- The C++ runtime is in the app folder, so the installer needs no administrator and no second download.
- Nothing the user must keep may live in the install folder; updates replace it and the uninstaller deletes it.

## How an update works

- A check at startup and every 12 hours. While a game runs or something is recorded, an automatic check waits and tries again every 5 minutes.
- Nothing is downloaded until the user clicks. Then size, speed and progress are shown.
- *Update & restart* is refused while recording, exporting or playing. *Install on next launch* installs before the window and capture start, shows its progress, and gives up after 12 seconds without a network. It waits for the next launch while a game still has the capture hook of the installed version loaded.
- A failed attempt is not repeated by itself. The next start shows it, with *Update & restart* and the release page. The usual reason is a program that uses files of Shard, such as a game that was captured: Windows then cannot replace the folder.
- Where Shard may not write to its own folder (a portable copy in Program Files, `Setup.exe --installto`), updates are off and the release page is offered. Velopack would work in `%LOCALAPPDATA%\Shard` instead, which can belong to another copy.
- The notice is dismissed per version. Older and equal versions are never offered.
- Deltas are tried first; the full package is the fallback.
- `%APPDATA%\Shard\logs\updates.log`, 2 MB, one older file.

`shard.exe --update-feed <folder or http://127.0.0.1:port/>` reads another feed on the same computer. It exists for tests; nothing else can change the feed. The Updates settings name the feed while it is used, and the updated version gets the option again. Any other value, network drives included, switches updates off instead of falling back to GitHub.

## When something goes wrong

**The update was interrupted.** `Update.exe` unpacks the new version, renames `current` away and renames the new folder to `current`. If the computer loses power between the two renames, or a program blocks the second one for 30 seconds, there is no `current` folder: the shortcuts lead nowhere and Shard does not start. Run `Shard-win-Setup.exe` of any newer release again and confirm that it replaces the installation (for a portable copy: unpack the zip again). Settings, library, themes and logs are in `%APPDATA%\Shard` and clips in the clips folder, so nothing is lost. `%LOCALAPPDATA%\velopack\velopack_Shard.log` says what happened.

**Uninstalled while Recording priority was on.** Its scheduled task and the copy of the core in `%ProgramFiles%\Shard` can only be removed by an administrator. The uninstaller asks for one; without it, and after a silent uninstall, both stay. They do nothing by themselves. To remove them afterwards, delete *Recording priority …* under *Shard* in the Task Scheduler and the folder `%ProgramFiles%\Shard\RecordingPriority`, or install Shard again and switch the setting on and off.

## What protects an update

Today: HTTPS to GitHub, the SHA-256 of every package in the feed, checked after the download and again right before installing, and no downgrades. So a damaged or swapped package is refused, but **someone who can publish a release in the repository can publish an update.** Protect that account with two-factor authentication and the `v*` tags with a rule.

Shard is unsigned. Signing would add a publisher that Windows checks by itself (fewer SmartScreen and antivirus warnings) and an update check that does not depend on the GitHub account. Never make up a publisher or a certificate. If signing is added, sign only Shard's own programs and installer, never the files in `obs-hook`: their own signatures are what anti-cheat software trusts, and the payload gate checks them.

## FFmpeg

`ffmpeg.yml` builds the DLLs when a pull request changes the recipe in `scripts/ffmpeg`. Started by hand with *publish*, it uploads a prerelease; its URL and SHA-256 then go into `runtime-dependencies.json`. A published revision is never replaced: raise `revision` in `scripts/ffmpeg/build-pins.json`.

## Workflow rules

Actions are pinned by commit, the version is in the comment. Permissions are read-only except in the two publish jobs. No secrets beyond the run's own `GITHUB_TOKEN`. A release uses no build cache of other runs.

## Build machines

Windows builds run on GitHub's `windows-2022` image. Linux builds run in Fedora's container image, pinned by digest, with the RPM Fusion repository package pinned by SHA-256 in `build.yml`. That package holds the key for everything else from RPM Fusion; packages of both repositories are installed in their current versions and checked by signature. To move on:

- image: the digest of the tag `44` on <https://hub.docker.com/_/fedora/tags>;
- package: name and SHA-256 of `rpmfusion-free-release` in the index (`repodata`) of <https://download1.rpmfusion.org/free/fedora/updates/44/x86_64/>. RPM Fusion removes the old file when it publishes a new one, so the download fails then.
