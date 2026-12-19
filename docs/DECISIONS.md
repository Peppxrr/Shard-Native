# Decisions

Choices that shape Shard, with the reason and what was rejected. "The old app" is the [Electron app](https://github.com/Peppxrr/Shard) (0.1.x), which used libobs. New entries get the next number and go to the end of their group.

## Core

### D1. No libobs; a small capture engine instead
`shardcore` owns one GPU device, an ordered list of capture layers, one encode session and one audio graph. Interfaces: `core/src/{media,capture,compositor,gpu,encode,audio}/*.h`.
The orchestration code (`capture/sources.cpp`, watchdog, recovery policy, geometry) keeps the old structure, because it encodes many game-specific fixes. Only what it drives changes.

### D2. One media clock
Every timestamp is microseconds on the steady clock (`media/clock.h`). Video packet pts are frame-grid ticks, audio pts are samples.
libobs restarts timestamps per output, so the old ring had to estimate the offset between a hotkey press and the media timeline. Here they are the same number. A dropped video frame is a gap in pts; it never shifts audio.

### D3. One encode session shared by replay and recording
The old core ran a second hardware encoder while recording, with identical settings. `EncodeHub` fans one session out to both sinks and forces a keyframe when a sink attaches. This halves encoder load during recordings. Consequence: a recording's first frame is the next forced keyframe, at most one frame interval plus encoder latency after the request.

### D4. Drop before encode, never repeat
libobs repeats the previous frame when the compositor is late and queues the backlog, which makes a starved system encode *more*. A tick is skipped when the render thread wakes up too late for it, when the GPU has not finished earlier frames, or when the encoder still holds every surface. All three are decided before any GPU work is spent on the frame, counted, and reported with their cause by the performance monitor (`core/src/perf_analysis.h`).
When nothing changed on screen the frame is still encoded: constant frame rate output keeps every player and editor happy, and an unchanged frame costs almost nothing in bits.

### D5. MP4 is muxed in process
`obs-ffmpeg-mux.exe` is gone. libavformat runs on the ring's save worker and the recorder's writer thread. A crash of the core still leaves a playable recording, because recordings stay fragmented MP4.

### D6. FFmpeg development files are derived from the pinned runtime
The published Shard FFmpeg archive has DLLs but no headers or import libraries. `scripts/ffmpeg/make-dev-package.ps1` takes headers from the SHA-256-pinned source release and generates import libraries from the DLLs' export tables. x265 comes from that build too, so the separate vcpkg x265 is dropped.

### D10. Encoder settings
- NVENC reads the compositor's NV12 textures directly, one texture per encoder surface. The encoder keeps a surface until it has finished with it, so a texture array or a shared texture would need a copy.
- NVENC and the CPU encoders use 2 B-frames, without a B-pyramid (`b_ref_mode`, `b-pyramid`). AMD and Intel encode without B-frames until someone can measure them on that hardware: fewer ways for a driver to reorder packets, at slightly lower quality for the same bitrate. A pyramid makes the reorder delay depend on the encoder, and the MP4 edit list depends on that delay.
- *Automatic* picks HEVC for pictures wider or taller than 4096 pixels, because no hardware H.264 encoder accepts them. The old app failed there.
- Output sizes are rounded to even numbers. OBS rounds to multiples of 4, which cut a visible line off some window captures.
- HEVC is written as `hvc1`, the only form Apple's players open.

### D11. Saving waits for the encoder, not for a fixed delay
A hotkey press has a time on the media clock. `PacketSource::waitDelivered` returns when the encoder has delivered everything up to that time, so the last moments before the press are in the clip even when the encoder is behind.

### D12. Shared encoder, changed settings
Video settings cannot change inside a running session. The core ends the recording, restarts the replay buffer and continues recording into a new file. The replay buffer restarts itself when its encoder session dies.

### D13. A recording never grows without bound in memory
When the disk is too slow, the recorder holds at most 256 MB and then drops whole groups of pictures. The file stays playable and the app shows `STORAGE_SLOW`.

### D14. UTF-8 process code page
All executables carry a manifest that sets the process code page to UTF-8, so `std::filesystem`, `argv` and third-party C APIs take UTF-8 paths. Windows 10 1903 is the minimum for it, which is below the minimum of the app.

### D15. The Vulkan layer is registered on request
`shardcore` writes the per-user Vulkan layer entry only when started with `--register-vulkan-layer`. The UI passes it on normal starts; tests and the self-test never do. `--unregister-vulkan-layer` removes it and is run by the uninstaller. The layer manifests are Shard's own files and gained `functions` and `disable_environment`, which the current loader specification requires; the signed hook files are untouched.

## UI

### D7. Renderer: native D3D11 on Windows, OpenGL 3 on Linux
RmlUi renders through a small backend per platform (`ui/src/render`).
- On Windows the UI device is D3D11, so a D3D11VA-decoded NV12 surface is sampled directly: no readback, no interop, no second graphics stack. A GL renderer would need WGL/D3D interop, which locks the surface every frame, and loads a second driver stack into the process.
- On Linux there is no D3D11, and VAAPI surfaces import into EGL as DMA-BUFs, so RmlUi's GL3 backend is the zero-copy path there.
- Rejected: SDL_Renderer (no custom YUV/HDR shader on a decoder's texture array slice), SDL_GPU (no way to import a D3D11VA surface), Vulkan on both (largest code, import of D3D11 textures needs keyed mutexes).

### D8. Media engine plays the edit, not the file
`shard_media` plays a `TimelinePlan` (segments and audio tracks of one source). The viewer, the editor preview and `shard-export` use the same plan type, so what the preview shows is what gets exported. The old editor synchronised a `<video>` element with separate audio elements in JavaScript.

### D16. A new interface
The interface is new; the old app defines what it can do, not how it looks. `docs/UI-DESIGN.md` is the specification. Settings are one continuous page in columns instead of tabs, capture state lives in the sidebar, and the viewer docks next to the clips on wide windows.

### D17. Fonts
Inter is bundled (SIL Open Font License). The fixed-width font is the system's: Cascadia Mono or Consolas on Windows, the fontconfig default on Linux. The licence under which Windows ships Cascadia Mono does not clearly allow bundling that copy.

### D18. Pictures are decoded by FFmpeg
Thumbnails, icons and theme images (JPEG, PNG, WebP, GIF, BMP) use the decoders that are already shipped for video. No image library is added.

### D19. Pages may read local pictures, themes may not
`<img>`, style sheets and theme templates only load files below the asset and theme folders. `<shard-image>` shows a clip's thumbnail or a game's icon from anywhere on a local drive and is created by the app's own pages. Network paths are refused, because opening one can send the user's Windows credentials to another machine.

### D20. Theme hooks on the drawn timeline
The timeline is one element that draws thousands of parts, so its old theme hooks have nothing to match. Hidden elements inside it carry those hooks, and the timeline reads their computed colors, borders, corners and opacity. A theme can change how a clip or track looks, but not its size or place; `docs/THEME-API.md` lists what works. Real elements for every clip were rejected: RmlUi lays out and styles each one again on every zoom step.

### D21. Small differences in the app
- *Start with Windows* starts Shard in the tray (`--minimized`); the old app opened its window. Nobody asked for that window at sign-in, and capturing works without it.
- The editor and the clip viewer remember one volume instead of two.
- Hardware acceleration off means that the window is drawn on the CPU. Capture, encoding and playback are not affected; the old switch did not touch them either.

### D22. Theme files are decoded inside the app
Pictures, SVG drawings, fonts and style sheets of a theme are read by FFmpeg, lunasvg, FreeType and RmlUi in the UI process, so a mistake in one of them can be reached by a theme from a stranger. This risk is accepted for now instead of a separate helper process. Files come only from the Themes folder or from public https servers; sizes, pixels, nesting and work are limited before a library sees the file (`docs/THEMES.md`, Limits), and a theme that ended the app is not shown again by itself.

### D23. Windows first
The first public release is for Windows. Linux follows once it has been built and tried there; new code keeps both in mind.

## Build

### D9. One library per subsystem
Each core subsystem has its own CMakeLists, tests and fixtures, and links only what it needs. `SHARD_DEPS_ROOT` lets git worktrees share fetched dependencies.
