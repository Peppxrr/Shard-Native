# Contributing to Shard

Thanks for helping. Bug fixes, reports with good logs, compatibility fixes, tests, documentation and focused improvements of the interface are all welcome. For something large, open an issue first, so that nobody builds it twice or in vain.

## Report a bug

Use the bug report form. The most useful thing to attach is the diagnostics file: **Settings → search for "diagnostics" → Export diagnostics**. It holds logs, file paths, game and hardware names, but no clips. Look inside before you share it. [Testing](docs/TESTING.md) explains the logs.

Security problems go [another way](SECURITY.md).

## Make a change

1. Fork the repository and create a branch for one change.
2. Build it ([README](README.md#build-from-source)) and make the change, with a test where that is possible.
3. Run the checks of the part you touched.
4. Open a pull request against `main` and say what changed, why, and what you tried.

Keep refactoring, formatting and dependency updates out of a pull request that does something else.

### Everyday commands

```powershell
powershell -File scripts/build.ps1                                   # once: fetches dependencies and builds everything
powershell -File scripts/dev.ps1 -Target shard                       # build one target
powershell -File scripts/dev.ps1 -Target shard_shared_tests -Test shard_shared   # build and run a test
powershell -File scripts/verify.ps1 -Scope core,shared,ui            # everything CTest knows about these parts
build/windows-release/ui/shard.exe --dev                             # reload markup and style sheets while you edit
```

`scripts/*.sh` do the same on Linux. [Verification](docs/VERIFYING.md) lists the scopes, and which tests need a GPU or take over the screen.

### Where things are

| Folder | What is in it |
| --- | --- |
| `core/` | `shardcore`: capture, encoding, replay, recording, game detection |
| `ui/` | `shard`: the window, pages, editor, themes, updater |
| `media/` | reading, playing and previewing clips; used by the app and the exports |
| `export/` | `shard-export` |
| `shared/` | settings, RPC and events, the library database, rules used by more than one program |
| `scripts/`, `packaging/`, `cmake/` | building, checking and packing |
| `vendor/` | OBS Studio's signed hook files and, for reading, its source |

[Architecture](docs/ARCHITECTURE.md) explains how they work together and [Decisions](docs/DECISIONS.md) why they are built this way. [AGENTS.md](AGENTS.md) has the rules that every change has to keep; they count for people as well.

## Capture and anti-cheat

Changes to Game Capture, injection, the signed OBS files or integrity checks need extra care. Explain what they mean for safety and how you tested them. Not accepted are changes that

- get around anti-cheat;
- need weaker Windows security settings;
- rebuild, change, replace or re-sign the files in `vendor/obs-hook-payload`;
- switch off a hash or signature check to make something pass.

## Interface

[UI design](docs/UI-DESIGN.md) says how the app looks and behaves, [UI runtime](docs/UI-RUNTIME.md) how it is built. Try a page at a narrow, a normal and an ultrawide size, with the keyboard, and with the three built-in themes. Add a picture to the pull request.

## Code written with AI

Allowed, and a good part of Shard is made that way. You answer for what you submit: read it, test it, and leave out anything whose origin or license you do not know. [AGENTS.md](AGENTS.md) is written for coding agents; point yours at it.

## License

Shard is under the GNU GPL v2.0, and so is what you contribute. Keep the copyright notices of code that comes from elsewhere, check its license first, and add it to `licenses/` and `packaging/third-party.json` where it ships.

Do not put credentials, signing material or private recordings into issues, logs or commits.
