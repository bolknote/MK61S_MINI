#ifndef MK61_CORE_BANK_PAGES_HPP
#define MK61_CORE_BANK_PAGES_HPP
#include "rust_types.h"

// Two stable SRAM pages let the core hold outgoing and incoming bank pointers
// simultaneously. Other banks live in a non-evictable external allocation.
// A failed transfer never publishes a partially filled cache page.
namespace core_61 {
template<class Backend, usize Count, usize PageSize>
class BankPages {
 public:
  u8* operator[](usize page) {
    if(page >= Count || !backend.reserve(Count * PageSize)) return nullptr;
    for(u8 slot = 0; slot < 2; ++slot) {
      if(tags[slot] == page) { last = slot; return bytes[slot]; }
    }
    const u8 slot = last ^ 1U;
    if(tags[slot] != Count && !backend.write(tags[slot] * PageSize, bytes[slot], PageSize))
      return nullptr;
    tags[slot] = Count;
    if(!backend.read(page * PageSize, bytes[slot], PageSize)) return nullptr;
    tags[slot] = page;
    last = slot;
    return bytes[slot];
  }
  Backend backend;
 private:
  u8 bytes[2][PageSize] = {};
  usize tags[2] = {Count, Count};
  u8 last = 0;
};
}
#endif
