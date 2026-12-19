# Moving between the Electron app and this one

Versions 0.1.x of Shard are an [Electron app](https://github.com/Peppxrr/Shard). Both apps use the same files, so you can go from one to the other and back.

## From the old app to this one

Install Shard. On its first start it

1. waits until the old app is closed, or asks you to close it;
2. copies `settings.json`, `games.json` and `library.db` to `%APPDATA%\Shard\backups`;
3. removes the old program with its own uninstaller, which leaves your files alone;
4. points the shortcuts, the pinned icon and *Start with Windows* at the new app.

It shows these steps while it works. Clips and themes are not touched. If the old app cannot be removed, Shard works anyway and offers to try again or to keep it. Only run one at a time: both would capture, and both use the same shortcuts.

If *Recording priority* was on, switch it on again once. It needs your permission as administrator, because Windows has to start another program from then on.

The portable version and a build from source never touch the old app.

## Back to the old app

Run the old `Shard-Setup-0.1.18.exe`. It removes this app first and leaves your files. With versions before 0.1.18, uninstall this app yourself and choose to keep everything.

Settings, library and games are readable by both. The old app ignores settings it does not know, and shows themes written in `.css`.

Installing this app again later moves everything once more, with a new backup.

## Uninstalling

Uninstall from *Windows Settings → Apps*. Shard asks what to keep:

| Choice | What stays |
| --- | --- |
| **Keep everything** | all of it: settings, library, clips, games, themes |
| **Keep only clips** | your videos, and the library with their names and favorites. Settings, themes, games, logs and backups are deleted. |
| **Delete everything** | nothing of Shard. Clips and recordings are deleted for good, wherever they are saved. |

Not deleted in any case: exports you saved outside of Shard's folders, videos you imported from elsewhere that are still in their old place, and files in the clips folder that are not in the library.

Version 0.1.18 of the old app gives the same choices.

If *Recording priority* is on, Shard asks for your permission as administrator to remove its scheduled task and its copy in `%ProgramFiles%\Shard`. You can go on without; both do nothing by themselves. The old app does not ask, so switch the setting off there before you uninstall it for good.

## For contributors

The move is `ui/src/update/electron_migration.*`, its screen `ui/src/app/move.*`, tests are in `shard_ui_update_tests`. Uninstalling is `ui/src/app/uninstall.*` and `ui/src/services/own_files.*`.

### What both have on a PC

| | Electron (0.1.x) | Native |
|---|---|---|
| Installer | electron-builder NSIS, for one user, `appId com.shard.app` | Velopack `Setup.exe` |
| Program folder | `%LOCALAPPDATA%\Programs\Shard\` | `%LOCALAPPDATA%\Shard\` |
| Uninstall entry | `HKCU\…\Uninstall\9adfc6b7-0b3a-5c6b-a88c-04ab51ca7ab6` | `HKCU\…\Uninstall\Shard` |
| Shortcuts | Desktop and Start menu `Shard.lnk`, AppUserModelID `com.shard.app` | the same two files and ID |
| Updates | `latest.yml` of `Peppxrr/Shard` | `releases.win.json` of `Peppxrr/Shard-Native` |
| User data | `%APPDATA%\Shard` | the same folder and formats |
| Start with Windows | Run value `com.shard.app` | the same value, another program |
| Recording priority | scheduled task in the folder *Shard* | the same name, another path |
| Vulkan layer | a value in HKCU `Khronos\Vulkan\ImplicitLayers` | one of its own |

### Rules of the move

It looks at every start of an **installed** copy, before anything else of Shard starts. The result is in `%APPDATA%\Shard\migration.json`. Only *Keep it* is final, until this copy is uninstalled. Every step goes to `logs/updates.log`.

1. **Find the old app.** The uninstall entry counts only if its `UninstallString` names `Uninstall Shard.exe` in the old program folder, that file exists, and `InstallLocation` in `HKCU\Software\9adfc6b7-…` is the same folder: the uninstaller reads that value itself and deletes the folder it names. An entry that does not fit is never acted on; Shard names the folder and Windows Settings.
2. **Wait until it is closed.** Up to 30 seconds, then it asks. It is never ended by force. This comes before the backup, so that the copies are complete.
3. **Back up** `settings.json`, `games.json`, `library.db` with `-wal` and `-shm`, and `updates.json`. Without a backup nothing is removed.
4. **Run the old uninstaller** as a copy from a temporary folder with `/S /currentuser --keep-shortcuts _?=<old folder>`, five minutes at most.
   - `migration.json` says `started` before that, with the folder, the backup and the copy. After a crash or a power loss the next start goes on from there.
   - The copy is called `Shard.exe`. The uninstaller ends running copies of Shard before it deletes anything, by image name where PowerShell is blocked, which would be the new app. It skips that when its own process has this name.
   - The `QuietUninstallString` does not work here: started that way the uninstaller returns at once, and it deletes the `Shard.lnk` files, which by then belong to the new app.
5. **Put things right**: leftovers of the uninstall entry, shortcuts and taskbar pins that start the old program, *Start with Windows*, the old Vulkan layer values, and the old app's caches. Links the user deleted are not made again, and links to other programs are not touched.

A start in the tray does the move without a window and leaves questions for the next start with one. A start with `--user-data` never moves anything.

### Rules of uninstalling

*Windows Settings* starts `shard.exe --uninstall`, which asks and then runs Velopack's `Update.exe --uninstall --silent`. That one starts the app once more with `--veloapp-uninstall`, which removes the Vulkan layer and the *Start with Windows* entry. A silent uninstall goes straight to `Update.exe` and keeps every file.

- Files are only deleted in a folder that has a `settings.json` or `library.db` of Shard.
- Captures belong to Shard wherever they are. Imports and exports do only below `clips`, `recordings` and `editor` of the storage folder.
- Links are deleted, never followed.
- If the library cannot be read, *Keep only clips* deletes nothing, because nobody can tell which files are clips.

### The data both can read

`settings.json` keeps its format, and each app ignores keys it does not know. `library.db` only gets added columns. **Check a new column against the queries of 0.1.18 before it ships.** `games.json` stays at version 9.
