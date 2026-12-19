#!/usr/bin/env bash
# Puts the pinned Velopack packaging tool (vpk) into tmp/tools/vpk/<version>/,
# checked against the SHA-256 in runtime-dependencies.json. Nothing outside the
# checkout changes. See fetch-vpk.ps1. Usage: bash scripts/fetch-vpk.sh
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
pin() { python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["vpk"][sys.argv[2]])' "$root/runtime-dependencies.json" "$1"; }
target="$root/tmp/tools/vpk/$(pin version)"
dll="$target/tools/net10.0/any/vpk.dll"
if [[ -f "$dll" && "$(cat "$target/.sha256" 2>/dev/null)" == "$(pin sha256)" ]]; then
  echo "$dll"
  exit 0
fi
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
curl -fL --proto '=https' --retry 3 -o "$work/vpk.nupkg" "$(pin url)" >&2
echo "$(pin sha256)  $work/vpk.nupkg" | sha256sum -c - >&2
rm -rf -- "$target"
mkdir -p "$target"
unzip -q "$work/vpk.nupkg" -d "$target"
[[ -f "$dll" ]] || { echo "the vpk package has no tools/net10.0/any/vpk.dll" >&2; exit 1; }
pin sha256 >"$target/.sha256"
echo "$dll"
