# Dependencies and pins

Every dependency is either in `vcpkg.json` (manifest mode, pinned by the vcpkg baseline in `vcpkg-configuration.json`) or fetched by a hash-checked script (`scripts/fetch-deps.ps1` / `.sh`) against a fixed SHA-256 in `runtime-dependencies.json`. No moving "latest" URLs. Fetched directories (`vendor/ffmpeg`, `vendor/velopack`, `vcpkg_installed`, `build`, `tmp`) are ignored and never committed.

## Pinned toolchain

| Item | Pin | Source |
| --- | --- | --- |
| vcpkg baseline | `5ef5ee3dbcee8f02d9714d0559bb158cf04f2a2b` | `vcpkg-configuration.json` default registry `https://github.com/microsoft/vcpkg` |
| CMake / Ninja | CMake >= 3.28, Ninja | system/CI |
| C++ | C++20 | MSVC v143 + Windows SDK 10.0.26100.0; GCC 14+ / Clang 18+ on Linux |

## vcpkg manifest dependencies (x64-windows / x64-linux)

Resolved versions from the pinned baseline (`vcpkg_installed/vcpkg/status`):

| Dependency | Version | Used for | License | Notes |
| --- | --- | --- | --- | --- |
| SDL3 (`sdl3`) | 3.4.22 | UI windowing/input/events | Zlib | linked by `shard` |
| RmlUi (`rmlui[freetype,svg]`) | 6.3 | UI engine (HTML/CSS-like RML/RCSS) | MIT | SVG plugin via `lunasvg`; the renderers are our own (`ui/src/render`, D7) |
| FreeType (`freetype`) | 2.15.0 | RmlUi font rendering | FTL / GPL-2.0 (dual) | comes with `rmlui[freetype]` |
| HarfBuzz | not pulled | text shaping | MIT | RmlUi 6.3 vcpkg port exposes only `freetype`, `svg`, `lua`, `lottie` — no shaping feature. Scripts that need shaping (Arabic, Indic) are drawn letter by letter. |
| nlohmann-json (`nlohmann-json`) | 3.12.0 | JSON in all programs | MIT | |
| ixwebsocket (`ixwebsocket`, default-features off) | 13.0.0 | localhost JSON-RPC WebSocket (server + UI client) | BSD-3-Clause | no TLS/zlib features. v13 requires `ix::initNetSystem()` and sends an Origin header by default — handled in `core/src/server.cpp` and `ui/src/services/core_client.cpp` |
| SQLite3 (`sqlite3`) | 3.55.0 (json1) | `library.db` clip library | Public Domain | |

Transitive vcpkg packages resolved by the baseline: `zlib` 1.4, `libpng` 1.6.59, `bzip2` 1.0.8, `brotli` 1.2.1, `itlib` 1.12.2, `robin-hood-hashing` 3.11.5, `lunasvg` 3.5.0, `plutovg` 1.3.3, `vcpkg-cmake*`/`vcpkg-make` host tools. License texts are in `licenses/`.

### x264 and x265

Both come inside Shard's FFmpeg build (`--enable-libx264 --enable-libx265`, linked statically into the FFmpeg DLLs). Neither is a vcpkg dependency.

## Hash-checked fetch pins (`runtime-dependencies.json`)

| Item | Version | Source URL | SHA-256 | License | Staged at |
| --- | --- | --- | --- | --- | --- |
| OBS official signed Game Capture payload | 32.2.1 (OBS commit `0052d024fd6a5ff1aa04c76cbdffd3085a5dfacc`) | Upstream `OBS-Studio-32.2.1-Windows-x64.zip` (see `vendor/obs-hook-payload/32.2.1/manifest.json`) | per-file SHA-256 + signer thumbprints in manifest (verified at configure/build/CI) | GPL-2.0 + OBS trademark note | `vendor/obs-hook-payload/32.2.1/` (byte-for-byte, committed; never modify/re-sign) |
| FFmpeg Shard build | 9.0.1 revision 1 | `https://github.com/Peppxrr/Shard/releases/download/ffmpeg-9.0.1-1/shard-ffmpeg-9.0.1-1-win64.zip` | `1a06481240d2ffc06abd608065d3133c21cac512d3249c4fc81634dbcdc10a92` | GPL-2.0-or-later (archive `LICENSE`, `--enable-gpl` without `--enable-version3`) | `vendor/ffmpeg/bin` (ignored). The archive holds `bin/` only; `scripts/ffmpeg/make-dev-package.ps1` adds headers and import libraries. `fetch-deps.ps1` copies only the DLLs Shard links (not `avdevice`, `ffmpeg.exe`, `ffprobe.exe`). The recipe for revision 2 (`scripts/ffmpeg/build-windows.sh`, not built yet) drops libavdevice and the programs and adds `licenses/` with the licence files of every statically linked library. Linux uses system FFmpeg from RPM Fusion (`ffmpeg-devel`). |
| Velopack C/C++ library (`velopack_libc`) | 1.2.161 | `https://github.com/velopack/velopack/releases/download/1.2.161/velopack_libc_1.2.161.zip` | `31de8f2cf05a47bd5328a9f98b0c41aec1582156f6075f1058b26941f7f17c20` | MIT | `vendor/velopack` (ignored); `cmake/velopack_import.cmake` defines `Velopack::Velopack` (static library) if present. Used by `ui/src/update`. |
| vpk CLI | 1.2.161 | `https://api.nuget.org/v3-flatcontainer/vpk/1.2.161/vpk.1.2.161.nupkg` | `ac9be73846d9a7a76483f8684abd1503cd50703b992727429dcdc045589c5e08` | MIT | `tmp/tools/vpk/1.2.161` (ignored), unpacked by `scripts/fetch-vpk.ps1` after the hash check and run with `dotnet`; never installed as a global tool. Needs .NET 10. |

## Test framework

Standalone C++ test executables (`shard_tests`, `shard_capture_resilience_tests`, `shard_audio_isolation_tests`, `shard_perf_tests`, `shard_priority_tests`, `shard_save_queue_tests`) and a small harness in `shared/tests/test_util.h`. Registered with CTest.

## Linux system packages (`scripts/linux/install-deps-fedora.sh`)

RPM Fusion enabled: `ffmpeg-devel`, `x264-devel`, `openssl`, `openssl-devel`, `osslsigncode`, `jq`, `wayland-devel`, `wayland-protocols-devel`, `libxkbcommon-devel`, X11/xcb development headers, `mesa-libEGL-devel`, `mesa-libGL-devel`, `libglvnd-devel`, `libdrm-devel`, `vulkan-headers`, `vulkan-loader-devel`, `pipewire-devel`, `pulseaudio-libs-devel`, `libva-devel`, `systemd-devel`, `glib2-devel`, `freetype-devel`, `fontconfig-devel`, `libpng-devel`, plus vcpkg build prerequisites (`autoconf`, `automake`, `libtool`, `bison`, `flex`, `perl`, `python3`, `zip`, `unzip`, `tar`, `pkgconf`, `gcc-c++`, `ninja-build`, `cmake`).

SDL3 is built on Linux with `dbus`, `wayland` and `x11` only. Its default features build a second PipeWire (and PulseAudio, JACK, GLib), which `shardcore` would then link instead of the system's.

## Assets & licenses

- UI icons: Feather Icons (MIT) and Lucide (ISC); `licenses/Feather-LICENSE.txt`, `licenses/Lucide-LICENSE.txt`.
- UI font: Inter 4.001 (SIL Open Font License 1.1), `ui/assets/fonts/Inter.ttf`, `licenses/Inter-LICENSE.txt`; the package also puts the licence next to the font.
- All third-party license texts collected under `licenses/`; root `LICENSE` (GPL-2.0) and `NOTICE`.
- Packages carry `THIRD-PARTY-NOTICES.txt`, written by `scripts/make_notices.py` from `packaging/third-party.json` with the licence texts of the vcpkg tree that was linked.

## Updating a dependency

1. Change the pin deliberately (vcpkg baseline / `vcpkg.json`, or `runtime-dependencies.json` URL + SHA-256 + version).
2. Update `docs/DEPENDENCIES.md` and `licenses/` if the license/version changed.
3. Run `scripts/fetch-deps.*` when a fetched pin changed and verify its SHA-256 failure path.
4. Run `scripts/verify.ps1 -Scope release` (or `scripts/verify.sh release`).
