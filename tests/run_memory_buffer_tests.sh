#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
sanitizer_flags=()
if [[ "${MK61_TEST_SANITIZERS:-0}" == "1" ]]; then
  sanitizer_flags=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi

build_and_run() {
  local name="$1"
  local expected_size="$2"
  shift 2
  local out="${TMPDIR:-/tmp}/memory_buffers_self_test_$name"
  clang++ -std=c++17 -Wall -Wextra -Werror \
    -DMK61_ENABLE_FOCAL=0 \
    -DMK61_ENABLE_TINYBASIC=0 \
    -DMK61_EXPECTED_EXCLUSIVE_BUFFER_SIZE="$expected_size" \
    "$@" \
    "${sanitizer_flags[@]}" \
    "$root/tests/memory_buffers_self_test.cpp" \
    "$root/code/exclusive_buffer.cpp" \
    "$root/code/language_workspace.cpp" \
    "$root/code/shared_memory.cpp" \
    "$root/code/shared_scratch.cpp" \
    "$root/code/workspace_swap.cpp" \
    "$root/code/zx0.cpp" \
    "$root/code/zx0_encode.cpp" \
    -o "$out"
  "$out"
}

build_and_run host 8192 -DMK61_DISPLAY_UC1609
# Проверяет и компактный размер, и то, что полный профиль платы включает
# буфер в отдельной translation unit без предварительного include config.h.
build_and_run f401 1536 -DSTM32F401xC -DMK61_BOARD_CLASSIC_V3
build_and_run compact 1536 -DSTM32F401xC -DMK61_BOARD_CLASSIC_V3 \
  -DMK61_ENABLE_INTERNAL_STATISTICS=0
build_and_run compact-large 8192 -DMK61_DISPLAY_UC1609 \
  -DMK61_ENABLE_INTERNAL_STATISTICS=0

no_bulk_out="${TMPDIR:-/tmp}/memory_buffers_no_bulk_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror \
  -DMK61_ENABLE_FOCAL=0 \
  -DMK61_ENABLE_TINYBASIC=0 \
  "${sanitizer_flags[@]}" \
  "$root/tests/memory_buffers_no_bulk_self_test.cpp" \
  "$root/code/exclusive_buffer.cpp" \
  "$root/code/language_workspace.cpp" \
  "$root/code/shared_memory.cpp" \
  "$root/code/workspace_swap.cpp" \
  "$root/code/zx0.cpp" \
  "$root/code/zx0_encode.cpp" \
  -o "$no_bulk_out"
"$no_bulk_out"

app_out="${TMPDIR:-/tmp}/mk61_app_arena_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror -DMK61_ENABLE_LOADABLE_MODULES=1 \
  "${sanitizer_flags[@]}" "$root/tests/app_arena_self_test.cpp" \
  "$root/code/shared_memory.cpp" -o "$app_out"
"$app_out"

dynamic_out="${TMPDIR:-/tmp}/mk61_dynamic_app_memory_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror -DMK61_ENABLE_LOADABLE_MODULES=1 \
  "${sanitizer_flags[@]}" \
  "$root/tests/dynamic_app_memory_self_test.cpp" \
  "$root/code/shared_memory.cpp" -o "$dynamic_out"
"$dynamic_out"

overlay_out="${TMPDIR:-/tmp}/mk61_overlay_buffer_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror -DMK61_ENABLE_LOADABLE_MODULES=1 \
  -DMK61_OVERLAY_LANGUAGE_VM=1 -DMK61_ENABLE_USB_SCREEN=1 "${sanitizer_flags[@]}" \
  "$root/tests/overlay_buffer_self_test.cpp" \
  "$root/code/shared_memory.cpp" -o "$overlay_out"
"$overlay_out"

msc_out="${TMPDIR:-/tmp}/mk61_msc_session_buffer_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror -DMK61_ENABLE_LOADABLE_MODULES=1 \
  "${sanitizer_flags[@]}" "$root/tests/msc_session_buffer_self_test.cpp" \
  "$root/code/shared_memory.cpp" -o "$msc_out"
"$msc_out"

python3 "$root/tests/app_memory_elf_self_test.py"

qualified_out="${TMPDIR:-/tmp}/mk61_qualified_app_memory_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror -DMK61_ENABLE_LOADABLE_MODULES=1 \
  -DMK61_TEST_RAM_SIZE=21728 "${sanitizer_flags[@]}" \
  "$root/tests/qualified_app_memory_self_test.cpp" \
  "$root/code/shared_memory.cpp" -o "$qualified_out"
"$qualified_out"

# Independently released native resident buffers coexist with ordinary APP,
# MSC transport and staging. No production stack or APP limit is reduced.
lifetime_out="${TMPDIR:-/tmp}/mk61_lifetime_buffer_self_test"
clang++ -std=c++17 -Wall -Wextra -Werror -DMK61_ENABLE_LOADABLE_MODULES=1 \
  -DMK61_SCOPED_RESIDENT_BUFFERS=1 -DMK61_TEST_RAM_SIZE=49152 \
  "${sanitizer_flags[@]}" "$root/tests/lifetime_buffer_self_test.cpp" \
  "$root/code/shared_memory.cpp" -o "$lifetime_out"
"$lifetime_out"

bash "$root/tests/run_storage_workspace_tests.sh"
bash "$root/tests/run_shared_memory_buffer_tests.sh"
