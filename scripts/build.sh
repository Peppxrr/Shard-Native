#!/usr/bin/env bash
# Shard Native Linux build orchestrator (Fedora reference distro).
#
#   bash scripts/build.sh              # Release build (linux-release preset)
#   bash scripts/build.sh --config Debug
#   bash scripts/build.sh --skip-deps
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
config=Release
skip_deps=0
defines=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --config) config="$2"; shift 2 ;;
    --skip-deps) skip_deps=1; shift ;;
    # CMake variables, for example SHARD_UI_USE_SOURCE_ASSETS=OFF for a package.
    --define) defines+=("-D$2"); shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ "$config" == Release || "$config" == Debug ]] || { echo "--config must be Release or Debug" >&2; exit 2; }

if [[ -z "${VCPKG_ROOT:-}" ]]; then
  echo "VCPKG_ROOT is not set. Clone and bootstrap vcpkg, then export VCPKG_ROOT (see docs/DEPENDENCIES.md)." >&2
  exit 1
fi
[[ -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ]] || { echo "vcpkg toolchain not found under VCPKG_ROOT=$VCPKG_ROOT" >&2; exit 1; }

if [[ $skip_deps == 0 ]]; then
  bash "$root/scripts/fetch-deps.sh"
fi

preset="linux-$([[ "$config" == Release ]] && echo release || echo debug)"
cd "$root"
cmake --preset "$preset" "${defines[@]}"
cmake --build --preset "$preset" --parallel
echo "==> Built Shard Native ($preset): build/$preset/{core/shardcore,ui/shard,export/shard-export}"
