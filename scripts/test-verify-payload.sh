#!/usr/bin/env bash
# Proves that the Linux payload gate accepts the official files and refuses
# changed, unsigned and foreign ones.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
bash "$root/scripts/verify-payload.sh"
python3 "$root/scripts/test_verify_payload.py"
