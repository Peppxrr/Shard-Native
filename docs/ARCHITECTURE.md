# Architecture

Shard is three C++20 programs. Why it is built this way is in [DECISIONS.md](DECISIONS.md), the rules of capturing in [CAPTURE.md](CAPTURE.md).

## Programs

1. `shardcore` captures, encodes, replays and records. Its first line on stdout is `PORT <n>`; on that port it serves JSON-RPC 2.0 over a WebSocket on `127.0.0.1`. Connections with an `Origin` header are refused, because any web page could otherwise send commands. On Windows a small supervisor process owns it, so that nothing survives a killed app.
2. `shard` is the app. It starts and supervises `shardcore` (`ui/src/services/core_client.*`), restarts it after a crash and reads its log.
3. `shard-export` renders one export and exits (`export/PROTOCOL.md`).

Separate programs keep the picture of the app and the recording apart: a hung window never costs a clip, a crashed driver in the core never closes the editor, and *Recording priority* can run the core alone with administrator rights.

## Source

```
shared/   contract (settings, RPC, events), settings.json, library.db, storage policy, theme rules
core/     shardcore
media/    shard_media: reading, playing and previewing clips; used by the app and the export worker
export/   shard-export and its client
ui/       shard
```

`shared/include/shard/contract/` is the one place that defines settings, RPC methods and events; core and app both build on it. Pure rules live in headers without OS or GPU code and have their own tests.

### core/src

| Folder | |
| --- | --- |
| `.` | config, log, server, JSON-RPC, game detection and sessions, performance monitor |
| `media/` | the media clock, packets, the interface between encoder and its readers |
| `gpu/`, `compositor/` | the device, the scene, the render thread that draws and paces frames |
| `capture/` | subjects, sources, health and recovery; `windows/hook/` speaks the protocol of the signed OBS hook, `windows/wgc_source.cpp` is Windows.Graphics.Capture |
| `encode/` | encoder choice, one shared video session, fan-out to replay and recording |
| `audio/` | capture streams, placement on the media clock, mixing, isolation of single apps, AAC |
| `replay/`, `record/` | the buffer in RAM, cutting clips, fragmented MP4 |
| `platform/` | processes, windows, launchers, shortcuts, monitors, priority task |

A frame goes hook or window → compositor (NV12 surface of the encoder) → encoder → packets → replay and recording. It stays on the GPU until it is encoded. Sound runs beside it on the same clock, and neither waits for the other.

### ui/src

| Folder | |
| --- | --- |
| `platform/` | window, tray, single instance, dialogs, notifications, keyboard hook |
| `render/` | RmlUi renderer: Direct3D 11, OpenGL 3, and one on the CPU for tests |
| `runtime/` | the loop, pages, popups, text input; see [UI-RUNTIME.md](UI-RUNTIME.md) |
| `widgets/` | buttons, menus, selects, sliders, dialogs, notices |
| `services/` | the app without pixels: settings, library, storage, core client, hotkeys, notifications, sounds, diagnostics. `app_services.h` is the interface; `fake_services.cpp` implements it with sample data for tests and pictures |
| `app/` | sidebar and pages |
| `editor/` | editing model, timeline, player, export |
| `themes/` | finding, translating and loading themes |
| `update/` | updater and the move from the old app |

`ui/assets` holds markup, style sheets, icons, fonts and sounds. The window sleeps while nothing changes; a tick only lays out and draws what is dirty. Work that can take time runs on workers and posts its result back to the UI thread.

## OS code

OS headers appear only in `platform/{windows,linux}` and `<part>/{windows,linux}`, behind a header without them. CMake compiles exactly one of the two.

## Data

Everything the user has stays readable by both apps and in the same place (`%APPDATA%\Shard`, `~/.config/Shard`): `settings.json` with the old names and upgrade rules, `library.db` with the old schema plus added columns, `games.json` version 9, and `Themes`. Tests open files written by the old app.

## Build

`VERSION` is the only version number. CMake presets `windows-*` and `linux-*` use Ninja and vcpkg with a pinned baseline; FFmpeg and Velopack are fetched by hash ([DEPENDENCIES.md](DEPENDENCIES.md)). Configuring runs the check of the signed hook files and fails when one differs. `scripts/package.*` makes the packages ([RELEASING.md](RELEASING.md)).
