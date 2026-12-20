# Capture

How `shardcore` turns a game or the desktop into replay clips and recordings, and the rules that are easy to break while making a locally reasonable change. Most of them were learned in the old app with real games. The source is authoritative; `docs/DECISIONS.md` has the reasons for the architecture, `docs/LINUX.md` the Linux side.

The capture model, recovery policy, scene, pacing, encode hub, replay, recorder and mixer are shared code. WGC, Game Capture, DXGI, DisplayConfig, WASAPI and Recording priority below are Windows. OS code sits behind the headers `capture/hook_source.h`, `capture/window_source.h`, `capture/capture_targets.h`, `audio/capture_backend.h`, `gpu/device.h`, `compositor/compositor.h` and `platform/*.h`; shared files never include OS headers.

## The way of a frame

1. `VideoPipeline` wakes its render thread for every output frame. Frames sit on a fixed grid of 1/fps on the media clock.
2. If the thread woke up too late, the GPU has not finished earlier frames, or the encoder still holds every surface, the frame is skipped *before* any GPU work is spent on it, and counted with its cause.
3. Otherwise `Compositor` draws the visible layers of `Scene` (desktop, WGC window, hook) with their crop, rectangle and HDR conversion, and converts to NV12 straight into a surface of the encoder.
4. `VideoEncoder` encodes on its own thread. `EncodeHub` hands every packet to the replay ring and the recorder; one session serves both.
5. `AudioEngine` runs independently. It never waits for video, an encoder or a file, and video never waits for it. Both stamp packets with the media clock (`media/clock.h`, microseconds of the steady clock), so the muxer only has to line them up. A lost video frame is a gap in pts; it never shifts sound.

Rules that follow:

- Nothing in a capture, render, audio or encoder thread may block on a file, a lock held during slow work, or the log. Sources are polled with `try_lock`; tearing down or recreating one happens on the watchdog.
- Never queue or repeat frames when the GPU is busy. The old core did, and its encoder then fell seconds behind and dropped more.
- Removing a layer waits for the render thread to release its GPU objects (`Scene::remove`), so call it from any thread but that one.

## GPU device

The core has one D3D11 device. At the start it enumerates the DXGI adapters and takes a D3D11-capable hardware adapter by Windows' high-performance preference; older DXGI versions fall back to the hardware adapter with the most dedicated memory, whatever its vendor. Software adapters are excluded. All adapters and the chosen one are logged (`[capture-adapter]`). There is no user setting for it. Changing video settings keeps the device. When the driver resets or removes it, sources return no frame, `VideoPipeline::deviceLost()` is set and the lifecycle thread rebuilds device, sources and session.

The device raises its GPU priority with the calls and rules of OBS: `D3DKMTSetProcessSchedulingPriorityClass` (REALTIME, or HIGH with hardware-accelerated GPU scheduling) and `SetGPUThreadPriority(7)`, skipped on Intel. Without administrator rights this can fail, which is harmless and logged; see [Recording priority](#recording-priority).

DPI awareness is set before any window is measured, so client rectangles and WGC surfaces agree on scaled monitors.

## Colours and HDR

Shard records Rec.709 SDR. This is not HDR recording; HDR sources are converted.

- WGC sessions always use a BGRA8 pool, on HDR and SDR displays alike, so Windows tone-maps the desktop itself. Toggling HDR or moving a window between displays therefore cannot change the format under a running session, restart a source, split a recording or reset the replay.
- The hook can deliver scRGB FP16 or HDR10 (Rec.2100 PQ) surfaces. The compositor tone-maps them with the levels of `compositor/color_levels.h`, which are OBS Studio's defaults (300 nits SDR white).
- A 10-bit `R10G10B10A2_UNORM` swap chain does not say how it is meant, and the signed hook cannot tell. Shard reads it as PQ while the target display is in HDR mode and as sRGB otherwise (`HookSource::setDisplayHdr`), without restarting the hook.

Health logs carry `target_monitor`, `target_monitor_hdr`, `target_monitor_advanced_color`, `hook_rgb10a2_space` and `output_color_space`. The display is the one of the captured window, not the primary one. Display state is read again at most every five seconds; failures are reported as `unknown`.

## Game Capture and the window fallback

A game has two sources at once:

- the **hook** (`capture/windows/hook/`): the official signed OBS graphics hook, preferred while healthy;
- the **window** (`capture/windows/wgc_source.cpp`): Windows.Graphics.Capture of the same window, below the hook.

Both stay alive, so healthy hook frames cover the fallback and the hook can come back by itself.

The signed files (`vendor/obs-hook-payload/32.2.1/`) are used byte for byte. They are checked at configure time, in the package, and again right before each is launched or injected: SHA-256, Authenticode signature and the signer's certificate (`hook_payload.h`). Never rebuild, patch or re-sign them. Anti-cheat that blocks the hook is never worked around; such games use WGC. Shard's two offset helpers are its own programs and are pinned by hash.

Attaching (`hook_policy.h`, `hook_source_windows.cpp`) runs on a control thread of the source:

- A process that already contains the hook is restarted through its events, without injecting again. A game that appeared while Shard waited for it gets three seconds before the first injection, because injecting while other overlays load has crashed games. One helper runs at a time, once per ten seconds and target.
- The addresses of the Present functions are measured by the helpers first. A game must never be given zeros: the hook then marks Direct3D as done and that process cannot be captured any more.
- A game that renders on another GPU cannot share textures. It gets one attempt through system memory (Direct3D 11 only supports it in practice); after that the reason is `hook_other_gpu` and WGC stays.

The signed hook latches the first swap chain of the process that presents after injection and keeps it while other swap chains present in between (it only drops it after 16 consecutive foreign presents, a `ResizeBuffers`, or the swap chain's destruction). Games that pop UI out into separate OS windows, such as BeamNG.drive ImGui mod utilities, can leave the hook on a tool window. The hook source reports the latched window (`hookedWindow()`); when its root differs from Shard's target HWND and has a smaller client area, the watchdog treats the hook as rejected (`hook_on_secondary_window`) and selects WGC for the target window. It does not recreate or retry the hook for this, because re-injection keeps the latched swap chain; the hook is preferred again as soon as it reports the target window (for example after the tool window closes and the hook re-initializes).

WGC keeps the complete window surface. The client area is cut out by a validated crop of the layer, so wrong Win32 geometry can never suppress the capture.

Video geometry uses the validated WGC client extent before its small caption-boundary inset. That inset remains display cleanup; it must not manufacture a new aspect ratio/output format when transitioning between WGC and the hook.

## Subject and sessions

Game detection and capture selection are separate responsibilities.

A game session may contain multiple related PIDs, including helpers. Session probing examines the available PIDs/windows and can move representation toward the PID that owns the useful game window. Avoid assuming the process that launched first is necessarily the capture target.

Focus-driven primary selection lives in `GameSystem::applyFocusPrimary`. `GameSystem::updateCaptureSubject` should only propagate the already-selected primary into `SourceManager`. Do not introduce a second competing primary-selection algorithm inside capture code.

Swapping between running games requires the other game to keep focus for 5 seconds (`kFocusDebounceMs`), including a newly launched game that starts focused. The first detected game becomes primary immediately, and when the primary closes the newest remaining session takes over immediately; with no sessions left, auto mode returns to the desktop and game-only mode to no subject. `SourceManager` retains GameSystem's latest primary request across capture-mode changes, so leaving screen mode resumes a still-running game.

Swaps retarget the existing hook/WGC sources in place; they never restart outputs. A title-only change on the subject's current HWND (FPS counters, level names) updates the subject without retargeting, because a new descriptor would restart both the hook and the WGC session. Returning to a game whose process already contains the hook restarts that hook; the initialization timeout applies only to an attempt that launched the helper for that same target.

Focusing a normal non-game window does not by itself end the game session or force the primary away from the running game. Sessions are tied to process/session lifetime rather than only to foreground focus.

Detection needs a captureable window (visible, on screen, at least 320x200, not minimized); a game window behind other windows qualifies through its visible dwell without focus. A known game started while another window had focus can minimize itself before it is ever captureable. For an exact executable match of a registry product only, a minimized top-level window also qualifies: user mappings as they are, launcher-confirmed games with a graphics or engine runtime, and learned runtime products with an engine runtime (a minimized window has no client area, so area and dwell evidence are never used for it). Editor, media, hosted-web and OS-application exclusions still apply, and unknown processes still need a captureable window. GameSystem checks minimized windows of known executables in its two-second visible-window scan. Such a game becomes primary immediately only when it is the first session; swaps still need focus.

## Health and recovery

`SourceManager` owns health and recovery. The decisions are pure functions in `capture_resilience.h` with tests; extend those instead of adding timing checks to the watchdog. Keep three cases apart: the target is alive but a backend is temporarily unhealthy; the window or its geometry changed; the target ended.

Source existence and nonzero dimensions establish readiness, not health. Independent 64x36 interior samples at 2 Hz observe hook, WGC (or desktop monitor), and the actual main composed texture after rendering. Each successful map records content, a fingerprint from the same pixels, observation age, and time since fingerprint change. Failed maps/staging and skipped callbacks do not refresh observation timestamps. Observations older than 2.5 seconds are degraded/unknown. A scheduling gap discards pending samples and resets sustained failure evidence. The render thread only samples; teardown and recreation stay on the watchdog.

Black hook versus content WGC still rejects the hook after three seconds. A content-bearing hook unchanged for at least 30 seconds is also rejected when WGC has sustained movement evidence for five seconds (at least three changes spanning two seconds). Frozen rejection requires a subsequent hook change and two seconds of content before restoring preference. Both static content sources remain healthy; their unchanged fingerprints alone never initiate recovery. Minimized games and sleeping displays suspend failure escalation.

Movement evidence requires at least 5% of the sampled interior pixels to change by eight RGB levels, excluding cursor-sized motion and small noise from proving a frozen hook. Any fingerprint change is still reported diagnostically. An absent, stale, or persistently unknown hook probe yields to verified content WGC after 15 seconds of continuous disagreement, including sources that have dimensions but have never supplied mapped pixels.

A minimized target hides the WGC layer (it has no surface, or a stale compositor frame), so the hook's last texture is the game surface. A rejected hook (black, frozen or on a secondary window) is not rendered while minimized either: its texture is what WGC was selected to replace, such as Blender's black OpenGL surface with only the timeline drawn. Rendering is suppressed with `Scene::setRendered`, not visibility, because a hidden source stops capturing and would drop the evidence about the hooked window. In game-only mode the output is then empty until the window is restored.

In auto mode a minimized primary game whose hook shows no frames (rejected, detached, black or unobserved) for three seconds raises the desktop layer above the game layers (`CaptureMinimizedDesktopFallback`, method `wgc_monitor`/desktop with reason `game_minimized_no_frames`). The subject stays the game: no `capture.subject` event, canvas or geometry change. The hook is not disabled for this, so its probe keeps observing it: while minimized only the WGC and composed-scene probes are skipped, and a sample with unknown WGC can never create a new rejection. Hook content or restoring the window hides the desktop again at once. A hooked game that keeps presenting while minimized keeps the game; another running game takes over only through the usual focus debounce. Monitor capture frees its WGC session while hidden, so the desktop appears after a short session start.

After frozen-hook takeover, a now-static WGC menu does not cause repeated hook destruction: WGC stays selected, and frozen-hook recreation resumes only with changing comparison content. The hook can still restore preference by demonstrating its own recovery.

A hook rejected by `CaptureBackendHealth` (black, frozen or probe-degraded while WGC has content) gets three retry/recreate actions (`kRejectedHookRetries`) at the 15-second rejected-hook spacing, which covers loading screens. Afterwards Shard logs `action=hook_retries_exhausted` once and stops retrying it; the still-attached hook can regain preference only through its own recovery (two seconds of content, changed after a freeze), which also resets the count. A hook that is merely not attached and not rejected keeps retrying, because slow-starting games need it. An exhausted rejection is remembered for that pid, executable and window (`CaptureHookRejectionMemory`), pruned when the process exits: switching back to the same window starts on WGC with the rejection in place instead of re-proving it with seconds of black output. A replaced window or reused pid starts unproven. Secondary-window rejection is never retried and never remembered.

For a live non-minimized target, persistently black/unknown/stale paths first get a target settings retry after 120 seconds, then hook recreation after another 30 seconds, WGC recreation after 30 more seconds, and video-source rebuild after 60 more seconds. Desktop capture shares the policy with retry then video-source rebuild. Source-only actions preserve audio and encoded-output continuity. Successful source and composed-content observations clear escalation; source rebuilds do not erase failure progress, and action cooldowns survive evidence resets. Fresh both-black output may retry later but never warrants a video reset by itself.

Healthy source content with black/unknown/stale composed output targets the downstream path: rebind the scene, visibility, ordering and transforms after 15 seconds, without reinjecting healthy sources. Persistent downstream failure can request a video-mix reset after 120 seconds. An otherwise unusable capture can request that reset only after at least 300 seconds with stale composed observations and exhausted source recovery. Hard resets are limited to one per five minutes and run on the RPC/main lifecycle thread using the existing recorder/replay stop/reset/restart sequence. This can finalize a recording segment and clear replay history. It restarts the video pipeline, not the D3D11 device; a lost device is rebuilt by the same thread, and recovery after waking up is merged with it so that no two loops compete.

While the displays sleep nothing is retried or escalated: nobody sees the game, and many games show nothing.

Every automatic retry/recreation/escalation emits a pre-action `capture-recovery` snapshot with reason, action/level, previous backend, PID/HWND, dimensions, classifications, fingerprint-change/probe ages, retry counts, and time since previous recovery. Routine `capture-health` snapshots remain bounded by state changes and ten-second heartbeats.

## Encoding

Encoder choice, fallbacks and settings are in `encode/encoder_catalog.*`, `encoders.cpp` and `video_encoder.cpp`. The setting keeps the ids of the old app (`obs_nvenc_h264_tex` and so on). NVENC, AMF and Quick Sync read the NV12 textures of the compositor; `[encoder]` logs `zero_copy`, the reason when it is off, scaling and fallbacks. Constant bitrate, one pass, no lookahead or adaptive quantisation: the settings with the least GPU work. D3, D10 and D12 in `docs/DECISIONS.md` explain the shared session, B-frames and what happens when settings change.

Most of the core's memory is the driver's: an NVENC H.264 session with two B-frames takes about 320 MB of private memory at 2560x1440 (`docs/BENCHMARKS.md`).

## Sound

Every device has its own clock. `audio/source_timeline.h` places each stream on the media clock: the first packet and the first after a gap by its capture time, the following ones without a seam, and drift is corrected by reading up to 0.2 % faster or slower. Samples are never dropped or repeated for that. A block is mixed 40 ms after its last sample; a source with nothing to offer by then is silent in it. A device that delivers later than that is played later by the missing amount, and the others are not affected (`event=late_device`).

Windows queues what a render device took too early. A virtual device that takes samples in bursts (Voicemeeter was measured up to 32 ms ahead) therefore makes its sound late in any recording, and gives no sign of it.

### One app on its own track

Mix 0 is the master; configured audio row `i` uses mix `i + 1`. There are ten of them (`kMaxAudioRows`), and Settings offers no more sources than that; rows beyond it, from a file edited by hand, share the last one. Each output track's stream title is its row's source name (`audioTrackTitles`, track 0 `Playback Mix`), so the editor names a clip's tracks by what was recorded. Clips from older cores carry `ring-audio-N`/`rec-audio-N` titles and are named from the current row order. Adding, removing, reordering or swapping a row changes the titles and restarts the ring and an active recording, like any other track-layout change; enable/gain changes do not. Files name their tracks once, so what is written under the old names ends before the sources move, an encode session takes the names and the routing from the same rows, and the mixer starts every run empty instead of with the routing of the last one. An App audio row (`kind: "process"`) with `excludeFromDesktop: true` is an isolated app, and its audio must exist on exactly one row mix while mix 0 still contains it once. The app always saves App audio rows with the flag set (older settings are upgraded on load); the core still treats a row without it as a plain capture of the window's process, where the app is also heard in Desktop audio.

Never build the Desktop track by subtracting an app capture from an endpoint capture. Independent streams differ in buffering, clocks, resampling and gain, so cancellation leaves artifacts. `PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE` is also unsuitable: it excludes one tree from a system-wide capture that is not tied to an endpoint, so it also contains VoiceMeeter's own re-rendered mix and cannot exclude a second app.

When at least one enabled isolated app exists, `audio/isolation_controller.*` owns the isolated rows and every enabled Desktop (`output`) row:

- A row captures processes by PID with process loopback (`PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE`, Windows 10 19041+). It needs no window, so tray-hidden apps and the audio helper processes of browsers work.
- An isolated row captures every process tree rooted at a process with the row's executable (all instances; restarts and PID changes are followed by executable and creation time).
- A Desktop row enumerates shared-mode sessions on its endpoint (`IAudioSessionManager2`/`IAudioSessionControl2`) and captures the tree of each session owner unless the owner or an ancestor is an isolated executable. Process loopback hears a process on every endpoint, so a process with sessions on several filtered endpoints is captured on one row only: the row whose endpoint it is actively playing on, else the row it is already captured on (a new idle session must not move an app's audio to another track mid-recording), else the first row. Shard's own core executable is never a Desktop session owner: its process-loopback captures register as sessions on the endpoints they hear, and capturing a core yields silence.
- `INCLUDE_TARGET_PROCESS_TREE` reaches only the target and its direct children, not grandchildren (measured: a capture of `steam.exe` is silent for a game that Steam's launcher started, while the launcher's capture hears it). A session owner is therefore skipped only when its direct parent is already captured; deeper descendants get their own capture. Isolated apps follow the same rule: a session owner inside an isolated app's tree that the app's own captures do not reach is captured on the app's track.
- The mixer sums the streams of a row onto its mix and mix 0. One controller thread reconciles about once per second and immediately when a session appears. Only streams come and go; encoders, the ring and recordings are not restarted by that.

The routing decisions live in `audio_isolation.*` and are covered by `shard_audio_isolation_tests`.

Known limits, reported on stderr with the `[audio-isolation]` prefix:

- Process loopback has no single-process mode. A captured tree that also contains another track's root, such as a launcher with an audio session that started an isolated game, makes that subtree audible on both tracks. This is logged as `event=isolation_overlap state=degraded`.
- Isolating an executable also isolates the processes it launches.
- The Windows system-sounds session has no owning process tree and is absent from filtered Desktop audio (`event=system_sounds`).
- Process loopback is not endpoint-specific. A Desktop process that renders to several endpoints contributes all of its audio. Audio another router (for example VoiceMeeter's engine) re-renders as its own process cannot be split by app.
- An unavailable endpoint leaves its Desktop track silent until it returns (`event=endpoint_state`). Isolated apps keep recording.
- If process loopback or session enumeration fails persistently (`event=capture_failed`, `session_enumeration_failed`), every Desktop row falls back to whole-endpoint loopback so no audio is lost. This is logged as `event=isolation_state state=degraded`, isolated apps are then duplicated in Desktop audio until the audio configuration changes, and the state is not silently hidden. On builds without process loopback, the rows keep their original routes and `state=unavailable` is logged.

## Replay ring

The ring keeps encoded packets in RAM, limited by time and bytes, always starting at a keyframe. It keeps more than the visible history, so that an exact interval still has a keyframe before it.

AV1 keyframe handling is special: the ring parses AV1 OBUs because relying only on the encoder packet keyframe flag is insufficient for the supported NVENC path.

A save asks for "the last N seconds before this moment". The moment is a time on the media clock, the same clock as the packets. The worker waits until the encoder has delivered up to it (at most 30 s, while video keeps arriving) and never ends a clip after the newest video. `replay/clip.h` cuts to exact frames; earlier packets back to the keyframe become decode-only preroll that an MP4 edit list hides.

Save acceptance is synchronized with the save worker (`save_queue.h`): a request is accepted, given an id and acknowledged with `clip.queued` (inside the queue lock, before the worker can take it) only between the ring starting and `stopLocked()`; a rejected request (`clip.save` → `queued:false`) never enters the queue. Stopping closes acceptance atomically with telling the worker to finish, and the worker completes every accepted request while the ring is still intact, so each `clip.queued` gets exactly one terminal event even across concurrent stop/restart (`shard_save_queue_tests`). The interface tracks requests with `shared/include/shard/policy/clip_saves.h`: the button spins until that event, and "Saving clip…" appears only when a save takes longer than a second.

Game-only startup waits for a capture subject instead of briefly buffering empty video. Once a ring starts, initial source acquisition and later target/window transitions share the configured stop delay (15 seconds by default); a skipped readiness signal must not immediately discard newly buffered packets before that delay expires. The Replay history setting uses `game.graceSeconds` for both replay inactivity and automatic recording after the final game closes; zero stops immediately. Replay snapshots this setting atomically when config changes.

Stable source geometry uses live scene transforms when its aspect ratio and effective encoded dimensions/FPS match the current video path. For example, a 2560x1440 game with custom 1920x1080 output can fill the existing 1920x1080 canvas without restarting the pipeline, clearing replay history, or splitting recording. Native output-size, aspect-ratio or FPS changes of the subject that owns the canvas still require a restart of the pipeline and a new recording segment. The 1.5-second source-size stability gate remains in place and restarts with each subject. `capture-geometry` logs distinguish preserved history from a necessary format boundary, while `replay-ring` logs a sustained inactivity stop. The displayed counter reflects retained encoded packets, not an independent timer.

The canvas belongs to the subject it was fitted for (`CaptureCanvasOwner`). After a swap (game to game, desktop to game, game to desktop) the new subject is fitted inside the existing canvas, letterboxed if its aspect differs, and the ring keeps the previous subject's history (`replay_preserved=true reason=subject_switch`). A different subject takes over the canvas only after the ring has been idle — for example a game started after game-only mode's configured inactivity stop — or after a full video-pipeline restart. Auto mode therefore keeps the desktop canvas for games that appear while it is buffering. While the hook is the visible top layer, the WGC fallback beneath it is fitted to the hook's rectangle rather than the canvas, so a hook whose aspect differs from the window surface (a 4:3 game presented stretched on a 16:9 display) leaves black bars instead of exposing a stretched WGC copy; WGC fills the canvas normally whenever it is the selected backend.

## Recording

Recordings are fragmented MP4 (`record/mp4_writer.*`, `frag_keyframe+empty_moov`), so an interrupted file still plays and no final pass is needed. Packets go through a queue of at most 256 MB to a writer thread. When the disk cannot keep up, whole groups of pictures are dropped, sound continues, and the app shows `STORAGE_SLOW` (D13). A recording that ends because the pipeline restarts or the PC slept continues in a new file. Clips and recordings are written by the core itself; there is no helper program.

## Pacing diagnostics

`PerfMonitor` reads the pipeline's counters four times a second and the `\GPU Engine(*)\Utilization Percentage` PDH counters (English names, capture adapter only, split by engine and process) once a second. It emits `perf.stats`, logs `[perf]` on changes of the cause and every 30 s, and `[perf-session]` (elevation, launch mode, GPU priority, HAGS, adapter and driver, capture method, hook API and transport, sizes, encoder, zero-copy and settings) whenever a session starts. `[capture-method]` logs every change of the active method with its reason.

Every output tick is drawn and encoded or skipped for exactly one reason. `perf_analysis.h` attributes the losses of each slice:

| Counter | Cause shown |
| --- | --- |
| the GPU had not finished earlier frames | `gpu_starved` |
| the render thread woke up late | `gpu_starved` while the 3D engine is saturated, otherwise `render_stall` |
| the encoder held every surface | `encoder_overloaded` when the video engine is saturated or unknown; `gpu_starved` when the 3D engine is saturated, or when a zero-copy encoder has headroom and so waits behind the game |

Losses end as soon as the load does, because nothing was queued. Clips and recordings carry `lag` segments from the same history.

## Recording priority

Without administrator rights the raised GPU priority can fail (always for REALTIME). The opt-in Recording priority setting registers a per-user scheduled task (`\Shard\Recording priority <SID>`, RunLevel highest, ACL: SYSTEM/Administrators full, user read/execute) that runs a copy of the core runtime in `%ProgramFiles%\Shard\RecordingPriority\<SID>\core-bin` (admin-only, so the elevated binary cannot be swapped by the user account). `shardcore --priority-bridge` is the non-elevated stand-in the app starts: it starts the task with a random pipe name, verifies the pipe client's image path, relays stdout/stderr and the terminate request, and exits with the elevated supervisor's exit code; if the task or copy is missing or stale (e.g. after an update) it exits 124 and the app starts the core normally. Elevated cores harden DLL search and refuse to write clips/recordings where the user's non-elevated token cannot. The hook/injector payload is untouched.

Setup is refused without a UAC prompt when the signed-in account is a standard user (non-elevated default token): over-the-shoulder credentials would elevate a different SID, whose task and runtime this user could never start. The elevated helper also receives the requesting SID and refuses to act if its own token differs. Install is transactional: the runtime is staged beside the old copy and swapped by rename (a still-running elevated core makes the swap fail and is reported, leaving the old copy intact); a failed task registration or a post-install status check that is not `current` removes this SID's task and runtime, and the app never leaves the setting on after a failed install. Only the requesting SID's task/runtime are ever removed. Status (`current`) also checks that every file in the protected copy's manifest still exists at its recorded size and that no unlisted file was added (`runtime_copy_invalid`); sizes, not hashes, to keep launch cheap. The task runs at Task Scheduler priority 5 (normal); Shard changes no CPU priority class, thread priority or MMCSS. Recording priority counts as active only when the core is elevated **and** the priority was accepted (`gpuPriority: "set"`); the call is skipped on Intel adapters, which the UI and diagnostics (`recordingPrioritySummary` in `system-info.json`) report as unsupported. With HAGS on, Shard requests HIGH, which a non-elevated core already obtains (`[perf-session] elevated=false gpu_priority=set`), so the elevated launch changes nothing; the UI says so (`priority-hags`) and diagnostics report `limitedByHags`. Shard does not request REALTIME under HAGS: NVIDIA drivers have reported NVENC hangs with realtime GPU priority, more often with HAGS.

A swap of the runtime copy that was interrupted between its renames is repaired by restoring `core-bin.old` before anything else (`priority_runtime.*`, `shard_priority_tests`).

Hotkeys in games that run as administrator: Windows does not deliver input aimed at an elevated window to a lower-integrity hook, so the app's own keyboard hook (`ui/src/platform/windows/keyboard_hook_windows.cpp`) misses hotkeys while such a game has focus. An elevated core therefore runs its own non-consuming `WH_KEYBOARD_LL` hook (`platform/windows/global_shortcuts_windows.cpp`, accelerators parsed by `hotkey_combo.h`) and answers `hotkeys.bind` as supported; the app then ignores its own hook and triggers on `hotkey.pressed`. A core without administrator rights answers unsupported and the app keeps its own hook. Keys are never swallowed and nothing is injected into the game (low-level hooks run in the hooking process); the core never logs key presses, only the bound accelerators. `game.changed` and `game.sessions` carry `elevated` for the game process (read with `PROCESS_QUERY_LIMITED_INFORMATION` + `TokenElevation`, which a normal core may do); without an elevated core the app shows a once-per-game overlay/notification and the `hotkeys-elevated-notice` on Capture and Settings › Hotkeys.

## Logs and tests

The first line on stdout is `PORT <n>`; everything else goes to stderr through `log.*`, where callers only format and enqueue and one thread writes. `Events::emit` enqueues too; the server's sender thread does the WebSocket work.

For changes to capture, replay, sources or encoders run the `core` scope and the scenarios of `docs/VERIFYING.md`; `stress` reproduces a starved GPU.
