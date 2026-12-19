#!/usr/bin/env bash
# Fetches pinned runtime dependencies (Velopack C library; FFmpeg runtime is
# Windows-only, Linux uses system FFmpeg) into ignored vendor/ folders.
# Every download is verified against runtime-dependencies.json SHA-256.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
skip_ffmpeg=0
skip_velopack=0
for arg in "$@"; do
  case "$arg" in
    --skip-ffmpeg) skip_ffmpeg=1 ;;
    --skip-velopack) skip_velopack=1 ;;
    *) echo "unknown argument: $arg" >&2; exit 2 ;;
  esac
done

command -v sha256sum >/dev/null || { echo "sha256sum required" >&2; exit 1; }
command -v unzip >/dev/null || { echo "unzip required" >&2; exit 1; }
command -v curl >/dev/null || { echo "curl required" >&2; exit 1; }

fetch_pinned() { # fetch_pinned <url> <sha256> <dest>
  local url="$1" sha="$2" dest="$3"
  echo "Downloading $url"
  curl -fL --retry 3 -o "$dest" "$url"
  local actual
  actual="$(sha256sum "$dest" | awk '{print tolower($1)}')"
  if [[ "$actual" != "${sha,,}" ]]; then
    echo "SHA-256 mismatch: expected ${sha,,}, got $actual; refusing unpinned download" >&2
    rm -f -- "$dest"
    exit 1
  fi
}

work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

if [[ $skip_ffmpeg == 0 && "$(uname -s)" == Linux ]]; then
  echo "FFmpeg uses the system RPM Fusion build on Linux (ffmpeg-devel); nothing to fetch."
fi

if [[ $skip_velopack == 0 ]]; then
  mapfx=()
  if command -v python3 >/dev/null; then
    readarray -t mapfx < <(python3 - "$root/runtime-dependencies.json" <<'PY'
import json, sys
v = json.load(open(sys.argv[1], encoding="utf-8"))["velopack"]
print(v["url"]); print(v["sha256"])
PY
)
    url="${mapfx[0]}"; sha="${mapfx[1]}"
  else
    echo "python3 required to read runtime-dependencies.json" >&2; exit 1
  fi
  zip="$work/velopack.zip"
  fetch_pinned "$url" "$sha" "$zip"
  rm -rf -- "$work/extract"
  mkdir -p "$work/extract"
  unzip -q "$zip" -d "$work/extract"
  final="$root/vendor/velopack"
  rm -rf -- "$final"
  mkdir -p "$final"
  cp -a "$work/extract/." "$final/"
  echo "Velopack C library ready at vendor/velopack"
fi
