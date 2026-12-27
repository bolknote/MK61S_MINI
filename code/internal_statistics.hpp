#ifndef MK61_INTERNAL_STATISTICS_HPP
#define MK61_INTERNAL_STATISTICS_HPP

#include "rust_types.h"

// These event totals are read by host tests and diagnostic builds only.
// The terminal profiler, high-water marks and live resource state are
// independent. Use a build-wide flag so inline CRC code has one definition.
#ifndef MK61_ENABLE_INTERNAL_STATISTICS
  #if defined(ARDUINO_ARCH_STM32) && defined(MK61_REQUIRE_RESIDENT_CRC) && \
      MK61_REQUIRE_RESIDENT_CRC && (defined(STM32F411xE) || \
      (defined(MK61_F401_PRODUCT_BUILD) && MK61_F401_PRODUCT_BUILD))
    #define MK61_ENABLE_INTERNAL_STATISTICS 0
  #else
    #define MK61_ENABLE_INTERNAL_STATISTICS 1
  #endif
#endif
#if MK61_ENABLE_INTERNAL_STATISTICS != 0 && MK61_ENABLE_INTERNAL_STATISTICS != 1
  #error "MK61_ENABLE_INTERNAL_STATISTICS must be 0 or 1"
#endif

namespace internal_statistics {

#if MK61_ENABLE_INTERNAL_STATISTICS
inline void increment(u32& counter) {
  if(counter != UINT32_MAX) counter++;
}

inline void add(u32& counter, usize value) {
  counter = value > UINT32_MAX - counter ? UINT32_MAX : counter + value;
}
#else
// Allow disabled builds to supply constant zeroes instead of RAM fields.
inline void increment(const u32&) {}
inline void add(const u32&, usize) {}
#endif

} // namespace internal_statistics
#endif
