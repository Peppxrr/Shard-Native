<p align="center">
  <img src="docs/images/icon.png" alt="" width="96" height="96">
</p>

<h1 align="center">Shard</h1>

<p align="center">
  <strong>Save the moment you just played.</strong><br>
  A local game clipper for Windows with an instant replay buffer, a real clip editor and exports that fit a size limit.
</p>

<p align="center">
  <a href="https://github.com/Peppxrr/Shard-Native/releases/latest"><b>Download for Windows</b></a> ·
  <a href="CHANGELOG.md">What's new</a> ·
  <a href="docs/THEMES.md">Make a theme</a> ·
  <a href="https://github.com/Peppxrr/Shard-Native/issues">Report a bug</a>
</p>

<p align="center">
  <img src="docs/images/editor.png" alt="The editor: a clip in the player, its export settings and audio tracks on the right, the timeline below" width="900">
</p>

Shard keeps the last few minutes of your game in memory while you play. Press a key and the moment is saved as a clip. Trim it, cut it up, mix its audio tracks and export a file that fits Discord's upload limit, all on your own PC. There is no account, no cloud and no telemetry.

This is the native version, written in C++20. It replaces the [Electron app](https://github.com/Peppxrr/Shard) and keeps its settings, clips, games and themes.

> [!WARNING]
> Shard is developed with extensive AI assistance and is still early software. Expect bugs and rough edges, and please [report problems](https://github.com/Peppxrr/Shard-Native/issues).

## Features

**Instant replays**
- A replay buffer in RAM (10 minutes or 2 GB by default) runs in the background. **F8** saves the last minute, **F9** the last five, **F10** starts and stops a full recording. Shortcuts and lengths are yours to change.
- A saved clip is confirmed with a small popup over the game, a Windows notification or a sound.

**Game capture that keeps working**
- Finds running games by itself, launcher titles included, and follows the one you play. Or record the desktop only, or games only.
- Uses OBS Studio's official signed Game Capture hook first and Windows Graphics Capture where a game does not allow it. When the hook shows black or frozen pictures, Shard changes over and returns when it recovers.
- Records on the graphics card with NVIDIA NVENC, AMD AMF or Intel Quick Sync (H.264, HEVC and AV1, as far as the card can), or with x264 and x265 on the processor.
- *Recording priority* keeps recordings smooth while a game uses all of the GPU, and makes shortcuts work in games that run as administrator.

**Audio on separate tracks**
- The desktop, microphones and single apps each get their own track. An app with its own track, such as Discord or Spotify, is kept out of the desktop track.

**A tidy library**
- Search, sort and filter clips, recordings and edits. Mark favorites, rename in place, drag clips straight into Discord or a browser.
- Automatic cleanup removes the oldest ordinary clips above your limit. Favorites, recordings, very large videos, clips of the last 24 hours and the five newest always stay ([how it decides](docs/STORAGE.md)).
- Imports clips from Medal.

**An editor made for clips**
- Move, trim and split on a real timeline, leave gaps on purpose, undo everything. Audio stays linked to the video until you separate it.
- Exports aim for quality first and lower the bitrate or resolution only when the file would go over your limit. A plain trim copies the video instead of encoding it again and takes about two seconds for a minute.

**Yours to change**
- Default, OLED and Midnight are built in. [Themes](docs/THEMES.md) change colors, fonts, icons, pictures and where the parts of the window are, and themes written for the Electron app still work.
- Fills any window, from a quarter of the screen to 32:9.

<p align="center">
  <img src="docs/images/library.png" alt="The library: clips grouped by day, with the selected one playing in a pane on the right" width="900">
</p>
<p align="center">
  <img src="docs/images/capture.png" alt="The Capture page: the running game, the replay buffer as a timeline and the newest clips" width="900">
</p>
<p align="center"><sub>Pictures with made-up games and generated clips.</sub></p>

## Compared with the Electron app

| | Electron 0.1.17 | Native |
| --- | ---: | ---: |
| Installed size | 400 MB | 126 MB |
| Memory of the interface | 632 MB | 84 MB, 72 MB in the tray |
| Trimming a one minute clip | 7.2 s | 1.9 s |
| A one minute clip into 10 MB | 44 s, and it failed | 16 s |

Measured on one PC. How, and everything that did not get faster, is in [Benchmarks](docs/BENCHMARKS.md).

## Install

1. Download **`Shard-win-Setup.exe`** from the [latest release](https://github.com/Peppxrr/Shard-Native/releases/latest). It installs for your user account and needs no administrator. **`Shard-win-Portable.zip`** runs from any folder instead.
2. Shard is not code-signed yet, so SmartScreen may warn on the first start. If you downloaded it from this repository, choose **More info → Run anyway**.
3. Play something, press **F8** and open the **Library**.

You need 64-bit Windows 10 (version 1903 or newer) or Windows 11 and a graphics card with Direct3D 11. Separate tracks for single apps need Windows 10 version 2004.

**Coming from the Electron app?** Just install this one. On its first start it backs up your settings and library, removes the old app and carries on where you were. To go back, install the old version again: your files stay in place. [Moving between the two](docs/MOVING.md) has the details.

**Uninstalling** asks what to keep: everything, only your clips, or nothing.

Settings, the library and your clips are in `%APPDATA%\Shard`, unless you choose another folder for clips.

## Privacy

- Capturing, the library, editing and exporting happen on your PC. Nothing is uploaded.
- No account, no analytics, no telemetry.
- Shard goes online for two things: to look for updates on GitHub (at the start and every 12 hours; nothing is downloaded until you click), and to load files that a theme you installed and selected takes from the web.
- The capture service only listens on `127.0.0.1` and refuses requests from web pages.

## Limits

- Windows is the supported system. The Linux side (Fedora, KDE Plasma on Wayland) is written but has not been built and tried yet. [Help is welcome](docs/LINUX.md).
- Some games block capture hooks, often because of anti-cheat. Shard uses window capture for them where Windows allows it, and never tries to get around anti-cheat.
- AMD and Intel encoders follow their documentation but have not been measured on real cards yet. Reports help.
- The interface is in English.

## How it works

```mermaid
flowchart LR
    Game[Game or desktop] --> Capture[Signed OBS hook or Windows Graphics Capture]
    Capture --> Encoder[GPU encoder]
    Encoder --> Ring[Replay buffer in RAM]
    Encoder --> Recording[MP4 recording]
    Ring --> Clips[Saved clips]
    Core[shardcore] <-->|WebSocket on 127.0.0.1| App[shard]
    App --> Library[SQLite library]
    App --> Export[shard-export]
```

| Program | What it does |
| --- | --- |
| `shard` | The app: window, tray, library, editor, settings, themes, updates (SDL3 and RmlUi) |
| `shardcore` | Captures, encodes, replays and records |
| `shard-export` | Renders an edited clip, started for one export at a time |

They are separate programs so that a crash in one leaves the others alone. There is no browser engine and no libobs in it: of OBS Studio, Shard ships the official signed hook files, unchanged, and checks their hashes and signatures in every build. [Architecture](docs/ARCHITECTURE.md) goes on from here.

## Build from source

You need CMake 3.28, Ninja, Git, the Visual Studio 2022 Build Tools (or newer) with *Desktop development with C++* and Windows SDK 10.0.26100, and a bootstrapped [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` pointing at it.

```powershell
git clone https://github.com/Peppxrr/Shard-Native.git
cd Shard-Native
powershell -File scripts/build.ps1
build/windows-release/ui/shard.exe
```

A build from source keeps its data in `build/<preset>/user-data`, changes nothing on the system and records only games you add on the Games page, so it can be tried next to an installed Shard. [Contributing](CONTRIBUTING.md) has the everyday commands and [Verification](docs/VERIFYING.md) the tests. For Linux see [Linux](docs/LINUX.md).

## More

[Documentation](docs/README.md) · [Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [Working with AI agents](AGENTS.md)

## License

GNU GPL v2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). Shard contains code ported from OBS Studio and ships its official signed hook files; it is not affiliated with or endorsed by the OBS Project. The bundled FFmpeg is an unmodified GPL build. Icons come from [Feather](https://github.com/feathericons/feather) (MIT) and [Lucide](https://github.com/lucide-icons/lucide) (ISC), the font is [Inter](https://github.com/rsms/inter) (OFL).
