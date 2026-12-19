# Working on Shard with an AI agent

Rules and workflow for coding agents such as Claude Code, Codex or Cursor. People are welcome to follow them too. [CONTRIBUTING.md](CONTRIBUTING.md) has the general part; this file has what is easy to get wrong.

Shard is a local game clipper in C++20. It is three programs: `shardcore` captures, encodes, replays and records and serves JSON-RPC on a local WebSocket; `shard` is the app (SDL3 and RmlUi); `shard-export` renders exports. [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) has the map of the code, [docs/README.md](docs/README.md) the list of documents.

## Rules that always hold

Capture files

- Never rebuild, change or re-sign anything in `vendor/obs-hook-payload/`. The check of its hashes and signatures runs when CMake configures. Never skip or weaken it, and no other integrity check either.
- Never try to get around anti-cheat. Where the hook is blocked, window capture takes over.

User data

- `settings.json`, `library.db`, `games.json` and `Themes` in `%APPDATA%\Shard` (`~/.config/Shard`) belong to the user and are shared with the old Electron app. Keep the formats readable by both, migrate forward only, and add columns instead of changing them.
- Tests and trial runs use a folder of their own: `--user-data <dir>` for the app, `--config-dir <dir>` for the core. Never point them at the real one.
- Nothing is sent anywhere. The network is for update checks and for files of the selected theme.

Interfaces

- `shared/include/shard/contract/` defines settings, RPC methods and events once for all programs. A change there goes together with the core's handlers, the app, the tests and the documents.
- Headers between subsystems (`core/src/*/*.h`, `media/include/`) have several implementers. Change them with all callers in the same change.
- The hooks, tokens and icon names in [docs/THEME-API.md](docs/THEME-API.md) are public. Entries are only added.
- `PORT <n>` is the first line `shardcore` writes to stdout. Everything else goes to stderr through `log.h`. Code in capture, GPU, audio and encoder callbacks only queues messages and never waits.

Code

- No libobs, Electron, browser engine or JavaScript runtime. FFmpeg is linked as a library.
- Code for one system lives in `platform/{windows,linux}/` or `<part>/{windows,linux}/` behind a header without OS types. Think of both systems in every change. Where one cannot do something, let it degrade with a message and note it in [docs/LINUX.md](docs/LINUX.md).
- RAII, a mutex for shared state, atomics only for simple flags, and otherwise the style of the files around.
- Comments say why, in plain English, for someone who has only the code. No notes about a chat, a ticket or who wrote it.
- Check the license of code you want to copy before you copy it, and APIs against their current documentation instead of your memory.

Repository

- Not committed: `build/`, `dist/`, `tmp/`, `vcpkg_installed/`, fetched dependencies, logs, personal paths, keys.
- `VERSION` is the only version number. Do not change it, tag, push or publish unless the person you work for asks for it.

## Workflow

1. **Read first.** Search narrowly, read the code that is there, then the document of that part. Where a document and the code disagree, the code is right; fix the document in the same change.
2. **Find the rule behind it.** Many odd looking lines in capture and replay fix a real game. [docs/CAPTURE.md](docs/CAPTURE.md) and [docs/DECISIONS.md](docs/DECISIONS.md) have the reasons. Do not simplify them away without one.
3. **Change one thing.** Keep the change as small as the problem, remove what it makes unnecessary, and add a test that fails without it.
4. **Check it.** Build the target and run its tests, then the scope (below). For the interface, render pictures and look at them.
5. **Update the documents** of what changed, and `CHANGELOG.md` when a user would notice.
6. **Report honestly**: what changed, what ran with which result, what was not tested and why.

### Build and test

```powershell
powershell -File scripts/build.ps1                               # first build
powershell -File scripts/dev.ps1 -Target shard_shared_tests -Test shard_shared
powershell -File scripts/verify.ps1 -Scope core,shared,ui        # or media, release
```

| You changed | Run |
| --- | --- |
| `shared/` | `shared`, and the parts that use it |
| `core/` | `core`; for capture, replay or encoders also the scenarios in [docs/VERIFYING.md](docs/VERIFYING.md) |
| `ui/` | `ui`, and pictures of the pages |
| `media/`, `export/` | `media` |
| packaging, workflows, dependencies | `release` |

A check that passed counts until the code it covers changes. Logs are in `tmp/verify/`.

### Pictures of the interface

No window, no focus, no GPU needed:

```powershell
build/windows-release/ui/shard.exe --user-data tmp/ui --scenario recording --route library --size 1600x900 --screenshot tmp/library.png
```

`--scenario` picks sample data, `--route` the page (`capture`, `library?clip=clip-1`, `editor?clip=clip-1`, `games`, `settings`). Look at narrow (640x440), normal (1600x900) and ultrawide (3440x1440). [docs/UI-DESIGN.md](docs/UI-DESIGN.md) says how it should look.

### On a PC that somebody uses

- Window tests, capture scenarios and hook tests open windows, take the focus, play beeps or load the GPU. Ask before you run them, and never while a game is running.
- Never hook a program you did not start, and end only processes you started.
- Do not run installers or uninstallers outside of a virtual machine.

### Several agents at once

Give each one a git worktree and a part of its own. `scripts/dev.ps1` in a worktree uses the dependencies of the main checkout, so nothing is downloaded twice. Two agents never write the same files, and changes of `shared/include/shard/contract/` go first, alone.
