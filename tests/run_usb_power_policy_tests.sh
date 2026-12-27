#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/mk61_usb_power_policy_self_test"
sanitizer_flags=()
if [[ "${MK61_TEST_SANITIZERS:-0}" == "1" ]]; then
  sanitizer_flags=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -pedantic \
  "${sanitizer_flags[@]}" \
  -I"$root/code" \
  "$root/tests/usb_power_policy_self_test.cpp" \
  -o "$out"
"$out"

wrappers=(
  USBD_LL_SetupStage
  USBD_LL_Reset
  USBD_LL_Suspend
  USBD_LL_Resume
  USBD_LL_DevConnected
  USBD_LL_DevDisconnected
)
builders=(
  "$root/tools/arduino/hardware/mk61/stm32/platform.txt"
  "$root/tests/run_f411_o3_compile_check.sh"
)
boards="$root/tools/arduino/hardware/mk61/stm32/boards.txt"
grep -Fxq 'mk61_f411.build.usb_power_hooks={compiler.usb_power_hooks}' "$boards"
grep -Fxq 'mk61_f401_app.build.usb_power_hooks=' "$boards"
grep -Fq -- '-DMK61_ENABLE_USB_POWER_OBSERVER=0' "$boards"
grep -Fq -- '-DMK61_ENABLE_USB_POWER_OBSERVER=0' "$root/tests/run_f401_uc1609_compile_check.sh"
grep -Fq -- '--wrap=USBD_CDC_ClearBuffer {build.usb_power_hooks}' "${builders[0]}"
if grep -Fq -- '--wrap=USBD_LL_' "$root/tests/run_f401_uc1609_compile_check.sh"; then
  echo 'Unexpected power observer on the F401 product' >&2
  exit 1
fi
for wrapper in "${wrappers[@]}"; do
  for builder in "${builders[@]}"; do
    grep -Fq -- "--wrap=$wrapper" "$builder"
  done
  grep -Fq -- "LINKER:--wrap=$wrapper" \
    "$root/tools/firmware/stm32/CMakeLists.txt"
done
