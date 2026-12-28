#include "core_bank_pages.hpp"
#include <cassert>
#include <cstring>
#include <cstdio>
struct Backend {
  u8 memory[32 * 113] = {};
  bool fail_read = false, fail_write = false, available = true;
  bool reserve(usize size) { return available && size == sizeof(memory); }
  bool read(usize at, void* out, usize count) {
    assert(at + count <= sizeof(memory));
    if(fail_read) { std::memset(out, 0xEE, count / 2); return false; }
    std::memcpy(out, memory + at, count); return true;
  }
  bool write(usize at, const void* in, usize count) {
    assert(at + count <= sizeof(memory));
    if(fail_write) return false;
    std::memcpy(memory + at, in, count); return true;
  }
};
int main() {
  core_61::BankPages<Backend,32,113> pages;
  pages.backend.available = false; assert(!pages[0]);
  pages.backend.available = true; assert(!pages[32]);
  for(unsigned bank = 0; bank < 32; ++bank) {
    u8* page = pages[bank]; assert(page);
    for(unsigned i = 0; i < 113; ++i) page[i] = u8(bank * 37 + i);
  }
  for(unsigned bank = 0; bank < 32; ++bank) {
    const u8* page = pages[bank]; assert(page);
    for(unsigned i = 0; i < 113; ++i) assert(page[i] == u8(bank * 37 + i));
  }
  u8* outgoing = pages[0]; u8* incoming = pages[1];
  assert(outgoing != incoming);
  outgoing[112] = 71; incoming[112] = 93;
  assert(pages[0] == outgoing && pages[1] == incoming);
  pages.backend.fail_write = true; assert(!pages[2]);
  assert(outgoing[112] == 71 && incoming[112] == 93);
  pages.backend.fail_write = false;
  pages.backend.fail_read = true; assert(!pages[2]);
  pages.backend.fail_read = false; assert(pages[2]);
  assert(pages[0][112] == 71 && pages[1][112] == 93);
  puts("Bank pages: 32 full banks, two stable pointers, eviction, unavailable backend, torn read/write retry PASS");
}
