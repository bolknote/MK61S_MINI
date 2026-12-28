#ifndef MK61_PLOT_LCD1602_HPP
#define MK61_PLOT_LCD1602_HPP

#include "mk61_plot.hpp"
#include <string.h>

namespace plot_lcd1602 {

constexpr u8 CELLS = 16, SLOTS = 8, WIDTH = 5;
static_assert(mk61_plot::LCD1602 == mk61_plot::Size{CELLS * WIDTH, 8},
              "one byte per column of the lower row");

// Plotting primitives in screen order (bit 0 at the top). HD44780U
// table 4, pp. 17-18 and WS0010-TX FT=10, p. 10.
struct RomGlyph {
  u8 code;
  u8 columns[WIDTH];
};

// Only these shared ASCII shapes are shifted down one row on A02.
// In particular 0x5F cannot stand for row 7 on A00 or WS0010.
constexpr RomGlyph shared(RomGlyph g) {
#if defined(MK61_LCD1602_A02)
  for(u8& column : g.columns) column <<= 1;
#endif
  return g;
}

constexpr RomGlyph ROM[] = {
  {' ', {}},
  shared({'-', {8,8,8,8,8}}),     shared({'_', {64,64,64,64,64}}),
  shared({'=', {20,20,20,20,20}}), shared({'+', {8,8,62,8,8}}),
  shared({'.', {0,96,96,0,0}}),   shared({':', {0,54,54,0,0}}),
  shared({'/', {32,16,8,4,2}}),   shared({'^', {4,2,1,2,4}}),
  shared({'<', {8,20,34,65,0}}),  shared({'>', {0,65,34,20,8}}),
  shared({'*', {20,8,62,8,20}}),
#if defined(MK61_LCD1602_A02)
  {'|', {0,0,254,0,0}}, {0x5C, {4,8,16,32,64}}, {'~', {32,16,16,32,16}},
  {0xB7, {0,48,48,0,0}},
#else
  {0xFF, {255,255,255,255,255}},
#if defined(MK61_OLED1602_WS0010)
  {0xD0, {0,0,96,0,0}}, {0xD1, {0,0,120,0,0}}, {0xDF, {0,0,12,12,0}},
  {0xE7, {0,0,2,1,0}}, {0xE9, {2,1,2,2,1}}, {0xEF, {28,34,34,34,28}},
#else
  {'|', {0,0,127,0,0}}, {0xA4, {16,32,64,0,0}}, {0xA5, {0,24,24,0,0}},
  {0xDB, {126,66,66,66,126}},
#endif
#endif
};

inline u8 native_character(const u8* columns) {
  for(const auto& g : ROM)
    if(!memcmp(columns, g.columns, WIDTH)) return g.code;
  return 0;
}

struct Plan {
  u8 characters[CELLS];
  u8 glyphs[SLOTS][8];
  u8 custom_count;
};

namespace detail {
struct Tile {
  u8 columns[WIDTH];
  u8 uses;
  u8 native;
};

// A single-valued, nearly level stretch can share a horizontal character
// without dropping a sample. Require a majority on the line and allow only
// one-row shifts. A gap or a second branch must not become a solid line.
inline int level_cost(const Tile& tile, u8 line) {
  int moved = 0;
  for(u8 column : tile.columns) {
    if(column == line) continue;
    if(!column || (column * 2 != line && line * 2 != column)) return -1;
    ++moved;
  }
  return moved <= 2 ? moved * tile.uses : -1;
}

// The standalone STM32 runtime does not link libgcc's __popcountsi2.
inline unsigned bit_count(u8 bits) {
  static constexpr u8 counts[] = {0,1,1,2,1,2,2,3,1,2,2,3,2,3,3,4};
  return counts[bits & 15] + counts[bits >> 4];
}

// Bitmap fallback for arbitrary point clouds, verticals and multiple traces.
// Prefer moving pixels within a column over creating or filling a gap.
inline unsigned distance(const u8* a, const u8* b) {
  unsigned cost = 0;
  for(unsigned x = 0; x < WIDTH; ++x) {
    const unsigned p = a[x], q = b[x];
    if(p == q) continue;
    const unsigned isolated = (p & ~(q | (q << 1) | (q >> 1))) |
                              (q & ~(p | (p << 1) | (p >> 1)));
    cost += bit_count(p ^ q) + bit_count(isolated);
    if(!p || !q) cost += 4;
  }
  return cost;
}

// Each pass saves one slot. The frontier contains at most sixteen distinct
// tiles, so even a frame with no repeats takes at most eight passes.
inline void reduce(Tile* tiles, u8 count, u8 indices[CELLS]) {
  unsigned best = ~0U;
  u8 from = 0, to = 0, level = 0;
  const RomGlyph* substitute = nullptr;
  for(u8 line = 128; line; line >>= 1) {
    u8 flat[WIDTH];
    memset(flat, line, WIDTH);
    const bool native = native_character(flat) != 0;
    // A built-in line replaces one custom glyph. Otherwise two glyphs
    // must share the new line to free a slot (one may already be flat).
    constexpr int missing = 2 * CELLS + 1;
    int first = missing, second = missing;
    u8 a = 0, b = 0;
    for(u8 i = 0; i < count; ++i) {
      if(!tiles[i].uses || tiles[i].native) continue;
      const int cost = level_cost(tiles[i], line);
      if(cost < 0) continue;
      if(cost < first) {
        second = first; b = a;
        first = cost; a = i;
      } else if(cost < second) {
        second = cost; b = i;
      }
    }
    if(first == missing || (!native && second == missing)) continue;
    const unsigned cost = first + (native ? 0 : second);
    if(cost < best) {
      best = cost; level = line;
      from = native ? a : b; to = a;
    }
  }
  for(u8 i = 0; i < count; ++i) {
    if(!tiles[i].uses || tiles[i].native) continue;
    for(u8 j = 0; j < count; ++j) {
      if(i == j || !tiles[j].uses || tiles[j].native == ' ') continue;
      const unsigned cost = tiles[i].uses * distance(tiles[i].columns, tiles[j].columns);
      if(cost < best) {
        best = cost; from = i; to = j; level = 0;
        substitute = nullptr;
      }
    }
    // A close ROM shape need not already occur elsewhere in the frame.
    // Limit the cost to that of two single-row moves. A gap costs more.
    for(const auto& g : ROM) {
      const unsigned d = distance(tiles[i].columns, g.columns);
      if(d <= 4 && tiles[i].uses * d < best) {
        best = tiles[i].uses * d;
        from = to = i;
        substitute = &g;
      }
    }
  }
  if(substitute) {
    memcpy(tiles[to].columns, substitute->columns, WIDTH);
    tiles[to].native = substitute->code;
  } else if(level) {
    memset(tiles[to].columns, level, WIDTH);
    tiles[to].native = native_character(tiles[to].columns);
  }
  if(from != to) {
    for(u8 i = 0; i < CELLS; ++i)
      if(indices[i] == from) indices[i] = to;
    tiles[to].uses += tiles[from].uses;
    tiles[from].uses = 0;
  }
}
} // namespace detail

inline Plan plan(const u8 pixels[CELLS * WIDTH]) {
  Plan result = {};
  detail::Tile tiles[CELLS] = {};
  u8 count = 0, custom = 0;
  // Keep the published bitmap intact. First build a lossless dictionary
  // and count references, including repeated uses of the same CGRAM slot.
  for(u8 cell = 0; cell < CELLS; ++cell) {
    const u8* columns = pixels + cell * WIDTH;
    u8 i = 0;
    while(i < count && memcmp(tiles[i].columns, columns, WIDTH)) ++i;
    if(i == count) {
      ++count;
      memcpy(tiles[i].columns, columns, WIDTH);
      tiles[i].native = native_character(columns);
      if(!tiles[i].native) ++custom;
    }
    ++tiles[i].uses;
    result.characters[cell] = i;
  }
  while(custom > SLOTS) {
    detail::reduce(tiles, count, result.characters);
    --custom;
  }

  u8 codes[CELLS] = {};
  for(u8 i = 0; i < count; ++i) {
    if(!tiles[i].uses) continue;
    if(tiles[i].native) {
      codes[i] = tiles[i].native;
      continue;
    }
    const u8 slot = result.custom_count++;
    codes[i] = slot;
    for(u8 y = 0; y < 8; ++y)
      for(u8 x = 0; x < WIDTH; ++x)
        if(tiles[i].columns[x] & (1U << y))
          result.glyphs[slot][y] |= 16U >> x;
  }
  for(u8& c : result.characters) c = codes[c];
  return result;
}

template<class Display>
inline void draw(Display& lcd, mk61_plot::Frame frame) {
  if(!frame.pixels || !(frame.size == mk61_plot::LCD1602)) return;
  const Plan output = plan(frame.pixels);
  lcd.cursorOff();
  for(u8 slot = 0; slot < output.custom_count; ++slot)
    lcd.createPlotChar(slot, output.glyphs[slot]);
  lcd.setCursor(0, 1);
  for(u8 code : output.characters) lcd.write(code);
}
} // namespace plot_lcd1602

#endif
