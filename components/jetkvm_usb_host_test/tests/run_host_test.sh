#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
binary="$(mktemp)"
trap 'rm -f "$binary"' EXIT

cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$repo_root/components/jetkvm_usb_host_test" \
  "$repo_root/components/jetkvm_usb_host_test/jetkvm_usb_host_test_core.c" \
  "$repo_root/components/jetkvm_usb_host_test/tests/test_usb_host_test_core.c" \
  -o "$binary"
"$binary"
