# Linux

Shard on Linux targets Fedora KDE Plasma 6 on Wayland. X11 sessions are not supported.

**State: written, never run.** Shard's first release is for Windows. The Linux code exists and was written on a Windows PC. Its decisions (formats, protocols, window geometry, sound graph) sit in files that call no Linux function and are tested on Windows by `shard_linux_logic_tests`. Everything that calls Linux has never been compiled, linked or started. Expect compile errors at first. The app's OpenGL renderer also runs on Windows (`shard.exe --gl`) and draws the same pictures as Direct3D there, on an NVIDIA card, and its window compiles there; the tray icon has only had its syntax checked. If you have a Fedora PC and some patience, the next section finds out what works, and your report helps a lot.

## First build and test

Copy the commands one block at a time, in this order. Every block says what you should see. When something differs, finish the block if you can, then go to [What to report](#what-to-report).

Use Fedora 45 KDE Plasma. Fedora 44 has FFmpeg 8.1 and Shard is written for FFmpeg 9.

Everything the tests write goes to `~/shard-test`:

```bash
mkdir -p ~/shard-test
echo "$XDG_SESSION_TYPE $XDG_CURRENT_DESKTOP"
```

Expected: `wayland KDE`. With `x11`, log out and choose *Plasma (Wayland)* at the bottom of the login screen.

### 1. RPM Fusion and the video driver

```bash
sudo dnf upgrade --refresh -y
sudo dnf install -y https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$(rpm -E %fedora).noarch.rpm https://mirrors.rpmfusion.org/nonfree/fedora/rpmfusion-nonfree-release-$(rpm -E %fedora).noarch.rpm
lspci | grep -iE "vga|3d|display"
```

The last line names the graphics chips. Fedora's own drivers leave out H.264 and HEVC encoding, so install the line for yours (both lines on a laptop with two chips):

| Chip | Command |
| --- | --- |
| AMD | `sudo dnf install -y mesa-va-drivers-freeworld` |
| Intel (2014 or newer) | `sudo dnf install -y intel-media-driver --allowerasing` |
| NVIDIA | `sudo dnf install -y akmod-nvidia xorg-x11-drv-nvidia-cuda`, and read [RPM Fusion's page](https://rpmfusion.org/Howto/NVIDIA) about Secure Boot first |

Restart the PC. Without a working driver Shard still records, with x264 on the processor.

### 2. The source

```bash
sudo dnf install -y git
cd ~ && git clone https://github.com/Peppxrr/Shard-Native.git shard-native
cd ~/shard-native && sudo bash scripts/linux/install-deps-fedora.sh
pkg-config --modversion libavcodec libpipewire-0.3 libsystemd egl
```

Expected: four version numbers. The first starts with `63` (FFmpeg 9).

### 3. vcpkg

```bash
git clone https://github.com/microsoft/vcpkg ~/vcpkg
~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
echo 'export VCPKG_ROOT=$HOME/vcpkg' >> ~/.bashrc && export VCPKG_ROOT=$HOME/vcpkg
```

### 4. Configure

```bash
cd ~/shard-native
bash scripts/fetch-deps.sh
cmake --preset linux-release 2>&1 | tee ~/shard-test/configure.txt
```

The first time this builds SDL, RmlUi and other libraries and takes a while. Expected at the end: `Build files have been written to: .../build/linux-release`.

| It says | Do |
| --- | --- |
| `Could not find ...` or `missing ...` with the name of a library | A package is missing in `scripts/linux/install-deps-fedora.sh`. Report it with the file. |
| `Vulkan or OpenGL development files are missing` | Only game capture is affected. Go on. |

### 5. Build and test the capture service

```bash
cmake --build --preset linux-release --target shardcore shard_vkcapture_layer shard_linux_probe shard_audio_probe shard_linux_logic_tests -- -k 0 2>&1 | tee ~/shard-test/build-core.txt
ctest --test-dir build/linux-release -R shard_linux_logic --output-on-failure
ls build/linux-release/core build/linux-release/core/vkcapture
```

Expected: no line with `error:`, then `100% tests passed`, and the second `ls` shows `libVkLayer_obs_vkcapture.so` and `libobs_glcapture.so`. `-k 0` makes the build go on after an error, so one run finds them all. **With errors, stop here and report `build-core.txt`.**

### 6. Windows, graphics chip and encoders

```bash
export PATH="$PATH:$(find ~/shard-native/build/linux-release/core -name shard_linux_probe -printf '%h'):$(find ~/shard-native/build/linux-release/core -name shard_audio_probe -printf '%h')"
shard_linux_probe --out ~/shard-test windows gpu 2>&1 | tee ~/shard-test/probe-gpu.txt
```

(Repeat the `export` line in every new terminal.) Expected, with your own names and numbers:

```text
[kwin] window bridge active (6 windows, 1 outputs)

== Monitors and windows
      monitor 0: eDP-1, ...
  OK  monitors
      pid 2311     1200x800  at 100,80  org.kde.konsole  "..."
  OK  window list of KWin

== GPU
[gpu] OpenGL 4.6 ... on AMD Radeon ... (/dev/dri/renderD128), dma-buf formats: 40, priority: high
  OK  AMD Radeon ..., /dev/dri/renderD128

== Encoders: each file shows red, green / blue, white
  OK  compositor
  OK  obs_x264: 180 frames, through system memory, skipped: 0 late, 0 GPU busy, 0 encoder busy; ...
   -  obs_nvenc_h264_tex: not available: ...
  OK  ffmpeg_vaapi_tex: 180 frames, on the GPU, ...
```

Check:

- The window list shows your open windows, with the right sizes, and the terminal's position roughly right.
- `(/dev/dri/renderD...)` and not `(software)`.
- AMD or Intel: `ffmpeg_vaapi_tex` says `on the GPU`. NVIDIA: `obs_nvenc_h264_tex` says `OK`; `through system memory` is expected there.
- Open every `shard-probe-*.mp4` in `~/shard-test`. **Red top left, green top right, blue bottom left, white bottom right**, with sharp edges. Note any file with other colors, upside down, striped or black.

If `vaapi` lines say `not available`, run `vainfo`. It should list `VAProfileH264High : VAEntrypointEncSlice` (or `EncSliceLP`). If it does not, the driver of step 1 is missing.

### 7. The desktop

```bash
shard_linux_probe --out ~/shard-test desktop 2>&1 | tee ~/shard-test/probe-desktop.txt
```

KDE asks which screen to share. Choose the screen, tick the box that remembers the choice, and share. Then move a window about until the program ends. Expected:

```text
== Desktop: choose the monitor in the dialog, then move a window about
      desktop: portal_waiting
[capture] screencast granted: node 71, portal version 5, cursor embedded
[capture] desktop stream: XR24 1920x1200, GPU memory, layout 0x...
  OK  desktop: 1920x1200
  OK  ffmpeg_vaapi_tex: 180 frames, on the GPU, ...
```

Check `shard-probe-desktop.mp4`: your screen, sharp, right colors, with the mouse pointer, moving smoothly. Then run the same command again: **it must not ask a second time.** `shared memory` in place of `GPU memory` works too but costs performance: say so in the report.

### 8. Sound

Play music, then:

```bash
shard_audio_probe --list | tee ~/shard-test/audio-devices.txt
shard_audio_probe --seconds 10 --out ~/shard-test/desktop-sound 2>&1 | tee ~/shard-test/audio-desktop.txt
```

Expected: your speakers and microphones in the list, then a line that says `capturing`, `timeline jumps: 0` and a `mix 0 peak` well above `-60 dBFS`. `mix0.wav` sounds like the music, without clicks.

Now one program and the microphone. Put the program that plays the music in place of `firefox`, speak while it runs, and let a second program make a sound too:

```bash
cat > ~/shard-test/sources.json <<'EOF'
[ {"id": "app", "name": "App", "kind": "process", "window": "::firefox"},
  {"id": "default", "name": "Microphone", "kind": "input"} ]
EOF
shard_audio_probe --seconds 15 --sources ~/shard-test/sources.json --out ~/shard-test/app-sound 2>&1 | tee ~/shard-test/audio-app.txt
```

Expected: the music and your voice, but not the second program. The music must also stay audible in your speakers without a drop while the recording starts and ends.

### 9. The whole capture service

```bash
~/shard-native/build/linux-release/core/shardcore --config-dir ~/shard-test --register-vulkan-layer --selftest --out ~/shard-test/selftest 2>&1 | tee ~/shard-test/selftest.txt
```

It records the screen with sound for ten seconds and saves the last three. Expected at the end: `SELFTEST {"durationSec":3...,"ok":true,"path":"..."}`. Play the file and check picture and sound. It also puts the layer for games in place, which the next step needs.

### 10. A game

`vkcube` is a small Vulkan program. Open two terminals. In the first:

```bash
shard_linux_probe --out ~/shard-test game vkcube 2>&1 | tee ~/shard-test/probe-game.txt
```

In the second, within a minute:

```bash
OBS_VKCAPTURE=1 vkcube
```

Expected in the first:

```text
[capture] vkcapture: waiting for games started with OBS_VKCAPTURE=1
[capture] vkcapture: vkcube (pid 4242) can be captured
[capture] vkcapture: picture 500x500 ..., layout 0x...
  OK  game: 500x500
```

`shard-probe-game.mp4` shows only the turning cube, right way up, also when another window covers it. For a program that uses OpenGL, the same with `glxgears` in the first terminal and in the second:

```bash
sudo dnf install -y glx-utils
OBS_VKCAPTURE=1 LD_PRELOAD=$HOME/.local/share/shard/vkcapture/libobs_glcapture.so glxgears
```

If `vkcube` is not seen, this shows whether Vulkan loads the layer. Send the file:

```bash
OBS_VKCAPTURE=1 VK_LOADER_DEBUG=layer vkcube --c 60 > ~/shard-test/vulkan-layers.txt 2>&1
```

### 11. The app

```bash
cmake --build --preset linux-release -- -k 0 2>&1 | tee ~/shard-test/build-all.txt
```

Expected: no line with `error:`. First what draws the app, without a window:

```bash
mkdir -p ~/shard-test/renderers
build/linux-release/ui/tests/render/test_renderers ~/shard-test/renderers 2>&1 | tee ~/shard-test/renderers.txt
build/linux-release/ui/tests/shard_ui_runtime_tests gl 2>&1 | tee ~/shard-test/runtime-gl.txt
```

Expected: `opengl: OpenGL 3.3` or higher, in the second file also the name of your chip, and `0 failures` at the end of both. The first program draws the same pictures with the graphics chip and with the processor and compares them. Look at a few of its `.png` files too: text sharp, corners round, shadows soft, nothing upside down. `shader:` in the output means the driver refused one; send the file.

Now the other tests. For about a minute small windows open and close, take the keyboard and go full screen. Leave mouse and keyboard alone.

```bash
ctest --test-dir build/linux-release --output-on-failure 2>&1 | tee ~/shard-test/tests.txt
```

Then the app:

```bash
build/linux-release/ui/shard --user-data ~/shard-test/app 2>&1 | tee ~/shard-test/app.txt
```

First the window and the tray:

1. The window has KDE's title bar, the right scale and sharp text. Resize it, maximise it, move it to a second monitor with another scale.
2. It shows up in the task bar with Shard's icon or a plain one. Play a clip: the picture has the right colors. Full screen and back.
3. Leave it alone for a minute and run `top -b -n 2 -d 10 -p $(pgrep -x shard) | tail -1`. The processor column says `0.0`.
4. KDE's tray shows the Shard icon, under the small arrow if there is no room. Its tooltip says *Shard*. The right button opens *Open Shard*, *Start recording*, *Quit*.
5. Close the window: it goes to the tray. Click the icon: the window comes back, in front of the others. Do it once with the menu too.
6. Start a recording from the menu. The entry now says *Stop recording*.
7. Close the window, then run `systemctl --user restart plasma-kded6 plasma-plasmashell`. The icon comes back by itself, and the window stays closed.
8. Choose *Quit* with the window in the tray. `pgrep -x shard` prints nothing.

Now recording. A build from source records only games from its own list: add `vkcube` (the file `/usr/bin/vkcube`) on the Games page. In this order, and write down what you see:

1. Start `OBS_VKCAPTURE=1 vkcube`. The Capture page shows it as being recorded, without a notice. Save a clip with the button and with the hotkey (F8).
2. Close it and start plain `vkcube`. The Capture page says *This game is recorded through screen capture*. The clip shows the window's part of the screen.
3. Make that window full screen, windowed again, move it, minimise it. Clips follow it.
4. A real game from Steam with the launch option `OBS_VKCAPTURE=1 %command%`, once with Proton. Save clips of 30 seconds. Watch the game's own frame rate with and without Shard.
5. Settings › Capture: record the screen instead of games, and change the display.
6. When KDE asks for the screen, close the dialog. The Capture page says *Nothing is recorded, because sharing the screen was declined*, and the rest of the app works.
7. While a clip buffer runs: close the lid or use *Sleep*, wake up, save a clip. Unplug an external monitor. Unplug the headphones in use. `systemctl --user restart pipewire`: picture and sound come back within a few seconds.

The last test is a log out and *GNOME* at the login screen (`sudo dnf install gnome-shell gnome-session-wayland-session xdg-desktop-portal-gnome`). GNOME tells no program where windows are. A game without `OBS_VKCAPTURE=1` is recorded as the whole screen, and the app says so. GNOME has no tray either: closing the window ends the app, and `shard --minimized` shows its window after half a minute. With the extension *AppIndicator and KStatusNotifierItem Support* (`sudo dnf install gnome-shell-extension-appindicator`, switched on, new login) the icon is there.

### What to report

```bash
cd ~ && { cat /etc/fedora-release; uname -r; lspci | grep -iE "vga|3d|display"; echo "$XDG_SESSION_TYPE $XDG_CURRENT_DESKTOP"; git -C ~/shard-native log --oneline -1; rpm -qa | grep -iE "^(ffmpeg|mesa|pipewire|wireplumber|xdg-desktop-portal|kwin|intel-media|akmod-nvidia|obs-studio)" | sort; } > shard-test/system.txt
vainfo > shard-test/vainfo.txt 2>&1; vulkaninfo --summary > shard-test/vulkan.txt 2>&1; pw-dump > shard-test/pipewire.json
journalctl --user -b -u pipewire -u wireplumber -u xdg-desktop-portal -u plasma-xdg-desktop-portal-kde --no-pager > shard-test/journal.txt
coredumpctl info --no-pager > shard-test/crashes.txt 2>&1
tar czf shard-test.tar.gz shard-test && ls -lh shard-test.tar.gz
```

Open an issue with the number of the step and what you saw where it differed, and attach the text files that belong to it. They hold the titles of your open windows, the names of your devices and running programs, and the recordings of your screen and microphone: delete from `~/shard-test` what nobody should see before the last command.

### Taking it off again

```bash
~/shard-native/build/linux-release/core/shardcore --unregister-vulkan-layer
rm -rf ~/shard-test ~/shard-test.tar.gz
```

## How capture works

| Subject | Way |
| --- | --- |
| Desktop | xdg-desktop-portal ScreenCast, frames from PipeWire as dma-buf, or shared memory where the GPU cannot read those |
| Game, preferred | obs-vkcapture: a Vulkan layer or a preloaded OpenGL library inside the game hands its pictures over |
| Game, otherwise | the desktop, cut to the game's window |

- **The desktop asks once.** The portal offers screens only, because a window chosen there cannot be restored. Its restore token is in `linux-capture.json` in the core's settings folder (`~/.config/Shard/core/`). Choosing another display in Shard asks again. A declined dialog is not repeated until Shard restarts or the display changes.
- **One desktop stream for everything.** Display capture and the window fallback show the same stream, so switching between them keeps the history and needs no dialog.
- **Games opt in.** At start the core copies the obs-vkcapture libraries to `~/.local/share/shard/vkcapture/` and registers `~/.local/share/vulkan/implicit_layer.d/shard_obs_vkcapture_64.json`. The layer sleeps unless the game runs with `OBS_VKCAPTURE=1`. In Steam that is the launch option `OBS_VKCAPTURE=1 %command%`, also for Proton. Settings › Capture › *Game capture for all Vulkan/Proton games* sets it for everything, from the next login on (`~/.config/environment.d/90-shard-vkcapture.conf`). OpenGL games also need `LD_PRELOAD=$HOME/.local/share/shard/vkcapture/libobs_glcapture.so`.
- An installed `obs-vkcapture` package wins over Shard's copy.
- **Drawing and encoding.** One OpenGL 4.4 context without a window draws into NV12. VA-API encoders get surfaces they share with OpenGL. Every other encoder gets the picture through system memory, which is also what happens when the two chips of a laptop cannot share. Nothing in this path waits for the encoder: frames it cannot take are dropped before it and counted.
- **Sound** is PipeWire. Desktop rows record the monitor of an output, microphone rows an input, app rows the streams of the matching programs and their child processes, which stay connected to the speakers. The selection rules are the ones of Windows.
- **Windows and focus** come from a script that KWin runs and that reports over D-Bus (`window_system_linux.cpp`).

## When something is missing

The core reports a method and a reason (`capture.method`); the Capture page turns them into text. The app keeps running in every case, and a recording without a picture or sound source is black or silent instead of failing.

| Reason | When |
| --- | --- |
| `portal_waiting` | the dialog is open |
| `portal_denied`, `portal_stopped` | declined, or ended from the desktop's own icon |
| `portal_unavailable` | no ScreenCast portal on this desktop |
| `portal_failed`, `pipewire_unavailable`, `pipewire_failed` | tried again with growing pauses |
| `vkcapture_not_enabled` | the game runs without the layer: window part of the desktop |
| `vkcapture_socket_busy` | OBS with its own obs-vkcapture plugin holds the socket |
| `vkcapture_picture_unusable` | the GPU cannot read the game's pictures |

- **No window information** (GNOME and everything except KDE): games are found by launcher and program name, switching by focus is off, and the fallback records the whole screen. The app says so.
- **No tray** (GNOME without an extension, a bare window manager): closing the window ends the app, whatever the setting says. A window that is in the tray when the tray goes away, or that was started minimized, is shown after half a minute, so the app is never out of reach.
- **No clip popup** over the game: no Wayland client may place one. The message comes as a desktop notification.
- **No dragging a clip out** of the library into another program. The app refuses the drag; *Show in folder* is the way.
- **No PipeWire**: silent tracks, logged once as `event=pipewire_unavailable`, tried again every two seconds.
- **No GPU with OpenGL 4.4**: the processor draws, logged as a warning.

## Known limits

- A game in a Flatpak sandbox and a 32-bit game cannot load the layer; both use the desktop. Shard builds the 64-bit layer only. A system package with the 32-bit layer works.
- Game capture does not show the mouse pointer, unless the game draws it itself.
- Pictures that reach Shard only through system memory (some NVIDIA setups) are copied on the drawing thread and cost more there.
- Programs that play through a virtual device of PipeWire itself (EasyEffects, some loopbacks) appear under the name of that device's owner, so an app row misses them.
- HDR displays are recorded as the desktop hands them over, without tone mapping.
- Global hotkeys need KDE (kglobalaccel). No Recording priority and no GPU engine counters.
- *Open Shard* in the tray may only mark a window in the task bar that is open behind others: the desktop decides who comes to the front, and Shard does not pass on the permission that comes with the click.
- The package uses Fedora's FFmpeg and is tied to its major version.
- `shard_video_pipeline_tests` and the capture scenarios are Windows programs. `shard_linux_probe` and the steps above take their place.

## Where the code is

```text
core/src/gpu/linux/            EGL device without a window, OpenGL functions, dma-buf formats
core/src/compositor/linux/     the compositor's shaders and drawing
core/src/encode/linux/         VA-API surfaces, pictures through system memory
core/src/capture/linux/        portal, PipeWire video, obs-vkcapture server and layer
core/src/audio/linux/          PipeWire graph and streams
core/src/platform/linux/       processes, windows (KWin), launchers, global shortcuts
core/tests/linux/              tests of the decisions (also on Windows), shard_linux_probe
ui/src/platform/linux/         the app's side: window, tray, notifications, autostart, hotkeys, files
ui/src/render/gl3/             the app's OpenGL 3.3 renderer, also on Windows for tests
```

Files without a Linux call, so they build and are tested everywhere: `audio_graph`, `desktop_stream`, `portal_protocol`, `vkcapture_protocol`, `vulkan_layer`, `kwin_windows`, `render_nodes`, `text_file`, `dma_buf.h`. Put new decisions there.

### Game detection

Processes come from `/proc` on every tick. Programs under Wine and Proton are reported with their Windows name and path, so Steam data and the games list match them, and their DLLs show in `/proc/<pid>/maps`. Steam is read from `~/.local/share/Steam`, `~/.steam/steam` and the Flatpak folder, Heroic from its own settings. GOG Galaxy, Ubisoft, EA, Battle.net and the Microsoft Store have no Linux equivalent. Wayland does not show a program the windows of another, so a game run by Java or Python (Minecraft) has no icon unless a desktop entry names it.

## obs-vkcapture and its licence

[obs-vkcapture](https://github.com/nowrep/obs-vkcapture) by David Rosca is under the **GNU GPL, version 2 or any later version** (the header of every source file; `LICENSE` holds version 2). Shard is under the GPL version 2, so it may ship and talk to it. Its copy of elfhacks is under the Zlib licence.

- CMake fetches v1.5.6 at commit `a9ea91fe1994708067e95d4159852b11b4209a16` and builds its two libraries unchanged, without the OBS plugin. `SHARD_BUILD_VKCAPTURE_LAYER=OFF` leaves them out.
- The package carries them in `vkcapture/`, with the licence and the address of the exact source in `THIRD-PARTY-NOTICES.txt`.
- Shard's side of the protocol (`vkcapture_protocol`, `vkcapture_server`) is its own code, written from the message layout in `src/capture.h` of that version. Check that file before moving to another version.

## What the code was written against

Read for this port, and the place to look first when a call behaves differently:

- xdg-desktop-portal: `org.freedesktop.portal.ScreenCast`, `Request` and `Session` interface files; KWin 6.4 and 6.8 and Mutter 49 as the other side of the stream.
- PipeWire 1.4.9 headers and sources, compared with 1.6.9; its examples `video-play-fixate.c`, `audio-capture.c` and `pw-link.c`; the dma-buf page of its manual; WirePlumber 0.5's linking policy.
- systemd: `sd-bus.h` and its manual pages, `org.freedesktop.login1`.
- The tray: KDE's `org.kde.StatusNotifierItem`, `StatusNotifierWatcher` and `com.canonical.dbusmenu` interface files, Plasma's `statusnotifieritemsource.cpp` and `dbusmenuimporter.cpp`, and the GNOME extension `appindicator`. SDL 3.4.22's own tray needs GTK 3 and an appindicator library, wakes the app every 50 ms, and has no tooltip and no click that opens the window.
- Khronos EGL registry: `EXT_platform_device`, `EXT_device_drm_render_node`, `EXT_image_dma_buf_import(_modifiers)`, `KHR_fence_sync`, `IMG_context_priority`; Vulkan-Loader's `LoaderLayerInterface.md`.
- FFmpeg 8.0 and 9.0.1 `hwcontext_vaapi`, `vaapi_encode`; Linux `dma-buf.h` and `drm_fourcc.h`.
