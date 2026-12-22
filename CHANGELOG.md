# Changelog

## Unreleased

**Fixed**

- After a move to a monitor with another display scale, text and some parts of the window kept the size of the old monitor until the pointer passed over them. The tabs of Library and Games grew and shrank this way.
- At some window sizes the Capture page switched its clips between two sizes without end, for example at a display scale of 125 %.
- Minecraft and other games that run on Java or Python show their own icon instead of none.
- Games added by hand and tools that came with a Steam game, such as a settings program, show their icon also when they have not run since Shard started.
- In the narrow sidebar, the picture of the game is as large as the buttons below it.

**Changed**

- Settings keep to two columns in a large or maximised window and sit in the middle of it. A line separates the sections.

## 0.2.0

The first native version. Shard is now written in C++ from top to bottom, without Electron and without libobs. Your settings, clips, games and themes from 0.1.x are kept: install it over the old app and it moves by itself.

**New**

- A new interface that uses the whole window at every size, from a quarter of the screen to 32:9. Clips open in a pane beside the library, and settings are one page you can search.
- The replay buffer is a timeline: drag on it to choose how much the next clip takes.
- Rename a clip where its name stands: double-click it, press F2, or choose *Rename* in its menu, the viewer or the editor.
- A plain trim is exported without encoding the video again, in about two seconds for a minute.
- The list in the library sorts by every column, and a second click turns the order round.
- Up to ten audio sources, each on a track of its own. There were five; more than that shared the last one.
- Themes can move the parts of the window with a layout file, and can be written in the language of the app itself (Theme API 2). Themes for 0.1.x are converted when they load, and Appearance lists what looks different.
- Recording on Intel graphics with Quick Sync.
- Uninstalling asks what to keep: everything, only your clips, or nothing.

**Better**

- The interface needs less than a seventh of the memory, and the installation less than a third of the space. An update is at most about 35 MB.
- Replay and recording share one encoder, so recording while the buffer runs no longer costs twice.
- A clip ends at the moment you pressed the key, also when the encoder was behind.
- Pictures wider or taller than 4096 pixels are recorded in HEVC when the encoder is on *Automatic*. They failed before.
- Exports with a size limit stop an attempt as soon as it is too large, and no longer give up where a smaller bitrate would have fitted.

**Changed**

- *Start with Windows* starts Shard in the tray instead of opening its window.
- The editor and the clip viewer remember one volume together.
- Linux is not part of this release. The code is there but has not been tried yet.

## Earlier versions

0.1.0 to 0.1.18 are the Electron app. Their notes are in [its repository](https://github.com/Peppxrr/Shard/blob/main/CHANGELOG.md).
