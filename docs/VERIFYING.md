# Verification

Automated checks. For testing a build by hand, see [Testing](TESTING.md).

From the repository root, run the scope router:

```powershell
powershell -File scripts/verify.ps1 -Scope core,shared,ui
powershell -File scripts/verify.ps1 -Scope release
```

```bash
bash scripts/verify.sh core shared ui
bash scripts/verify.sh release
```

| Scope | What runs |
| --- | --- |
| `core`, `shared`, `ui` | builds that part and runs every test CTest knows there |
| `media` | the same for `media/` and `export/` |
| `release` | builds everything the way it is shipped (Release, assets next to the program), runs all tests, `scripts/test-verify-payload.*`, stages and checks the package with its size limits (`scripts/package.*`), and on Windows `scripts/test-package.ps1` |

Tests that need a GPU, a desktop or `SHARD_SCENARIOS=1` report themselves as skipped without it. `-Plan` / `--plan` prints the steps without running them. Default scopes are `core,shared,ui` with the Debug preset; `release` uses Release. In a worktree both use the dependencies of the main checkout; in a fresh clone `release` fetches and builds them first. `release` leaves the build configured with `SHARD_UI_USE_SOURCE_ASSETS=OFF`; run `scripts/dev.ps1 -Reconfigure -Define SHARD_UI_USE_SOURCE_ASSETS=ON` to edit RML and RCSS without building again.

Logs and a `summary.json` are written to ignored `tmp/verify/<timestamp>-<pid>/`. A failure stops the run and prints the last 20 log lines.

`scripts/dev.ps1` and `scripts/dev.sh` build single targets and run single tests.

## Payload gate

CMake configure runs `scripts/verify-payload.ps1` (Windows) or `scripts/verify-payload.sh` (Linux, requires `osslsigncode` + `openssl`) on `vendor/obs-hook-payload/32.2.1`. The expected files, their SHA-256 and the signer's certificate thumbprint are pinned in `runtime-dependencies.json`, outside the folder they describe; the manifest in the folder has to agree. A changed, missing, additional, unsigned or differently signed file fails configure; never skip it. `-Staged` / `--staged` checks the `obs-hook` folder of a build or package, which also holds Shard's own helpers and fails when one of them is missing. `scripts/test-verify-payload.*` tries every kind of tampering.

## Updates and packages

- `shard_ui_update_tests`: the updater's states, schedule, storage and texts, downloads from a server on this computer through the real Velopack library, and the move from the Electron app. Registry keys, folders and shortcuts are made for the test and removed.
- `scripts/test-package.ps1`: what `scripts/package.ps1` refuses. Needs a finished `release` build.
- `python -I scripts/test_release.py`: the release steps against a made-up GitHub.
- `scripts/check-updater.ps1 -App <app folder or unpacked portable zip>`: whether that `shard.exe` answers the installer and has opened its update service. Part of a release build, not of the package tests.
- `scripts/test-update-roundtrip.ps1`: a test program, packed in two versions, updates itself with the real `Update.exe` in a temporary folder. Needs vpk (`scripts/fetch-vpk.ps1`). `-Installer` adds `Setup.exe` and the uninstaller and is for build servers and virtual machines.

## UI checks

```powershell
powershell -File scripts/dev.ps1 -Target shard,shard_ui_runtime_tests -Test shard_ui
build/windows-release/ui/shard.exe --screenshot out.png --size 1600x900 --route library | Out-Null
```

`shard_ui_runtime_tests` drives the UI offscreen on the CPU rasteriser; it needs neither a desktop nor a GPU. `--screenshot` renders one page the same way. RmlUi warnings go to stderr. See `docs/UI-RUNTIME.md`.

These need a desktop and a graphics card (label `gpu`): `shard_ui_window_tests` opens real windows, `test_renderers` compares the pages as each graphics API draws them, and `shard_app_run_window` / `shard_app_run_minimized` start the real app in a temporary data folder, where it captures the screen for three seconds, and fail when it does not end cleanly.

`scripts/benchmark-app.ps1` and `scripts/benchmark-export.py` measure what the app and its exports cost; results are in [BENCHMARKS.md](BENCHMARKS.md).

## Core protocol checks

`shardcore --config-dir <dir> --core-bin <dir> --games <games.json> --port 0` prints `PORT <n>` as its first normal stdout line (diagnostics go to stderr) and serves JSON-RPC on `ws://127.0.0.1:<n>`. `ping` returns `{pong: true, version}`; `state.get` returns the `CoreState` shape; `config.set` applies config slices and broadcasts `ready` (with state) to connected clients.

## End-to-end capture scenarios (Windows)

`shard_scenario_tests <scenario> <shardcore.exe> <program folder>` runs the real core against `shard_scenario_game`, a small D3D11 window that flashes white and plays a quiet 1 kHz beep in the first 100 ms of every second. Each scenario saves clips or recordings over RPC and decodes them with libav: size, frame count, frames that move, longest gap, audio gaps, and flash/beep sync. CTest runs them as `shard_scenario_<name>` (label `gpu;scenario`, one at a time). They open a window, play beeps and load the GPU, so they are skipped (exit 77) unless `SHARD_SCENARIOS=1` is set, and also without a GPU:

- `states`: background, minimized and restored window; 5 s clips stay exact and in sync.
- `saves`: 40 clips of 1–30 s while the buffer drops its oldest part (`SHARD_SCENARIO_SAVES=<n>` changes the count).
- `continuity`: the window changes size within one aspect ratio while recording; one file, history kept.
- `settings`: new video settings while recording; the recording goes on in a second file.
- `crash`: the core is killed while recording; the file plays up to the last moments.
- `stress`: `shard_gpu_stress_fixture` saturates the GPU for 13 s; lost frames are counted, sound stays whole and in sync.
- `quit`: the core stops while it records and saves a clip; both files are complete and reported.
- `late`: the game shows its first picture after 55 s; the hook that was replaced meanwhile still captures it.
- `swap`: two test games with different aspect ratios switched by focus: a new game and a 2 s alt-tab keep the current one, holding focus switches after the 5 s debounce with hook frames, returning reuses the hook already in the game, the history survives every switch in one format, and closing the game in front falls back to the other. It takes the foreground for about a minute, so it also needs `SHARD_TEST_FOCUS=1`; run it only when nobody is using the PC.

The sound check needs an output device that takes samples evenly. Virtual devices such as Voicemeeter can run ahead by 30–60 ms in bursts, with a device clock that is up to 2.3 % fast for seconds, and Windows queues what it took too early without telling the core, so the beep is late in any recording. The game measures this; above 25 ms the sync check says `skip` with the numbers instead of failing. `SHARD_TEST_OUTPUT=<part of a device name>` plays the beeps on another output.

The program keeps the displays on while it runs, and wakes them when they sleep: the core leaves a failing capture alone while nobody can see the screen.

The core is started with `--user-games-only`: only the `games.json` user entries count as games and no launcher is scanned, so a game the tester is playing is never captured or hooked. Run `stress` only while no game is running. `SHARD_KEEP_SCENARIO=1` keeps the temporary folder with the files and `core.log`.

## Linux

`scripts/linux/install-deps-fedora.sh` installs the Fedora/RPM Fusion toolchain and platform libraries. `scripts/verify.sh release` runs the same steps, with the payload gate via `osslsigncode`. CI builds Windows for every change, and Linux when the workflow is started by hand.

Do not rerun expensive checks for code that has not changed.
