#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d "${TMPDIR:-/tmp}/mk61-bank-pages.XXXXXX")"
trap 'rm -rf "$work"' EXIT
flags=()
if [[ "${MK61_TEST_SANITIZERS:-0}" == 1 ]]; then
  flags=(-fsanitize=address,undefined -fno-sanitize-recover=all)
fi
clang++ -std=c++17 -O2 -Wall -Wextra -Werror "${flags[@]}" \
  -I"$root/code" "$root/tests/core_bank_pages_self_test.cpp" -o "$work/pages"
"$work/pages"
