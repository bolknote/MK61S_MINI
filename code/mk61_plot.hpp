#ifndef MK61_PLOT_HPP
#define MK61_PLOT_HPP

#include "rust_types.h"

// Only the calculator indicator is a drawing surface. A logical coordinate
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
// Both 1602 backends use the whole lower row. The character backend
// quantizes the published raster only, never the calculator's coordinates.
constexpr Size LCD1602 = {80, 8};

struct Frame {
  const u8* pixels;
  Size size;

  bool pixel(unsigned x, unsigned y) const {
    return (pixels[(y / 8) * size.width + x] & (1U << (y % 8))) != 0;
  }
};
} // namespace mk61_plot

#endif
