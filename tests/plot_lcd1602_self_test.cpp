#include "plot_lcd1602.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace plot_lcd1602;

static_assert(mk61_plot::LCD1602 == mk61_plot::Size{80, 8});
#if defined(MK61_LCD1602_A02)
constexpr u8 underline = 0x80;
#else
constexpr u8 underline = 0x40;
#endif

// Reconstruct a displayed column from controller-format rows, with bit 4
// at the left. Never read a character code as a C-string terminator.
static u8 displayed(const Plan& p, unsigned x) {
  const u8 c = p.characters[x / 5];
  if(c >= 8) {
    for(const auto& g : ROM)
      if(g.code == c) return g.columns[x % 5];
    assert(false);
  }
  assert(c < p.custom_count);
  u8 bits = 0;
  for(unsigned y = 0; y < 8; ++y)
    if(p.glyphs[c][y] & (16U >> (x % 5))) bits |= 1U << y;
  return bits;
}

static void check_exact(const u8* pixels, const Plan& p) {
  for(unsigned x = 0; x < 80; ++x) assert(displayed(p, x) == pixels[x]);
}

static void test_points_and_repeats() {
  u8 pixels[80] = {};
  const Plan empty = plan(pixels);
  assert(empty.custom_count == 0);
  for(u8 c : empty.characters) assert(c == ' ');
  for(unsigned x = 0; x < 80; ++x) {
    for(unsigned y = 0; y < 8; ++y) {
      pixels[x] = 1U << y;
      const Plan p = plan(pixels);
      assert(p.custom_count == 1 && p.characters[x / 5] == 0);
      check_exact(pixels, p);
    }
    pixels[x] = 0;
  }
  for(unsigned cell = 0; cell < 16; ++cell) pixels[5 * cell] = 1U << (cell % 8);
  const Plan repeated = plan(pixels);
  assert(repeated.custom_count == 8);
  for(unsigned i = 0; i < 8; ++i)
    assert(repeated.characters[i] == repeated.characters[i + 8]);
  check_exact(pixels, repeated);
}

static void test_rom() {
  const u8 bar[] = {0,0,127,0,0}, slash[] = {4,8,16,32,64};
  const u8 block[] = {255,255,255,255,255}, ws_dot[] = {0,0,96,0,0};
#if defined(MK61_LCD1602_A02)
  assert(native_character(slash) == 0x5C && !native_character(block));
  assert(!native_character(bar) && !native_character(ws_dot));
#elif defined(MK61_LCD1602_A00)
  assert(!native_character(slash) && native_character(block) == 0xFF);
  assert(native_character(bar) == '|' && !native_character(ws_dot));
#else
  assert(!native_character(slash) && native_character(block) == 0xFF);
  assert(!native_character(bar) && native_character(ws_dot) == 0xD0);
#endif
  for(const auto& g : ROM) {
    assert(g.code >= 0x10 && native_character(g.columns) == g.code);
    u8 pixels[80];
    for(unsigned x = 0; x < 80; ++x) pixels[x] = g.columns[x % 5];
    const Plan p = plan(pixels);
    assert(!p.custom_count);
    for(u8 c : p.characters) assert(c == g.code);
  }
  // Both baselines in one frame. Only the matching one can use '_'.
  u8 pixels[80] = {};
  memset(pixels, 0x40, 5);
  memset(pixels + 5, 0x80, 5);
  memset(pixels + 10, underline >> 3, 5);
  const Plan p = plan(pixels);
  assert(p.custom_count == 1 && p.characters[2] == '-');
  assert(p.characters[underline == 0x40 ? 0 : 1] == '_');
  check_exact(pixels, p);
}

struct Panel {
  Plan output = {};
  unsigned written = 0;
  bool cursor_off = false, positioned = false;
  void cursorOff() { cursor_off = true; }
  void createPlotChar(u8 slot, const u8 rows[8]) {
    assert(cursor_off && !positioned && slot < 8 && slot == output.custom_count);
    ++output.custom_count;
    memcpy(output.glyphs[slot], rows, 8);
  }
  void setCursor(unsigned x, unsigned y) {
    assert(cursor_off && !positioned && x == 0 && y == 1);
    positioned = true;
  }
  void write(u8 code) {
    assert(positioned && written < 16);
    output.characters[written++] = code;
  }
};

static void test_parabola() {
  // Parabola.m61, x = -2 ... 2, y = 0 ... 4. Row zero is at the top.
  u8 pixels[80];
  for(unsigned x = 0; x < 80; ++x) {
    const unsigned row = (28 * x * (79 - x) + 3120) / (79 * 79);
    pixels[x] = 1U << row;
  }
  Panel lcd;
  draw(lcd, {nullptr, mk61_plot::LCD1602});
  draw(lcd, {pixels, mk61_plot::CLASSIC});
  assert(!lcd.cursor_off);
  draw(lcd, {pixels, mk61_plot::LCD1602});
  const Plan& p = lcd.output;
  assert(lcd.written == 16 && p.custom_count == 8);
  unsigned moved = 0;
  for(unsigned x = 0; x < 80; ++x) {
    const u8 bits = displayed(p, x);
    assert(bits && !(bits & (bits - 1)));
    assert(bits == displayed(p, 79 - x));
    if(x < 40 && x) assert(bits >= displayed(p, x - 1));
    if(p.characters[x / 5] == '_') assert(bits == underline);
    if(bits != pixels[x]) {
      assert(bits * 2 == pixels[x] || pixels[x] * 2 == bits);
      ++moved;
    }
  }
  assert(moved == 8 && displayed(p, 0) == 1 && displayed(p, 39) == 128);
  for(unsigned i = 0; i < 16; ++i) {
    const unsigned half = i < 8 ? i : 15 - i;
    const bool native = underline == 0x40 ? half == 4 || half == 5 : half >= 6;
    assert((p.characters[i] == '_') == native);
  }
}

static void test_overflow() {
  // The ninth tile differs from '+' by one pixel. Use a ROM sign even
  // though the frame contains no exact occurrence of that sign.
  u8 pixels[80] = {};
  for(unsigned i = 0; i < 8; ++i) pixels[5 * i] = 1U << i;
  memset(pixels + 40, underline >> 3, 5);
  pixels[42] = (underline == 128 ? 124 : 62) & ~unsigned(underline >> 1);
  const Plan near = plan(pixels);
  assert(near.custom_count == 8 && near.characters[8] == '+');
  for(unsigned x = 0; x < 40; ++x) assert(displayed(near, x) == pixels[x]);

  // Dense and sparse frames with varying numbers of distinct tiles.
  unsigned state = 17;
  for(unsigned trial = 0; trial < 512; ++trial) {
    unsigned count = 1 + trial % 16;
    for(unsigned x = 0; x < 80; ++x) {
      state = state * 1664525U + 1013904223U;
      u8 column = state >> 24;
      if(trial & 16) column &= 1U << (state % 8);
      pixels[x] = x < count * 5 ? column : pixels[x % (count * 5)];
    }
    u8 original[80];
    memcpy(original, pixels, 80);
    const Plan p = plan(pixels), again = plan(pixels);
    assert(!memcmp(pixels, original, 80));
    assert(!memcmp(p.characters, again.characters, 16));
    assert(!memcmp(p.glyphs, again.glyphs, sizeof(p.glyphs)));
    assert(p.custom_count <= 8 && p.custom_count == again.custom_count);
    if(count <= 8) check_exact(pixels, p);
    unsigned used = 0;
    for(unsigned i = 0; i < 16; ++i) {
      const u8 c = p.characters[i];
      if(c < 8) used |= 1U << c;
      bool before = false, after = false;
      for(unsigned x = 5 * i; x < 5 * i + 5; ++x) {
        before |= pixels[x] != 0;
        after |= displayed(p, x) != 0;
      }
      assert(before == after);
      if(i >= count) assert(c == p.characters[i % count]);
    }
    assert(used == (1U << p.custom_count) - 1);
    for(const auto& glyph : p.glyphs)
      for(u8 row : glyph) assert(row < 32);
  }
}

int main() {
  test_points_and_repeats();
  test_rom();
  test_parabola();
  test_overflow();
  puts("plot_lcd1602_self_test: ok");
}
