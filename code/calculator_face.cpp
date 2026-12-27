#include "ui_build_config.hpp"
#if MK61_FIXED_CALCULATOR_FACE

#include "calculator_face.hpp"

#include "builtin_font.hpp"
#include "display_symbols.hpp"
#include "fmk_font.hpp"
#include "mk61_plot.hpp"

#include <string.h>

namespace calculator_face {
namespace {

const u8* segment_frame = nullptr;
const u8* plot_frame = nullptr;
Font selected_font = Font::MK61;

class PageCanvas {
 public:
  PageCanvas(u8 page, u8* pixels) : page_(page), pixels_(pixels) {}

  void pixel(i16 x, i16 y) {
    if(x < 0 || x >= (i16) WIDTH || y < 0 || y >= HEIGHT ||
       (u8) (y / PAGE_HEIGHT) != page_) return;
    pixels_[x] |= (u8) (1U << (y & 7));
  }

  void hline(i16 x, i16 y, i16 width) {
    for(i16 px = 0; px < width; ++px) pixel(x + px, y);
  }

 private:
  u8 page_;
  u8* pixels_;
};

enum Segment : u8 {
  SEG_A = 1U << 0,
  SEG_B = 1U << 1,
  SEG_C = 1U << 2,
  SEG_D = 1U << 3,
  SEG_E = 1U << 4,
  SEG_F = 1U << 5,
  SEG_G = 1U << 6,
};

// The supplied 16x35r strike has a 27-pixel advance. Twelve places need a
// 16-pixel advance on the 192-pixel glass, so scale BOTH coordinates by
// 16/27. The source bitmap itself remains unchanged; its proportions and
// intended glyph-to-advance ratio are retained as closely as pixels allow.
// Authors: klmstlk and SuraTech58 (Dmitry). BSD-2-Clause.
static constexpr i16 DIGIT_PITCH = 16;
static constexpr u8 SOURCE_STEP = 27;
static constexpr u8 SOURCE_WIDTH = 16;
static constexpr u8 SOURCE_HEIGHT = 35;
static constexpr u8 DIGIT_WIDTH = 1 +
    ((SOURCE_WIDTH - 1) * DIGIT_PITCH + SOURCE_STEP / 2) / SOURCE_STEP;
static constexpr u8 DIGIT_HEIGHT = 1 +
    ((SOURCE_HEIGHT - 1) * DIGIT_PITCH + SOURCE_STEP / 2) / SOURCE_STEP;
static constexpr u8 DIGIT_INSET = (DIGIT_PITCH - DIGIT_WIDTH) / 2;
static constexpr i16 DIGIT_TOP = 24 + (SOURCE_HEIGHT - DIGIT_HEIGHT) / 2;
static constexpr u8 FIRST_DIGIT_PAGE = DIGIT_TOP / PAGE_HEIGHT;
static constexpr u8 LAST_DIGIT_PAGE = (DIGIT_TOP + DIGIT_HEIGHT - 1) / PAGE_HEIGHT;
static constexpr u8 DIGIT_COUNT = 12;
static constexpr u8 CLASSIC_TOP = 32;
static_assert(DIGIT_COUNT * DIGIT_PITCH == WIDTH, "calculator digits must fill the glass");
static_assert(DIGIT_WIDTH == 10 && DIGIT_HEIGHT == 21,
              "16x35r must keep its 27-pixel advance proportions");
static_assert(DIGIT_TOP + DIGIT_HEIGHT <= HEIGHT, "calculator digits must fit vertically");

u8 segments(u16 token) {
  static constexpr u8 DIGITS[10] = {
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_E | SEG_F,
    SEG_B | SEG_C,
    SEG_A | SEG_B | SEG_D | SEG_E | SEG_G,
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_G,
    SEG_B | SEG_C | SEG_F | SEG_G,
    SEG_A | SEG_C | SEG_D | SEG_F | SEG_G,
    SEG_A | SEG_C | SEG_D | SEG_E | SEG_F | SEG_G,
    SEG_A | SEG_B | SEG_C,
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_E | SEG_F | SEG_G,
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_F | SEG_G,
  };
  static constexpr u8 LETTER_E = SEG_A | SEG_D | SEG_E | SEG_F | SEG_G;
  if(token >= '0' && token <= '9') return DIGITS[token - '0'];
  switch(token) {
    case 'O': return DIGITS[0];
    case '-': return SEG_G;
    // Keep both halves of E's left stem. Using only the upper segment made
    // Г look like a small hook; deriving the letters from E keeps their full
    // height and the exact slant/chamfers of the selected calculator face.
    case 'L': return LETTER_E & (u8) ~(SEG_A | SEG_G);
    case 'C': return LETTER_E & (u8) ~SEG_G;
    case 'E': return LETTER_E;
    case display_symbol::uc1609::CYR_GHE:
      return LETTER_E & (u8) ~(SEG_D | SEG_G);
    default: return 0;
  }
}

// Pixel-exact segment rows from the supplied mk61_font16x35r.h. MSB is the
// leftmost pixel; the eighth plane is the decimal point. Keep segment planes
// rather than eleven precomposed glyphs so E, Г, L, C and minus share them.
static constexpr u16 SEGMENT_ROWS[8][SOURCE_HEIGHT] = {
  { 0x07E0,0x0FE0,0x1FC0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 },
  { 0,0,0x0002,0x0006,0x000E,0x000E,0x001E,0x001E,0x001C,0x003C,0x003C,0x001C,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 },
  { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x0008,0x0018,0x0070,0x0070,0x00F0,0x00F0,0x00F0,0x00E0,0x00E0,0x0060,0x0060,0,0,0,0,0,0,0 },
  { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0xE000,0xFE00,0xFE00,0x7F00,0,0,0,0,0,0 },
  { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x6000,0x7000,0xF000,0xF000,0xE000,0xE000,0,0,0,0,0,0,0,0,0,0,0,0 },
  { 0,0,0,0,0,0x1C00,0x3C00,0x3C00,0x3C00,0x3800,0x7000,0x4000,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 },
  { 0,0,0,0,0,0,0,0,0,0,0,0,0,0x07C0,0x1FE0,0x0FC0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 },
  { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x0003,0x0003,0x0003,0x0007,0x0007,0x0007,0x0007 },
};

#if defined(STM32F401xC) || defined(STM32F401xE) || defined(STM32F411xE) || \
    (!defined(__arm__) && !defined(__thumb__) && defined(MK61_TEST_SCALED_SEGMENTS))
// Each UC1609 column byte covers eight vertical pixels on one display page.
struct SegmentStrip {
  u8 columns[DIGIT_WIDTH];
  u8 first;
  u8 width;
};

constexpr SegmentStrip segmentStrip(u8 page, u8 segment) {
  SegmentStrip strip = {};
  for(unsigned row = 0; row < SOURCE_HEIGHT; ++row) {
    const unsigned y = DIGIT_TOP + (row * DIGIT_PITCH + SOURCE_STEP / 2) / SOURCE_STEP;
    if(y / PAGE_HEIGHT != page) continue;
    for(unsigned col = 0; col < SOURCE_WIDTH; ++col) {
      if(SEGMENT_ROWS[segment][row] & (0x8000U >> col)) {
        const unsigned x = (col * DIGIT_PITCH + SOURCE_STEP / 2) / SOURCE_STEP;
        strip.columns[x] |= 1U << (y % PAGE_HEIGHT);
      }
    }
  }
  unsigned end = DIGIT_WIDTH;
  while(strip.first < end && !strip.columns[strip.first]) ++strip.first;
  while(end > strip.first && !strip.columns[end - 1]) --end;
  strip.width = end - strip.first;
  return strip;
}

constexpr unsigned stripBytes() {
  unsigned bytes = 0;
  for(u8 page = FIRST_DIGIT_PAGE; page <= LAST_DIGIT_PAGE; ++page) {
    for(u8 segment = 0; segment < 8; ++segment) {
      const u8 width = segmentStrip(page, segment).width;
      if(width) bytes += 1 + width;
    }
  }
  return bytes;
}

struct SegmentPage {
  u8 mask;
  u8 offset[8];
};
struct SegmentPages {
  SegmentPage pages[LAST_DIGIT_PAGE - FIRST_DIGIT_PAGE + 1];
  u8 strips[stripBytes()];
};
static_assert(DIGIT_WIDTH <= 15 && stripBytes() <= 256,
              "segment strips must fit nibble widths and byte offsets");

constexpr SegmentPages makeSegmentPages() {
  SegmentPages result = {};
  unsigned offset = 0;
  for(u8 page = FIRST_DIGIT_PAGE; page <= LAST_DIGIT_PAGE; ++page) {
    SegmentPage& index = result.pages[page - FIRST_DIGIT_PAGE];
    for(u8 segment = 0; segment < 8; ++segment) {
      const SegmentStrip strip = segmentStrip(page, segment);
      if(!strip.width) continue;
      index.mask |= 1U << segment;
      index.offset[segment] = offset;
      result.strips[offset++] = (strip.first << 4) | strip.width;
      for(unsigned col = 0; col < strip.width; ++col)
        result.strips[offset++] = strip.columns[strip.first + col];
    }
  }
  return result;
}
static constexpr SegmentPages SEGMENT_PAGES = makeSegmentPages();

void drawSegmentsPage(u8* out, u8 page, i16 x, u8 mask) {
  const SegmentPage& index = SEGMENT_PAGES.pages[page - FIRST_DIGIT_PAGE];
  unsigned active = mask & index.mask;
  out += x + DIGIT_INSET;
  while(active) {
    const unsigned segment = __builtin_ctz(active);
    active &= active - 1;
    const u8* strip = SEGMENT_PAGES.strips + index.offset[segment];
    const u8 header = *strip++;
    u8* dest = out + (header >> 4);
    for(unsigned width = header & 15; width; --width) *dest++ |= *strip++;
  }
}
#else
void drawSegmentsPage(u8* out, u8 page, i16 x, u8 mask) {
  for(u8 row = 0; row < SOURCE_HEIGHT; ++row) {
    const i16 y = DIGIT_TOP +
        (row * DIGIT_PITCH + SOURCE_STEP / 2) / SOURCE_STEP;
    if((u8) (y / PAGE_HEIGHT) != page) continue;
    u16 pixels = (mask & 0x80U) ? SEGMENT_ROWS[7][row] : 0;
    for(u8 segment = 0; segment < 7; ++segment) {
      if(mask & (1U << segment)) pixels |= SEGMENT_ROWS[segment][row];
    }
    const u8 page_bit = (u8) (1U << (y & 7));
    for(u8 col = 0; col < SOURCE_WIDTH; ++col) {
      if(pixels & ((u16) 0x8000U >> col)) {
        const u8 scaled_col = (u8)
            ((col * DIGIT_PITCH + SOURCE_STEP / 2) / SOURCE_STEP);
        out[x + DIGIT_INSET + scaled_col] |= page_bit;
      }
    }
  }
}

#endif

static constexpr u8 ARROW_PAGE4[10] = {
    0x00, 0x38, 0x38, 0x38, 0x38, 0x38, 0x39, 0xBA, 0x54, 0x38
};
void drawArrowPage(u8* out, u8 page, i16 x) {
  x += (DIGIT_PITCH - sizeof(ARROW_PAGE4)) / 2;
  if(page == 4) {
    for(u8 col = 0; col < sizeof(ARROW_PAGE4); ++col) out[x + col] |= ARROW_PAGE4[col];
  } else if(page == 5) {
    out[x + 6] |= 0x01;
  }
}

i16 digitLeft(u8 slot) {
  return (i16) slot * DIGIT_PITCH;
}

void drawGlyph(PageCanvas& canvas, u16 token, i16 x, i16 y, bool enlarged = false) {
  builtin_font::Raster raster = {};
  if(!builtin_font::decode(builtin_font::FaceId::FONT_5X8, token, raster) &&
     !builtin_font::decode(builtin_font::FaceId::FONT_5X8, '?', raster)) return;
  if(enlarged) {
    builtin_font::Raster scaled = {};
    if(!builtin_font::scale2x(raster, scaled)) return;
    raster = scaled;
  }
  for(u8 py = 0; py < raster.height; ++py) {
    for(u8 px = 0; px < raster.width; ++px) {
      if(fmk::bitmapPixel(raster.data, raster.width, px, py)) {
        canvas.pixel(x + px, y + py);
      }
    }
  }
}

void drawDigitPage(u8* out, u8 page, i16 x, u16 token) {
  if(selected_font == Font::CLASSIC_10X16) {
    PageCanvas canvas(page, out);
    drawGlyph(canvas, token, x + DIGIT_INSET, CLASSIC_TOP, true);
  } else if(token == display_symbol::uc1609::RT_ARROW) drawArrowPage(out, page, x);
  else drawSegmentsPage(out, page, x, segments(token));
}

void drawDecimalPage(u8* out, u8 page, i16 x) {
  if(selected_font == Font::CLASSIC_10X16) {
    PageCanvas canvas(page, out);
    canvas.hline(x + 14, CLASSIC_TOP + 14, 2);
    canvas.hline(x + 14, CLASSIC_TOP + 15, 2);
  } else drawSegmentsPage(out, page, x, 0x80);
}

u16 segmentToken(u8 mask) {
  if(mask == 0) return ' ';
  static constexpr u16 tokens[] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '-',
    'L', 'C', 'E', display_symbol::uc1609::CYR_GHE
  };
  for(u16 token : tokens) {
    if(segments(token) == mask) return token;
  }
  return 0;
}

void __attribute__((noinline)) drawIndicatorPage(
    u8* out, u8 page, const text_screen::Grid& grid) {
  if(segment_frame != nullptr) {
    for(u8 slot = 0; slot < DIGIT_COUNT; ++slot) {
      const u8 mask = segment_frame[slot];
      const u16 token = selected_font == Font::CLASSIC_10X16
          ? segmentToken((u8) (mask & 0x7FU)) : 0;
      if(token != 0) {
        drawDigitPage(out, page, digitLeft(slot), token);
        if(mask & 0x80U) drawDecimalPage(out, page, digitLeft(slot));
      } else {
        // Arbitrary segment patterns have no textual equivalent. Preserve
        // them exactly instead of losing information behind a '?' glyph.
        drawSegmentsPage(out, page, digitLeft(slot), mask);
      }
    }
    return;
  }
  u8 slot = 0;
  for(u8 col = 0; col < grid.cols(); ++col) {
    const u16 token = grid.cell(col, 1);
    if(token == '.') {
      if(slot == 0) {
        if(page == 6) { out[0] |= 0x18; out[1] |= 0x18; }
      } else {
        drawDecimalPage(out, page, digitLeft((u8) (slot - 1U)));
      }
    } else {
      if(slot == DIGIT_COUNT) break;
      drawDigitPage(out, page, digitLeft(slot), token);
      ++slot;
    }
  }
}

void drawServiceField(PageCanvas& canvas, const text_screen::Grid& grid,
                      u8 first, u8 count, i16 left, i16 width) {
  u8 begin = first;
  u8 end = (u8) (first + count);
  while(begin < end && grid.cell(begin, 0) == ' ') ++begin;
  while(end > begin && grid.cell((u8) (end - 1U), 0) == ' ') --end;
  const i16 text_width = (i16) (end - begin) * 6 - (end > begin ? 1 : 0);
  i16 pen = left + (width - text_width) / 2;
  for(u8 col = begin; col < end; ++col) {
    drawGlyph(canvas, grid.cell(col, 0), pen, 2);
    pen += 6;
  }
  // Short luminous rails visually separate status from the main VFD without
  // spending another row of the calculator's logical text model.
  canvas.hline(left + 2, 12, width - 4);
  canvas.pixel(left + 1, 11);
  canvas.pixel(left + width - 2, 11);
}

void drawService(PageCanvas& canvas, const text_screen::Grid& grid) {
  drawServiceField(canvas, grid, 0, 5, 1, 61);
  drawServiceField(canvas, grid, 6, 3, 65, 45);
  drawServiceField(canvas, grid, 10, 6, 113, 78);
}

} // namespace

u16 sourceRow(u8 mask,u8 row) {
  if(row>=SOURCE_HEIGHT) return 0;
  u16 bits=0;for(u8 i=0;i<8;++i) if(mask&(1U<<i)) bits|=SEGMENT_ROWS[i][row];return bits;
}
u8 sourceSegments(u16 token) { return segments(token); }
u16 sourceToken(u8 mask) { return segmentToken(mask); }
u16 sourceArrowColumn(u8 column) {
  return column<sizeof(ARROW_PAGE4)?(u16)(ARROW_PAGE4[column]|(column==6?0x100:0)):0;
}

Font font(void) { return selected_font; }

void setFont(Font value) {
  selected_font = value == Font::CLASSIC_10X16 ? value : Font::MK61;
}

void setSegmentFrame(const u8* masks) {
  segment_frame = masks;
}

void setPlotFrame(const u8* pixels) { plot_frame = pixels; }

void renderPage(const text_screen::Grid& grid, u8 page, u8 out[WIDTH]) {
  if(out == NULL || page >= PAGE_COUNT) return;
  memset(out, 0, WIDTH);
  PageCanvas canvas(page, out);
  if(page < 2) drawService(canvas, grid);
  if(plot_frame) {
    static_assert(mk61_plot::CLASSIC.width == WIDTH && PLOT_TOP % 8 == 4 &&
                  mk61_plot::CLASSIC.height == 32, "indicator page alignment");
    const int row = page - PLOT_TOP / 8;
    if(row >= 0 && row <= 4) {
      for(unsigned x = 0; x < WIDTH; ++x) {
        if(row) out[x] = plot_frame[(row - 1) * WIDTH + x] >> 4;
        if(row < 4) out[x] |= plot_frame[row * WIDTH + x] << 4;
      }
    }
  } else if(page >= FIRST_DIGIT_PAGE && page <= LAST_DIGIT_PAGE) {
    drawIndicatorPage(out, page, grid);
  }
}

void renderFrame(const text_screen::Grid& grid, u8 out[FRAME_BYTES]) {
  if(out == NULL) return;
  for(u8 page = 0; page < PAGE_COUNT; ++page) {
    renderPage(grid, page, out + (usize) page * WIDTH);
  }
}

} // namespace calculator_face
#endif
