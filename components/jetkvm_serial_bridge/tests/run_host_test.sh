#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
binary="$(mktemp)"
trap 'rm -f "$binary"' EXIT

cc -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$repo_root/components/jetkvm_serial_bridge/include" \
  "$repo_root/components/jetkvm_serial_bridge/jetkvm_serial_bridge.c" \
  "$repo_root/components/jetkvm_serial_bridge/tests/test_jetkvm_serial_bridge.c" \
  -o "$binary"
"$binary"
