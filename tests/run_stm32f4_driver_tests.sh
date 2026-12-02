#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/mk61_stm32_driver_self_test"
flags=()
if [[ "${MK61_TEST_SANITIZERS:-0}" == 1 ]]; then flags=(-fsanitize=address,undefined -fno-omit-frame-pointer); fi
check() {
  local chip=$1 buzzer_pin=$2 profiler=$3
  "${CXX:-c++}" "${flags[@]}" -std=c++17 -Wall -Wextra -Werror -DCONFIG \
    -DARDUINO_ARCH_STM32 -D__ARM_ARCH_7EM__ -D"$chip" -DPIN_BUZZER="$buzzer_pin" \
    -DMK61_ENABLE_DWT_PROFILER="$profiler" -DMK61_ENABLE_SPI1_ARBITER=1 -DMK61_ENABLE_SPI1_DMA=1 \
    -I"$root/tests/stm32f4_driver_shim" -I"$root/code" \
    "$root/tests/stm32f4_drivers_self_test.cpp" "$root/code/stm32f4_adc.cpp" "$root/code/stm32f4_rtc.cpp" \
    "$root/code/spi1_transport.cpp" "$root/code/spi1_dma.cpp" "$root/code/idle_sleep.cpp" -o "$out"
  "$out"
}
for buzzer_pin in PA0 PB9 PB10; do
  check STM32F411xE "$buzzer_pin" 1
done
check STM32F401xC PA0 0
