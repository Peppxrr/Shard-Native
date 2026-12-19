#!/usr/bin/env bash
# Shard Native verification scope router (Linux).
#
# Usage: bash scripts/verify.sh [core] [shared] [media] [ui] [release] [--plan] [--config Debug|Release]
#
# Each scope builds one part and runs every test CTest knows there; `media`
# includes the export worker. `release` builds everything in Release the way it
# is shipped, runs all tests, proves that a changed Game Capture payload is
# refused, and stages and checks the package. Tests that need a GPU or a
# desktop report themselves as skipped without it.
#
# Default scopes: core shared ui. Logs go to tmp/verify/<run>/summary.json.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
usage="Usage: bash scripts/verify.sh [core] [shared] [media] [ui] [release] [--plan] [--config Debug|Release]"
scopes=()
plan=0
config=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --plan) plan=1; shift ;;
    --config) config="$2"; shift 2 ;;
    core|shared|media|ui|release) scopes+=("$1"); shift ;;
    *) echo "$usage" >&2; exit 2 ;;
  esac
done
if [[ ${#scopes[@]} -eq 0 ]]; then scopes=(core shared ui); fi
release=0
for s in "${scopes[@]}"; do if [[ "$s" == release ]]; then release=1; fi; done
if [[ -z "$config" ]]; then
  if [[ $release == 1 ]]; then config=Release; else config=Debug; fi
fi

# A step is a name and a script with its arguments, separated by spaces. The
# arguments never contain one.
step_ids=(); step_cmds=()
add_step() { step_ids+=("$1"); step_cmds+=("$2"); }

if [[ $release == 1 ]]; then
  deps="${SHARD_DEPS_ROOT:-$(git -C "$root" worktree list --porcelain | sed -n '1s/^worktree //p')}"
  packaged="SHARD_UI_USE_SOURCE_ASSETS=OFF"
  if [[ -d "${deps:-$root}/vcpkg_installed/x64-linux" ]]; then
    add_step build "dev.sh --config $config --reconfigure --define $packaged"
  else
    # A fresh clone: fetch the pinned dependencies first.
    add_step build "build.sh --config $config --define $packaged"
  fi
  add_step tests "dev.sh --config $config --test ."
  add_step test-verify-payload "test-verify-payload.sh"
  if [[ "$config" == Release ]]; then add_step package "package.sh --stage-only"; fi
else
  for s in "${scopes[@]}"; do
    # media also holds the fixtures the export tests use, so both go together.
    if [[ "$s" == media ]]; then parts=(media export); else parts=("$s"); fi
    for part in "${parts[@]}"; do
      add_step "$part" "dev.sh --config $config --target $part/all --test . --test-dir $part"
    done
  done
fi

echo "Verification: ${scopes[*]} ($config)"
if [[ $plan == 1 ]]; then
  for i in "${!step_ids[@]}"; do echo "  ${step_ids[$i]}: scripts/${step_cmds[$i]}"; done
  exit 0
fi

log_dir="$root/tmp/verify/$(date -u +%Y-%m-%dT%H-%M-%S-%3NZ)-$$"
mkdir -p "$log_dir"
echo "Logs: $log_dir"
results=""
write_summary() { # write_summary <status>
  local names
  names="$(printf '"%s",' "${scopes[@]}")"
  printf '{"schemaVersion":1,"status":"%s","scopes":[%s],"results":[%s]}\n' "$1" "${names%,}" "${results%,}" >"$log_dir/summary.json"
}
for i in "${!step_ids[@]}"; do
  id="${step_ids[$i]}"
  read -r -a command <<<"${step_cmds[$i]}"
  log="$log_dir/$id.log"
  echo "RUN  $id"
  start=$SECONDS
  code=0
  bash "$root/scripts/${command[0]}" "${command[@]:1}" >"$log" 2>&1 || code=$?
  seconds=$((SECONDS - start))
  results+="{\"step\":\"$id\",\"code\":$code,\"seconds\":$seconds},"
  if [[ $code -ne 0 ]]; then
    write_summary failed
    echo "FAIL $id (${seconds}s). Full log: $log"
    tail -n 20 "$log"
    exit 1
  fi
  write_summary running
  echo "PASS $id (${seconds}s)"
done
write_summary passed
echo "PASS ${#step_ids[@]} checks. Verification complete; no broader checks implied."
