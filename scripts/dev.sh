#!/usr/bin/env bash
# Fast inner-loop build for development checkouts and git worktrees (Linux).
#
#   bash scripts/dev.sh                                  # build everything (Release)
#   bash scripts/dev.sh --target shardcore               # one or more targets (comma separated)
#   bash scripts/dev.sh --target shard_tests --test shard_tests
#   bash scripts/dev.sh --config Debug --reconfigure --define SHARD_UI_USE_SOURCE_ASSETS=OFF
#
# Reuses vcpkg_installed and vendor/velopack of the main checkout, so a
# worktree never rebuilds dependencies. Use scripts/build.sh for a
# from-scratch build that installs them.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
config=Release
targets=()
test=""
test_dir=""
reconfigure=0
defines=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --config) config="$2"; shift 2 ;;
    --target) IFS=, read -r -a more <<<"$2"; targets+=("${more[@]}"); shift 2 ;;
    # CTest regular expression; runs after a successful build.
    --test) test="$2"; shift 2 ;;
    # Only the tests of one part, for example "core" or "ui".
    --test-dir) test_dir="$2"; shift 2 ;;
    --reconfigure) reconfigure=1; shift ;;
    --define) defines+=("-D$2"); shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ "$config" == Release || "$config" == Debug ]] || { echo "--config must be Release or Debug" >&2; exit 2; }

# The first worktree in the list is the main checkout.
deps="${SHARD_DEPS_ROOT:-}"
if [[ -z "$deps" ]]; then
  deps="$(git -C "$root" worktree list --porcelain | sed -n '1s/^worktree //p')"
  deps="${deps:-$root}"
fi
[[ -d "$deps/vcpkg_installed/x64-linux" ]] || { echo "No vcpkg_installed under $deps. Run scripts/build.sh there once." >&2; exit 1; }
[[ -n "${VCPKG_ROOT:-}" ]] || { echo "VCPKG_ROOT is not set (see docs/DEPENDENCIES.md)" >&2; exit 1; }

preset="linux-${config,,}"
build="$root/build/$preset"
if [[ $reconfigure == 1 || ! -f "$build/build.ninja" ]]; then
  (cd "$root" && cmake --preset "$preset" "-DSHARD_DEPS_ROOT=$deps" "-DVCPKG_INSTALLED_DIR=$deps/vcpkg_installed" \
    -DVCPKG_MANIFEST_INSTALL=OFF "${defines[@]}")
fi
args=(--build "$build")
if [[ ${#targets[@]} -gt 0 ]]; then args+=(--target "${targets[@]}"); fi
cmake "${args[@]}"
if [[ -n "$test" ]]; then
  ctest --test-dir "$build/$test_dir" --output-on-failure -R "$test"
fi
