# Testing

For testing a Shard build by hand on a real PC: how to run it safely next to the old app, what to try, where the logs are and how to send a diagnostics bundle. Automated checks are in [VERIFYING.md](VERIFYING.md); log fields are explained in [DIAGNOSTICS.md](DIAGNOSTICS.md).

## Before you start

**One Shard at a time.** The native app uses the same data folder as the Electron app (`%APPDATA%\Shard`, `~/.config/Shard`) so that settings, library, games and themes carry over. Two running copies would both capture the game, fight over the hotkeys and write the same files. Quit the Electron app from its tray icon first, or give the native app its own folder:

```
shard.exe --user-data D:\ShardTest
```

`--user-data` keeps everything (settings, library, logs, themes) in that folder and leaves the real one alone. Such a copy also changes nothing on the system: no startup entry, Vulkan layer or Recording priority task, and it does not offer to remove the old app. Vulkan games therefore show up through **Window capture**; test those three things with an installed copy on a PC whose Shard you can replace. Clips still go wherever the settings say, so point the clips folder somewhere you can delete afterwards.

**Back up before testing on your real data.** Copy `%APPDATA%\Shard` (or `~/.config/Shard`) somewhere safe. The native app only adds to `library.db` and `settings.json` in ways the Electron app can still read, but a backup costs nothing.

**Which build.**

| Build | Where | What differs |
| --- | --- | --- |
| Package | the installer of a release | Behaves like a release: start with Windows, Vulkan layer, Recording priority and updates all work. |
| Development | `build/windows-release/ui/shard.exe` after `scripts/dev.ps1` | Keeps its data in `build/windows-release/user-data`, changes nothing on the system (no startup entry, Vulkan layer or scheduled task, no updates) and **records only games added on the Games page**, so launcher detection is off. Use it for UI and editor testing, a package for everything else. |

## What to test

Each list is in the order a problem is most likely to show. Note the time whenever something looks wrong: the logs are easiest to read around a known moment.

### Capture and clips

- Start a game in each graphics API you have: Direct3D 11, Direct3D 12, Vulkan, OpenGL. Within a few seconds the Capture page shows the game and its capture method (**Game capture**, or **Window capture** where anti-cheat blocks the hook).
- Save clips of different lengths with the hotkey while the game has focus. Each one plays back with picture and sound in sync, has the length asked for, and shows up in the library with a thumbnail. Try several saves in quick succession.
- Alt-tab out, minimise the game, cover it with another window, come back. Clips taken around those moments keep moving pictures (a minimised game shows its last frame or black, as before).
- Change the game's resolution or window size. Same aspect ratio: the replay buffer keeps its history. Different aspect ratio: the buffer starts over, as in the old app.
- Switch between two running games. Capture follows the game in front after a few seconds and the buffer keeps its history.
- HDR game (if your display supports it): clips are not washed out or dark.
- A game that freezes or shows a loading screen for a long time: capture recovers when it moves again.
- Monitor mode: pick each monitor; clips show the right one at its full size.

### Recording

- Start and stop with the hotkey and the button. The file plays from start to end, picture and sound together.
- A long recording (30 minutes or more) while playing normally.
- With *Record game sessions* on: the recording starts with the game and stops when it exits.

### Audio

- Desktop sound, a microphone and a single app as separate sources, each with its own track when *Separate tracks* is on.
- Sync: clap in front of the microphone while the game plays a sharp sound, save a clip, check both line up with the picture.
- Voicemeeter, Bluetooth headsets, and unplugging the device in use while the buffer runs.

### Performance

- Play your most demanding game with the buffer running. Clips report lost frames as lag marks; there should be none or few.
- Turn on Recording priority (needs one administrator prompt) and repeat.
- Watch for stutter in the game itself when saving a clip or exporting.

### Library, editor and export

- Library tabs, search, sort, favorite, rename (double-click the name, F2, the menu), delete (goes to the recycle bin), show in folder, open in the default player, drag a clip into Discord or a browser.
- Editor: trim, split, move, delete parts to leave gaps, separate and relink audio, change track volume, undo and redo, zoom the timeline.
- Export with each size limit and encoder you have, cancel one halfway, export a plain trim (should take seconds). The result plays everywhere you share clips: Discord, a browser, your phone.
- Medal import from the Storage settings.

### Settings, themes and the desktop

- Every Settings section: change something, leave without saving (it asks), save, restart, check it stayed.
- Storage limit: the preview says what would be deleted before anything is.
- Themes: each built-in theme, the window at very narrow and ultrawide sizes and tiled to half the screen, a custom theme in the `Themes` folder (edits show up live).
- Tray icon, close to tray, start with Windows, opening Shard a second time (the first window comes forward), sleep and resume with the buffer running.
- Hotkeys while a game has focus, including ones with modifiers.

### Installing and updating (package only)

- Install over an Electron install: settings, library, games and themes are all there afterwards, and the old app is gone from Apps.
- *Check for updates* with a newer version in a folder named by `--update-feed`; nothing downloads until you click.

### Moving from the Electron app (only in a virtual machine)

These remove programs, so use a virtual machine with a snapshot, never your own PC. [Moving](MOVING.md) has the rules they check. Install Electron Shard 0.1.18, save a clip, add a game, close it, take the snapshot, then install the native package. After every case: settings, library and clips are complete, one Shard is left in Windows Settings under Apps, and `%APPDATA%\Shard\logs\updates.log` tells what was done (lines with `[migration]`).

| Case | How | Expected |
| --- | --- | --- |
| Normal move | start the native app | the old app is gone; desktop, Start menu and pinned shortcuts open the new one |
| PowerShell blocked | rename `System32\WindowsPowerShell\v1.0\powershell.exe` (or forbid it with AppLocker) before the first start | the same; above all the new `shard.exe` is not closed by the old uninstaller |
| The renamed uninstaller | watch `%TEMP%\shard-migration-…\Shard.exe` in the Task Manager during the move | it runs, ends by itself, and its folder is deleted |
| Old app started at the last moment | open the old Shard while the new one starts | the new one asks to close it; nothing is deleted while it runs |
| Another install folder | set `InstallLocation` in `HKCU\Software\9adfc6b7-0b3a-5c6b-a88c-04ab51ca7ab6` to a folder with a file of your own | nothing is removed; a message names that folder and Windows Settings, at every start until *Keep it* |
| Uninstaller missing | delete `Uninstall Shard.exe` | the same kind of message |
| Killed during the move | end `shard.exe` in the Task Manager while the old folder is being emptied, and once more by switching the machine off | the next start finishes the move: no second backup, shortcuts and *Start with Windows* point to the new app |
| Slow uninstaller | suspend `Shard.exe` of `%TEMP%` in the Resource Monitor for more than five minutes | a message that the old app is still being removed; *Try again* after resuming it finishes, without a second uninstaller |
| Back and forth | run `Shard-Setup-0.1.18.exe` over the native app, use it, install the native app again | setup removes the native app and keeps the files; afterwards it moves again, with a new backup |
| Uninstalling | each of the three choices, in both apps, with a second clips folder and an export on the desktop | what [Moving](MOVING.md#uninstalling) says stays, stays |

### Updates that go wrong (only in a virtual machine)

- A captured game stays open, the update is scheduled, Shard is started again: the update waits and says so. *Update & restart* with a program open that uses a file in `%LOCALAPPDATA%\Shard\current` (for example a terminal in that folder): the old version comes back and says that the update was not installed.
- Switch the machine off while `Update.exe` replaces the files. If Shard does not start afterwards, running `Shard-win-Setup.exe` again repairs it, with all settings and clips.
- A portable copy in `C:\Program Files`: updates are off, with the reason and the release page, and nothing appears in `%LOCALAPPDATA%\Shard`.
- Uninstall with Recording priority on, once with and once without permission as administrator.

### Linux

Start with [LINUX.md](LINUX.md#first-build-and-test): it goes from an empty Fedora to the running app, with the expected output of every step and what to send back. After that, everything above where it applies. There is no clip popup over the game there, and GNOME shows a tray icon only with an extension; "Known limits" in the same file lists the rest.

## Where the logs are

All under the data folder (`%APPDATA%\Shard`, `~/.config/Shard`, or the `--user-data` folder):

| File | What it holds |
| --- | --- |
| `logs/developer-console/dev-console-<time>-<pid>.jsonl` | Everything the app and the capture service logged in one session: capture method, hook health, encoder, replay buffer, saves, errors. One file per app start; older ones are pruned. |
| `logs/perf/perf-<time>-<pid>.jsonl` | One sample per second: frames rendered, lost and skipped, frame time, GPU use, and the likely cause of losses. |
| `settings.json`, `games.json`, `library.db` | Your settings, games list and library. |

The **Developer console** shows the same lines live. Turn it on in Settings (search for *developer console*); it opens from the button at the bottom of the sidebar.

## Sending a diagnostics bundle

1. Reproduce the problem if you can, and note the time.
2. In Settings, search for *diagnostics* and click **Export diagnostics**. Choose where to save `Shard-diagnostics-<time>.zip`.
3. Attach the zip to the report, with what you did, what you expected, what happened and the time.

The bundle holds the logs of this and the two previous sessions, the performance samples, recent clips with their lag marks, and a summary of the PC and capture settings (`README.txt` inside lists each file). It contains file paths, game names and hardware names, but no clips, pictures or sound. Nothing is uploaded: Shard has no telemetry. Look inside before sharing if you want to be sure.

For a playback problem in the viewer or editor, the player's *Copy playback report* gives a short text to paste as well.
