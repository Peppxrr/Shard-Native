#!/usr/bin/env bash
# Makes the Linux release files from a finished Release build.
#
#   bash scripts/package.sh [--build-dir build/linux-release] [--out-dir dist/<version>-linux]
#                           [--previous <folder>] [--release-notes <file.md>] [--stage-only] [--vpk <vpk.dll>]
#
# 1. Builds <out-dir>/Shard.AppDir: the three executables, the assets and the
#    licences. FFmpeg, PipeWire and the Wayland libraries come from the
#    system (Fedora with RPM Fusion is the reference, docs/LINUX.md).
# 2. Checks it: every shared library is found, no run path or asset path of the
#    build machine in the executables, versions match VERSION, size budget.
# 3. Unless --stage-only: packs it with vpk into <out-dir>/release
#    (Shard.AppImage, full and delta package, releases.linux.json).
#
# --previous is a folder with the last release's releases.linux.json and full
# package; without it there is no delta.
# The build must be configured with -DSHARD_UI_USE_SOURCE_ASSETS=OFF.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
version="$(tr -d '[:space:]' <"$root/VERSION")"
build="$root/build/linux-release"
out="$root/dist/$version-linux"
previous=""
notes=""
stage_only=0
vpk=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-dir) build="$2"; shift 2 ;;
    --out-dir) out="$2"; shift 2 ;;
    --previous) previous="$2"; shift 2 ;;
    --release-notes) notes="$2"; shift 2 ;;
    --stage-only) stage_only=1; shift ;;
    --vpk) vpk="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
fail() { echo "package: $1" >&2; exit 1; }

cache_value() { sed -n "s/^$1:[A-Z]*=//p" "$build/CMakeCache.txt" | head -n 1; }
[[ -f "$build/CMakeCache.txt" ]] || fail "no build in $build"
[[ "$(cache_value CMAKE_BUILD_TYPE)" == Release ]] || fail "$build is not a Release build"
[[ "$(cache_value SHARD_UI_USE_SOURCE_ASSETS)" =~ ^(OFF|0|FALSE|NO)$ ]] ||
  fail "configure the build with -DSHARD_UI_USE_SOURCE_ASSETS=OFF; otherwise shard reads its assets from this checkout"
vcpkg_installed="$(cache_value VCPKG_INSTALLED_DIR)"

# 1. The AppDir. Velopack puts its own files into usr/bin as well. It would
# write a generic desktop entry if it got a plain folder; the name
# com.shard.app is what the desktop knows hotkeys and notifications by.
mkdir -p "$out"
out="$(cd "$out" && pwd)"
app="$out/Shard.AppDir"
bin="$app/usr/bin"
rm -rf -- "$app"
mkdir -p "$bin/assets" "$bin/licenses" "$app/usr/share/icons/hicolor/256x256/apps"
install -m 755 "$build/ui/shard" "$build/core/shardcore" "$build/export/shard-export" "$bin/"
# The obs-vkcapture libraries, which the core installs for games. A build
# without Vulkan headers has none and captures games from the desktop.
if [[ -d "$build/core/vkcapture" ]]; then
  mkdir "$bin/vkcapture"
  install -m 755 "$build"/core/vkcapture/*.so "$bin/vkcapture/"
else
  echo "package: built without obs-vkcapture, so games are only captured from the desktop" >&2
fi
(cd "$root/ui/assets" && tar -cf - --exclude=./icons/upstream .) | tar -xf - -C "$bin/assets"
install -m 644 "$root/licenses/Inter-LICENSE.txt" "$bin/assets/fonts/"
install -m 644 "$root"/licenses/*.txt "$bin/licenses/"
install -m 644 "$root/LICENSE" "$root/NOTICE" "$bin/"
python3 -I "$root/scripts/make_notices.py" --platform linux --vcpkg "$vcpkg_installed/x64-linux" --out "$bin/THIRD-PARTY-NOTICES.txt"
install -m 755 "$root/packaging/linux/AppRun" "$app/AppRun"
install -m 644 "$root/packaging/linux/com.shard.app.desktop" "$app/"
echo "X-AppImage-Version=$version" >>"$app/com.shard.app.desktop"
for icon in com.shard.app.png .DirIcon usr/share/icons/hicolor/256x256/apps/com.shard.app.png; do
  install -m 644 "$root/ui/assets/app-icons/icon-256.png" "$app/$icon"
done
[[ -z "$(find "$app" -type l)" ]] || fail "the AppDir contains links"

# 2. Checks.
for program in shard shardcore shard-export; do
  missing="$(ldd "$bin/$program" | grep 'not found' || true)"
  [[ -z "$missing" ]] || fail "$program misses libraries: $missing"
  if ldd "$bin/$program" | grep -F "$vcpkg_installed"; then fail "$program loads a library from the build machine"; fi
  path="$(readelf -d "$bin/$program" | sed -n 's/.*(R\(UN\)\?PATH).*\[\(.*\)\]/\2/p')"
  [[ -z "$path" || "$path" == '$ORIGIN' ]] || fail "$program has the run path $path"
  if grep -qaF "$root/ui/assets" "$bin/$program"; then
    fail "$program contains the path of this checkout's assets; rebuild with -DSHARD_UI_USE_SOURCE_ASSETS=OFF"
  fi
  grep -qaF "$version" "$bin/$program" || fail "$program does not contain the version $version"
done
app_bytes="$(du -sb --apparent-size "$app" | cut -f1)"
budget() { # budget <name> <bytes>
  local limit
  limit="$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["linux"][sys.argv[2]])' "$root/packaging/size-budget.json" "$1")"
  echo "  $1: $2 bytes (limit $limit)"
  (($2 <= limit)) || fail "$1 is $2 bytes, over the budget of $limit in packaging/size-budget.json"
}
echo "Shard $version for Linux"
budget appFolder "$app_bytes"
printf '{"version":"%s","appFolder":%s}\n' "$version" "$app_bytes" >"$out/size-report.json"
if [[ $stage_only == 1 ]]; then
  echo "==> Staged and checked $app; --stage-only, so no packages"
  exit 0
fi

# 3. Velopack packages.
if [[ -z "$vpk" ]]; then
  vpk_version="$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["vpk"]["version"])' "$root/runtime-dependencies.json")"
  vpk="$root/tmp/tools/vpk/$vpk_version/tools/net10.0/any/vpk.dll"
fi
[[ -f "$vpk" ]] || fail "vpk not found at $vpk; run scripts/fetch-vpk.sh"
command -v dotnet >/dev/null || fail "the .NET runtime is needed to run vpk"
command -v mksquashfs >/dev/null || fail "mksquashfs (squashfs-tools) is needed to make an AppImage"
release="$out/release"
rm -rf -- "$release"
mkdir -p "$release"
previous_package=""
if [[ -n "$previous" ]]; then
  # vpk makes a delta from the newest full package it finds next to the feed.
  cp -- "$previous/releases.linux.json" "$release/"
  previous_package="$(python3 -I - "$previous" <<'PY'
import hashlib, json, pathlib, sys
folder = pathlib.Path(sys.argv[1])
assets = json.loads((folder / "releases.linux.json").read_text(encoding="utf-8-sig"))["Assets"]
full = [a for a in assets if a["Type"] == "Full"]
if full:
    last = max(full, key=lambda a: [int(part) for part in a["Version"].split("-")[0].split(".")])
    name = last["FileName"]
    if pathlib.PurePath(name).name != name:
        sys.exit(f"unsafe file name in the previous feed: {name}")
    if hashlib.sha1((folder / name).read_bytes()).hexdigest().upper() != last["SHA1"].upper():
        sys.exit(f"{name} does not match the previous feed")
    print(name)
PY
)"
  if [[ -n "$previous_package" ]]; then cp -- "$previous/$previous_package" "$release/"; fi
fi
if [[ -z "$notes" ]]; then
  # The section "## <version>" of CHANGELOG.md, like package.ps1.
  notes="$out/release-notes.md"
  if [[ -f "$root/CHANGELOG.md" ]]; then
    awk -v title="## $version" '/^## /{ inside = ($0 == title); next } inside' "$root/CHANGELOG.md" >"$notes"
  else
    : >"$notes"
  fi
  if ! grep -q '[^[:space:]]' "$notes"; then echo "Shard $version" >"$notes"; fi
fi
dotnet "$vpk" --skip-updates --yes pack --packId Shard --packVersion "$version" --packDir "$app" --mainExe shard \
  --packTitle Shard --packAuthors "Shard contributors" --releaseNotes "$notes" --channel linux --runtime linux-x64 \
  --outputDir "$release" --delta BestSize
if [[ -n "$previous_package" ]]; then rm -- "$release/$previous_package"; fi
# For vpk's own upload command and for Squirrel, which Shard never used.
rm -f -- "$release/assets.linux.json" "$release/RELEASES-linux" "$release/RELEASES"
[[ -f "$release/Shard.AppImage" ]] || fail "vpk did not write Shard.AppImage"
budget appImage "$(stat -c %s "$release/Shard.AppImage")"
(cd "$release" && sha256sum -- * >"$out/SHA256SUMS.txt" && mv "$out/SHA256SUMS.txt" .)
echo "==> Release files in $release"
