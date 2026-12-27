#ifndef MK61_PLOT_HPP
#define MK61_PLOT_HPP

#include "rust_types.h"

// Only the twelve-place indicator is a drawing surface. A logical coordinate
// is a real number. Physical pixels are addressed only by the rasterizer.
namespace mk61_plot {
struct Size {
  u16 width;
  u8 height;
  constexpr usize bytes() const { return (usize)width * ((height + 7) / 8); }
  constexpr bool operator==(Size other) const {
    return width == other.width && height == other.height;
  }
};
constexpr Size LOGICAL = {192, 32};
constexpr Size CLASSIC = {192, 32};
constexpr Size PICO = {312, 35};
constexpr Size OLED = {80, 8};
constexpr Size CGRAM = {40, 8};

struct Frame {
  const u8* pixels;
  Size size;

  bool pixel(unsigned x, unsigned y) const {
    return (pixels[(y / 8) * size.width + x] & (1U << (y % 8))) != 0;
  }

  // Eight 5x8 characters, one private glyph per cell, MSB on the left.
  void glyph(unsigned slot, u8 rows[8]) const {
    for(unsigned y = 0; y < 8; ++y) {
      unsigned bits = 0;
      for(unsigned x = 0; x < 5; ++x)
        bits = bits * 2 + pixel(slot * 5 + x, y);
      rows[y] = (u8)bits;
    }
  }
};
} // namespace mk61_plot

#endif
