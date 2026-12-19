#!/usr/bin/env bash
# Official signed OBS Game Capture payload gate on Linux: SHA-256, the pinned
# signer certificate and the signature itself (scripts/verify_payload.py), and
# a second opinion on the signature by osslsigncode (installed by
# scripts/linux/install-deps-fedora.sh). Never skip this gate; a mismatch
# fails the build.
#
# Usage: bash scripts/verify-payload.sh [payload-dir [--staged]]
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
command -v python3 >/dev/null || { echo "python3 is required to verify the payload" >&2; exit 1; }
command -v osslsigncode >/dev/null || { echo "osslsigncode is required to verify the payload signature (dnf install osslsigncode)" >&2; exit 1; }

payload_dir="${1:-}"
if [[ -z "$payload_dir" ]]; then
  payload_dir="$root/$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1], encoding="utf-8"))["obs"]["hookPayload"])' "$root/runtime-dependencies.json")"
fi

# When the pinned OBS submodule is checked out, its commit must match the
# release the payload was taken from.
if [[ -e "$root/vendor/obs-studio/.git" ]]; then
  expected="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1], encoding="utf-8-sig"))["obsCommit"])' "$payload_dir/manifest.json")"
  actual="$(git -C "$root/vendor/obs-studio" rev-parse HEAD)"
  if [[ "$actual" != "$expected" ]]; then
    echo "Embedded OBS source and official payload release mismatch: expected OBS commit $expected, got $actual" >&2
    exit 1
  fi
fi

python3 "$root/scripts/verify_payload.py" --payload "$payload_dir" ${2:+"$2"}

log="$(mktemp)"
trap 'rm -f -- "$log"' EXIT
for file in "$payload_dir"/*.dll "$payload_dir"/*.exe; do
  # Without the publisher's root certificate osslsigncode reports an
  # untrusted chain and a non-zero result. The signer is pinned above, so what
  # counts here is its verdict on the signature.
  osslsigncode verify -in "$file" >"$log" 2>&1 || true
  if ! grep -q "Signature verification: ok" "$log"; then
    cat "$log" >&2
    echo "Official OBS Game Capture payload Authenticode verification failed for $file" >&2
    exit 1
  fi
done
