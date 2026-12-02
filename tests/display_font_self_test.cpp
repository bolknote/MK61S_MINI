#include "builtin_font.hpp"
#include "display_symbols.hpp"
#include "ERM19264_graphics_font.h"
#include "fmk_font.hpp"
#include "mk8_codec.hpp"
#include "page_damage.hpp"
#include "rtc_idle_clock_core.hpp"
#include "text_screen.hpp"
#include "uc1609_safety.hpp"

#include <assert.h>
#include <fstream>
#include <iterator>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

class BitWriter {
  public:
    explicit BitWriter(std::vector<u8>& bytes) : bytes(bytes), bit_position((u32) bytes.size() * 8) {}

    void write(u16 value, u8 count) {
      for(i16 bit = (i16) count - 1; bit >= 0; bit--) {
        const usize byte = bit_position / 8;
        if(byte >= bytes.size()) bytes.push_back(0);
        if((value & ((u16) 1 << bit)) != 0) bytes[byte] |= (u8) (0x80 >> (bit_position & 7));
        bit_position++;
      }
    }

  private:
    std::vector<u8>& bytes;
    u32 bit_position;
};

static void put_le16(std::vector<u8>& bytes, usize offset, u16 value) {
  bytes[offset] = (u8) value;
  bytes[offset + 1] = (u8) (value >> 8);
}

static void finish_font(std::vector<u8>& bytes) {
  put_le16(bytes, 12, (u16) bytes.size());
  put_le16(bytes, 14, fmk::checksum(bytes.data(), bytes.size()));
}

static std::vector<u8> mono_fixture(void) {
  std::vector<u8> bytes(fmk::HEADER_SIZE + fmk::RANGE_SIZE, 0);
  memcpy(bytes.data(), "FMK2", 4);
  bytes[4] = fmk::FLAG_MONOSPACED;
  bytes[5] = 3;
  bytes[6] = 5;
  bytes[7] = (u8) ((4 - 1) << 4) | 1;
  put_le16(bytes, 8, 2);
  bytes[10] = 1;
  bytes[fmk::HEADER_SIZE] = 'A';
  bytes[fmk::HEADER_SIZE + 1] = 1;

  BitWriter bits(bytes);
  // A: исходные данные 010 101 111 101 101.
  bits.write(0, 1);
  bits.write(0b010101111101101, 15);
  // B: сжато в одну серию из 15 пикселей.
  bits.write(1, 1);
  bits.write(1, 1);
  bits.write(13, 5);
  bits.write(1, 1);
  finish_font(bytes);
  return bytes;
}

static std::vector<u8> proportional_fixture(void) {
  std::vector<u8> bytes(fmk::HEADER_SIZE + fmk::RANGE_SIZE, 0);
  memcpy(bytes.data(), "FMK2", 4);
  bytes[5] = 4;
  bytes[6] = 3;
  bytes[7] = (u8) ((4 - 1) << 4);
  put_le16(bytes, 8, 1);
  bytes[10] = 1;
  bytes[fmk::HEADER_SIZE] = 'X';
  bytes[fmk::HEADER_SIZE + 1] = 0;

  BitWriter bits(bytes);
  bits.write(1, 4); // ширина 2
  bits.write(2, 4); // шаг 3
  bits.write(0, 1);
  bits.write(0b100111, 6);
  finish_font(bytes);
  return bytes;
}

static void test_mono_raw_and_rle(void) {
  const std::vector<u8> bytes = mono_fixture();
  assert(fmk::plausibleHeader(bytes.data(), bytes.size()));
  std::vector<u8> old_version = bytes;
  old_version[3] = '1';
  assert(!fmk::plausibleHeader(old_version.data(), old_version.size()));
  fmk::Face face;
  assert(face.open(bytes.data(), bytes.size()));
  assert(face.data() == bytes.data());
  assert(face.size() == bytes.size());
  assert(face.metrics().monospaced);
  assert(face.metrics().glyph_count == 2);
  assert(face.metrics().line_gap == 1);

  fmk::Glyph glyph;
  assert(face.glyph('A', glyph));
  assert(glyph.width == 3 && glyph.height == 5 && glyph.advance == 4);
  u8 bitmap[fmk::MAX_BITMAP_SIZE];
  assert(face.decode(glyph, bitmap, sizeof(bitmap)));
  assert(bitmap[0] == 0x40);
  assert(bitmap[1] == 0xA0);
  assert(bitmap[2] == 0xE0);
  assert(bitmap[3] == 0xA0);
  assert(bitmap[4] == 0xA0);

  assert(face.glyph('B', glyph));
  assert(face.decode(glyph, bitmap, sizeof(bitmap)));
  for(u8 row = 0; row < 5; row++) assert(bitmap[row] == 0xE0);
  assert(!face.glyph('C', glyph));
}

static void test_reset_revokes_backing_storage(void) {
  const std::vector<u8> bytes = mono_fixture();
  fmk::Face face;
  assert(face.open(bytes.data(), bytes.size()));

  face.reset();
  assert(!face.valid());
  assert(face.data() == nullptr);
  assert(face.size() == 0);
}

static void test_proportional_metadata_is_read(void) {
  const std::vector<u8> bytes = proportional_fixture();
  fmk::Face face;
  assert(face.open(bytes.data(), bytes.size()));
  assert(!face.metrics().monospaced);

  fmk::Glyph glyph;
  assert(face.glyph('X', glyph));
  assert(glyph.width == 2);
  assert(glyph.advance == 3);
  u8 bitmap[fmk::MAX_BITMAP_SIZE];
  assert(face.decode(glyph, bitmap, sizeof(bitmap)));
  assert(bitmap[0] == 0x80);
  assert(bitmap[1] == 0x40);
  assert(bitmap[2] == 0xC0);
}

static void test_crc_and_padding_are_validated(void) {
  std::vector<u8> bytes = mono_fixture();
  fmk::Face face;
  bytes.back() ^= 1;
  assert(!face.open(bytes.data(), bytes.size()));

  bytes = mono_fixture();
  bytes[4] |= 0x80;
  put_le16(bytes, 14, fmk::checksum(bytes.data(), bytes.size()));
  assert(!face.open(bytes.data(), bytes.size()));

  bytes = mono_fixture();
  bytes[11] = 1;
  put_le16(bytes, 14, fmk::checksum(bytes.data(), bytes.size()));
  assert(!face.open(bytes.data(), bytes.size()));
}

static void test_lcd_scaling(void) {
  const std::vector<u8> bytes = mono_fixture();
  fmk::Face face;
  assert(face.open(bytes.data(), bytes.size()));
  fmk::Glyph glyph;
  assert(face.glyph('B', glyph));
  u8 rows[8];
  assert(fmk::scaleToLcd5x8(face, glyph, rows));
  for(u8 row = 0; row < 8; row++) assert(rows[row] == 0x1F);

  fmk::Glyph preview[8];
  assert(fmk::selectPreviewGlyphs(face, preview) == 8);
  assert(preview[0].byte == 'A');
  assert(preview[1].byte == 'B');
  for(u8 i = 2; i < 8; i++) assert(preview[i].index == preview[i % 2].index);
}

static void test_uc1609_display_symbol_tokens(void) {
  assert(display_symbol::uc1609::GE != 0);
  assert(display_symbol::uc1609::CYC_ARROW >= 0x80);
  assert(display_symbol::uc1609::NOT_EQUAL >= 0x80);
  assert(display_symbol::uc1609::CYR_PE >= 0x80);
  assert(display_symbol::uc1609::unicodeCodepoint(display_symbol::uc1609::GE) == 0x2265);
  assert(display_symbol::uc1609::unicodeCodepoint(display_symbol::uc1609::NOT_EQUAL) == 0x2260);
  assert(display_symbol::uc1609::unicodeCodepoint(display_symbol::uc1609::CYR_PE) == 0x041F);
  assert(display_symbol::uc1609::builtinCodepoint(display_symbol::uc1609::NOT_EQUAL) == 0x07);

  builtin_font::Raster raster;
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8, display_symbol::uc1609::GE, raster));
  assert(raster.width == 5 && raster.height == 8);
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8, display_symbol::uc1609::NOT_EQUAL, raster));
  assert(raster.width == 5 && raster.height == 8);
  assert(builtin_font::decode(builtin_font::FaceId::FONT_3X5, display_symbol::uc1609::CYR_PE, raster));
  assert(raster.width == 3 && raster.height == 5);
}

static void test_builtin_row_rasters(void) {
  for(u32 codepoint = 0; codepoint <= 0xFFFF; ++codepoint) {
    const u8* rows = builtin_font::rows5x8((u16)codepoint);
    if(!rows) continue;
    builtin_font::Raster raster;
    memset(&raster, 0xA5, sizeof(raster));
    assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8,
                                (u16)codepoint, raster));
    assert(raster.width == 5 && raster.height == 8);
    for(u8 y = 0; y < 8; ++y) {
      for(u8 x = 0; x < 8; ++x) {
        const bool expected = x < 5 && (rows[y] & (1U << (4U - x)));
        assert(((raster.data[y] & (0x80U >> x)) != 0) == expected);
      }
    }
    for(usize i = 8; i < sizeof(raster.data); ++i) assert(raster.data[i] == 0);
  }
}

static void test_builtin_scale2x_row_patterns(void) {
  for(u8 width = 1; width <= 8; ++width) {
    for(u8 height = 1; height <= 8; ++height) {
      for(unsigned pattern = 0; pattern < 256; ++pattern) {
        builtin_font::Raster source = {};
        source.width = width;
        source.height = height;
        for(u8 y = 0; y < height; ++y) source.data[y] = (u8)(pattern + 37U * y);
        const auto saved_source = source;
        struct Guarded {
          u32 before;
          builtin_font::Raster raster;
          u32 after;
        } output = {0x12345678, {}, 0x87654321};
        memset(&output.raster, 0xA5, sizeof(output.raster));
        assert(builtin_font::scale2x(source, output.raster));
        assert(output.raster.width == 2U * width && output.raster.height == 2U * height);
        u8 expected[sizeof(output.raster.data)] = {};
        const usize stride = (output.raster.width + 7U) / 8U;
        for(u8 y = 0; y < output.raster.height; ++y) {
          for(u8 x = 0; x < output.raster.width; ++x) {
            if(source.data[y / 2U] & (0x80U >> (x / 2U)))
              expected[(usize)y * stride + x / 8U] |= (u8)(0x80U >> (x & 7U));
          }
        }
        assert(memcmp(output.raster.data, expected, sizeof(expected)) == 0);
        assert(memcmp(&source, &saved_source, sizeof(source)) == 0);
        assert(output.before == 0x12345678 && output.after == 0x87654321);
      }
    }
  }
}

static void test_clock_digits_match_uc1609_font() {
  using namespace rtc_idle_clock;
  for(u8 digit = 0; digit < 10; ++digit) {
    const u8* columns = &UC_Font_One[('0' + digit) * GRAPHIC_CLOCK_DIGIT_WIDTH];
    assert(memcmp(columns, GRAPHIC_DIGIT_COLUMNS[digit], GRAPHIC_CLOCK_DIGIT_WIDTH) == 0);
  }
}

static void test_builtin_3x5_is_tightly_packed(void) {
  const unsigned char* a = font3x5Bitmap('A');
  const unsigned char* b = font3x5Bitmap('B');
  assert(a != nullptr && b == a + 2);
  // A is 111/101/111/101/101 in the source face: 15 row-major bits plus
  // one zero padding bit, not five padded row bytes.
  assert(a[0] == 0xF7 && a[1] == 0xDA);
  assert(font3x5Bitmap(0x0401) != nullptr);
  assert(font3x5Bitmap(0x0400) == nullptr);
}

static void test_m8_special_3x5_glyphs(void) {
  static constexpr i8 legacy_slot[] = {
    0x0D, 0x0C, 0x0B, -1, 0x0A, 0x09, -1, 0x07,
    -1, -1, -1, 0x08, 0x15, 0x16, 0x06, 0x17, -1, -1
  };
  static_assert(sizeof(legacy_slot) ==
                sizeof(mk8::PRIVATE_CODEPOINTS) /
                    sizeof(mk8::PRIVATE_CODEPOINTS[0]),
                "all private M8 signs need a 3x5 glyph");
  const u8* question = font3x5Bitmap('?');
  assert(question != nullptr);
  for(u8 index = 0; index < sizeof(legacy_slot); ++index) {
    const u16 codepoint = mk8::codepoint(
        (u8) (mk8::BYTE_LEFT_ARROW + index));
    const u8* bitmap = font3x5Bitmap(codepoint);
    assert(bitmap != nullptr);
    assert((bitmap[0] | bitmap[1]) != 0);
    assert(memcmp(bitmap, question, 2) != 0);
    if(legacy_slot[index] >= 0) {
      assert(memcmp(bitmap, font3x5Bitmap((u16) legacy_slot[index]), 2) == 0);
    }
    builtin_font::Raster raster = {};
    assert(builtin_font::decode(builtin_font::FaceId::FONT_3X5,
                                codepoint, raster));
    assert(raster.width == 3 && raster.height == 5);
    for(u8 y = 0; y < 5; ++y) {
      for(u8 x = 0; x < 3; ++x) {
        const usize bit = (usize) y * 3U + x;
        const bool packed_pixel =
            (bitmap[bit / 8U] & ((u8) 0x80U >> (bit & 7U))) != 0;
        const bool raster_pixel =
            (raster.data[y] & ((u8) 0x80U >> x)) != 0;
        assert(packed_pixel == raster_pixel);
      }
    }
  }
  assert(memcmp(font3x5Bitmap(0x21BB), font3x5Bitmap(0x05), 2) != 0);
  builtin_font::Raster le = {}, ge = {};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_3X5, 0x2264, le));
  assert(builtin_font::decode(builtin_font::FaceId::FONT_3X5, 0x2265, ge));
  for(u8 x = 0; x < 3; ++x) {
    assert((le.data[3] & ((u8) 0x80U >> x)) == 0); // gap above equals bar
    assert((le.data[4] & ((u8) 0x80U >> x)) != 0);
    for(u8 y = 0; y < 5; ++y) {
      const bool left = (le.data[y] & ((u8) 0x80U >> x)) != 0;
      const bool right = (ge.data[y] & ((u8) 0x80U >> (2U - x))) != 0;
      assert(left == right);
    }
  }
}

static void test_no_supplemental_cyrillic_glyphs(void) {
  static constexpr u16 codepoints[] = {
    0x0404, 0x0454, 0x0406, 0x0456, 0x0407,
    0x0457, 0x0490, 0x0491, 0x040E, 0x045E,
  };
  for(const u16 codepoint : codepoints) {
    assert(builtin_font::rows5x8(codepoint) == nullptr);
    builtin_font::Raster raster = {};
    assert(!builtin_font::decode(builtin_font::FaceId::FONT_5X8,
                                 codepoint, raster));
  }
}

static void test_m8_special_5x8_glyphs(void) {
  builtin_font::Raster question = {};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8,
                              '?', question));
  // These old controller-font slots contain the same drawing but have
  // different byte numbers from M8. The remaining signs have new rasters.
  static constexpr i8 legacy_slot[] = {
    0x0D, 0x0C, 0x0B, 0x19, 0x0A, 0x09, -1, 0x07,
    -1, -1, -1, 0x08, 0x15, 0x16, 0x06, 0x17, -1, -1
  };
  static_assert(sizeof(legacy_slot) ==
                sizeof(mk8::PRIVATE_CODEPOINTS) /
                    sizeof(mk8::PRIVATE_CODEPOINTS[0]),
                "every private M8 sign must have a raster");
  for(u8 index = 0; index < sizeof(legacy_slot); ++index) {
    const u16 codepoint = mk8::codepoint(
        (u8) (mk8::BYTE_LEFT_ARROW + index));
    const u8* rows = builtin_font::rows5x8(codepoint);
    assert(rows != nullptr);
    bool has_ink = false;
    for(u8 y = 0; y < 7; ++y) {
      has_ink = has_ink || rows[y] != 0;
      if(legacy_slot[index] >= 0) {
        u8 expected = 0;
        const unsigned char* columns =
            &UC_Font_One[(usize) legacy_slot[index] * 5U];
        for(u8 x = 0; x < 5; ++x) {
          if((columns[x] & ((u8) 1U << y)) != 0)
            expected |= (u8) 1U << (4U - x);
        }
        assert(rows[y] == expected);
      }
    }
    assert(has_ink && rows[7] == 0);
    builtin_font::Raster raster = {};
    assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8,
                                codepoint, raster));
    assert(raster.width == 5 && raster.height == 8);
    assert(memcmp(raster.data, question.data, sizeof(raster.data)) != 0);
  }
  const u8* le = builtin_font::rows5x8(0x2264);
  const u8* ge = builtin_font::rows5x8(0x2265);
  assert(le[5] == 0 && ge[5] == 0); // equals bar must not touch angle
  assert(le[6] == 0b11111 && ge[6] == 0b11111);
  for(u8 y = 0; y < 8; ++y) {
    for(u8 x = 0; x < 5; ++x) {
      assert(((le[y] >> x) & 1U) == ((ge[y] >> (4U - x)) & 1U));
    }
  }
  builtin_font::Raster legacy_ge = {}, m8_ge = {};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8,
                              display_symbol::uc1609::GE, legacy_ge));
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8, 0x2265, m8_ge));
  assert(memcmp(legacy_ge.data, m8_ge.data, sizeof(m8_ge.data)) == 0);
  assert(builtin_font::rows5x8(0x21BB)[2] == 0b10000); // ↻ is open
  assert(builtin_font::rows5x8(0x21BB)[6] == 0b00111); // ↻ arrow tip
  assert(builtin_font::rows5x8(0x00D7)[3] == 0b00100); // × centre
  assert(builtin_font::rows5x8(0x207B)[1] == 0b01110); // ⁻ raised
  assert(builtin_font::rows5x8(0x21B5)[4] == 0b11110); // ↵ hook
}

static void test_text_grid(void) {
  const text_screen::FontGeometry geometry3x5 = text_screen::fitFontToDisplay(3, 5, 1);
  assert(geometry3x5.rows == 10 && geometry3x5.width == 3 && geometry3x5.height == 5 && geometry3x5.line_gap == 1);
  const text_screen::FontGeometry geometry5x8 = text_screen::fitFontToDisplay(5, 8, 2);
  assert(geometry5x8.rows == 6 && geometry5x8.line_gap == 2);
  const text_screen::FontGeometry geometry5x9 = text_screen::fitFontToDisplay(5, 9, 0);
  assert(geometry5x9.rows == 7);
  const text_screen::FontGeometry geometry10x16 = text_screen::fitFontToDisplay(10, 16, 0);
  assert(geometry10x16.rows == 4 && geometry10x16.width == 10 &&
         geometry10x16.height == 16 && geometry10x16.line_gap == 0);
  const text_screen::FontGeometry geometry8x12 = text_screen::fitFontToDisplay(8, 12, 0);
  assert(geometry8x12.rows == 5 && geometry8x12.width == 8);
  const text_screen::FontGeometry oversized = text_screen::fitFontToDisplay(16, 32, 4);
  assert(oversized.rows == 4 && oversized.width == 10 && oversized.height == 16 && oversized.line_gap == 0);
  const text_screen::FontGeometry invalid = text_screen::sanitizeFontGeometry({255, 255, 255, 255});
  assert(invalid.rows == text_screen::MAX_ROWS);
  assert(invalid.width == 10);
  assert(invalid.height == 6);
  assert(invalid.line_gap == 0);

  text_screen::Grid grid;
  grid.reset(2);
  grid.setCursor(15, 0);
  assert(grid.writeCodepoint(0x0410));
  assert(grid.cell(15, 0) == 0x0410);
  assert(grid.cursorX() == 0 && grid.cursorY() == 1);
  assert(grid.dirtyMask(0) == 0x8000);

  assert(grid.writeByte(3));
  assert(grid.cellIsCustom(0, 1));
  assert(grid.cell(0, 1) == 3);
  grid.clearDirty(0);
  grid.clearDirty(1);
  assert(grid.markCustomSlot(3));
  assert(!grid.markCustomSlot(4));
  assert(grid.dirtyMask(0) == 0);
  assert(grid.dirtyMask(1) == 1);

  grid.markAll();
  assert(grid.dirtyMask(0) == 0xFFFF && grid.dirtyMask(1) == 0xFFFF);
  grid.clearColumns(0x000F);
  assert(grid.dirtyMask(0) == 0xFFF0 && grid.dirtyMask(1) == 0xFFF0);

  grid.setCursor(2, 1);
  assert(grid.writeCodepoint(0xFFF8));
  assert(grid.cell(2, 1) == 0xFFF8);
  assert(!grid.cellIsCustom(2, 1));
}

static void test_text_grid_skips_unchanged_cells(void) {
  text_screen::Grid grid;
  grid.reset(2);

  // Пробел уже находится в очищенной ячейке: курсор движется, damage нет.
  assert(!grid.writeCodepoint(' '));
  assert(grid.cursorX() == 1);
  assert(!grid.anyDirty());

  grid.setCursor(3, 0);
  assert(grid.writeCodepoint('A'));
  assert(grid.dirtyMask(0) == ((u16) 1U << 3));
  grid.clearDirty(0);
  grid.setCursor(3, 0);
  assert(!grid.writeCodepoint('A'));
  assert(!grid.anyDirty());

  // Одинаковое числовое значение, но другой тип ячейки — видимое изменение.
  grid.setCursor(4, 0);
  assert(grid.writeByte(3));
  grid.clearDirty(0);
  grid.setCursor(4, 0);
  assert(!grid.writeByte(3));
  assert(!grid.anyDirty());
  grid.setCursor(4, 0);
  assert(grid.writeCodepoint(3));
  assert(!grid.cellIsCustom(4, 0));
}

static void test_text_grid_wide_rows(void) {
  // One bounded grid serves the calculator and runtime faces of several
  // advances; the active face still chooses its actual visible column count.
  static_assert(sizeof(text_screen::Grid) <= 1500,
                "Grid must remain one bounded display buffer");
  text_screen::Grid grid;
  grid.reset(4, 40);
  assert(grid.rows() == 4 && grid.cols() == 40);
  for(u16 cell = 0; cell < 160; cell++) {
    assert(grid.writeCodepoint((u16) (0x0410 + cell)));
  }
  for(u8 row = 0; row < 4; row++) {
    assert(grid.dirtyMask(row) == 0xFFFF);
    for(u8 col = 0; col < 40; col++) {
      assert(grid.cell(col, row) == 0x0410 + row * 40 + col);
      assert(!grid.cellIsCustom(col, row));
    }
  }
  // The last row wraps to its own beginning, just like the original grid.
  assert(grid.cursorX() == 0 && grid.cursorY() == 3);
  grid.setCursor(255, 255);
  assert(grid.cursorX() == 39 && grid.cursorY() == 3);
  grid.newline();
  assert(grid.cursorX() == 0 && grid.cursorY() == 3);

  grid.clearColumns(0xFFFF);
  assert(!grid.anyDirty());
  const u8 boundary_columns[] = {15, 16, 31, 32, 39};
  for(u8 col : boundary_columns) {
    grid.setCursor(col, 1);
    assert(grid.writeByte(3));
  }
  for(u8 col = 0; col < 40; col++) {
    const bool expected = col == 15 || col == 16 || col == 31 || col == 32 || col == 39;
    assert(grid.cellIsCustom(col, 1) == expected);
    assert(!grid.cellIsCustom(col, 0));
    assert(!grid.cellIsCustom(col, 2));
  }
  grid.clearColumns(0xFFFE);
  assert(grid.dirtyMask(1) == 0xFFFF);
  assert(grid.dirtyMask(0) == 0 && grid.dirtyMask(2) == 0);
  grid.clearDirty(1);
  assert(!grid.anyDirty());
  grid.setCursor(32, 1);
  assert(!grid.writeByte(3));
  assert(!grid.anyDirty());
  assert(grid.markCustomSlot(3));
  assert(grid.dirtyMask(1) == 0xFFFF);
  assert(!grid.markCustomSlot(4));
  grid.clearDirty(1);
  grid.setCursor(32, 1);
  assert(grid.writeCodepoint(3));
  assert(!grid.cellIsCustom(32, 1) && grid.cellIsCustom(31, 1));

  grid.reset(10);
  assert(grid.rows() == 10 && grid.cols() == 16);
  assert(!grid.anyDirty());
  for(u8 row = 0; row < 10; row++) {
    for(u8 col = 0; col < 16; col++) {
      assert(grid.cell(col, row) == ' ');
      assert(!grid.cellIsCustom(col, row));
    }
  }
  grid.setCursor(15, 9);
  assert(grid.writeByte(7));
  assert(grid.cursorX() == 0 && grid.cursorY() == 9);
  assert(grid.dirtyMask(9) == 0x8000);
  grid.clearColumns(0x8000);
  assert(!grid.anyDirty());
}

static void test_text_grid_geometry_bounds(void) {
  text_screen::Grid grid;
  grid.reset(0, 0);
  assert(grid.rows() == 1 && grid.cols() == 1);
  grid.setCursor(255, 255);
  assert(grid.cursorX() == 0 && grid.cursorY() == 0);
  assert(grid.writeCodepoint('A'));
  assert(grid.cell(0, 0) == 'A');
  assert(grid.dirtyMask(0) == 1);
  assert(grid.cell(1, 0) == ' ' && grid.cell(0, 1) == ' ');
  grid.markCell(255, 255);
  grid.clearDirty(255);
  assert(grid.dirtyMask(255) == 0);

  grid.reset(255, 255);
  assert(grid.rows() == 10 && grid.cols() == 64);
  for(u16 cell = 0; cell < 640; cell++) assert(grid.writeByte(2));
  assert(grid.cellIsCustom(63, 9));
  assert(grid.cursorX() == 0 && grid.cursorY() == 9);
  for(u8 row = 0; row < grid.rows(); row++) grid.clearDirty(row);
  assert(!grid.anyDirty());

  // Adjacent rows can share one flag byte. Clearing either must preserve
  // the other's dirty/custom bits even when the width exceeds sixteen.
  grid.reset(10, 17);
  assert(grid.rows() == 10 && grid.cols() == 17);
  grid.setCursor(16, 0);
  assert(grid.writeByte(4));
  assert(grid.writeByte(5));
  assert(grid.cellIsCustom(16, 0) && grid.cellIsCustom(0, 1));
  grid.clearDirty(0);
  assert(grid.dirtyMask(0) == 0 && grid.dirtyMask(1) == 0xFFFF);
  grid.clearDirty(1);
  assert(!grid.anyDirty());
  assert(grid.markCustomSlot(4));
  assert(grid.dirtyMask(0) == 0xFFFF && grid.dirtyMask(1) == 0);
  grid.clearDirty(0);
  assert(grid.markCustomSlot(5));
  assert(grid.dirtyMask(0) == 0 && grid.dirtyMask(1) == 0xFFFF);

  grid.reset(2, 15);
  grid.markAll();
  grid.clearColumns(0x4001);
  assert(grid.dirtyMask(0) == 0x3FFE && grid.dirtyMask(1) == 0x3FFE);
  grid.clearDirty(0);
  assert(grid.dirtyMask(0) == 0 && grid.dirtyMask(1) == 0x3FFE);
  grid.clear();
  assert(!grid.anyDirty());
}

static void test_page_damage(void) {
  u16 masks[8] = {};
  assert(!page_damage::any(masks, 8));

  page_damage::markSpan(masks, 8, 8, 0, 10, 0x0001);
  assert(masks[0] == 0x0001);
  assert(masks[1] == 0x0001);
  for(u8 page = 2; page < 8; page++) assert(masks[page] == 0);

  page_damage::markSpan(masks, 8, 8, 18, 6, 0x0080);
  assert(masks[2] == 0x0080);
  page_damage::markSpan(masks, 8, 8, 63, 2, 0x8000);
  assert(masks[7] == 0x8000);
  page_damage::markSpan(masks, 8, 8, 64, 8, 0xFFFF);
  assert(masks[7] == 0x8000);

  page_damage::markAll(masks, 8, 0x0100);
  for(u8 page = 0; page < 8; page++) {
    assert((masks[page] & 0x0100) != 0);
  }
  assert(page_damage::any(masks, 8));
  page_damage::clear(masks, 8);
  assert(!page_damage::any(masks, 8));
}

static void test_uc1609_buffer_geometry(void) {
  assert(uc1609_safety::valid_dimensions(192, 64, 192, 64));
  assert(uc1609_safety::valid_dimensions(12, 64, 192, 64));
  assert(!uc1609_safety::valid_dimensions(0, 64, 192, 64));
  assert(!uc1609_safety::valid_dimensions(192, 63, 192, 64));
  assert(!uc1609_safety::valid_dimensions(193, 64, 192, 64));
  assert(uc1609_safety::intersects_panel(-11, 0, 12, 64, 192, 64));
  assert(!uc1609_safety::intersects_panel(-12, 0, 12, 64, 192, 64));
  assert(!uc1609_safety::intersects_panel(192, 0, 12, 64, 192, 64));

  usize offset = 9999;
  assert(uc1609_safety::pixel_offset(12, 64, 11, 63, offset));
  assert(offset == 95);
  assert(!uc1609_safety::pixel_offset(12, 64, 12, 63, offset));
  assert(!uc1609_safety::pixel_offset(12, 64, 0, 64, offset));
}

} // безымянное пространство имён

static void validate_external_font(const char* path, bool require_ink) {
  std::ifstream input(path, std::ios::binary);
  assert(input);
  const std::vector<u8> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  fmk::Face face;
  assert(face.open(bytes.data(), bytes.size()));
  bool has_ink = false;
  for(u16 index = 0; index < face.metrics().glyph_count; index++) {
    fmk::Glyph glyph;
    u8 bitmap[fmk::MAX_BITMAP_SIZE];
    assert(face.glyphAt(index, glyph));
    assert(face.decode(glyph, bitmap, sizeof(bitmap)));
    for(u8 y = 0; y < glyph.height; y++) {
      for(u8 x = 0; x < glyph.width; x++) has_ink = has_ink || fmk::bitmapPixel(bitmap, glyph.width, x, y);
    }
  }
  assert(!require_ink || has_ink);
}

int main(int argc, char** argv) {
  test_mono_raw_and_rle();
  test_reset_revokes_backing_storage();
  test_proportional_metadata_is_read();
  test_crc_and_padding_are_validated();
  test_lcd_scaling();
  test_uc1609_display_symbol_tokens();
  test_builtin_row_rasters();
  test_builtin_scale2x_row_patterns();
  test_clock_digits_match_uc1609_font();
  test_builtin_3x5_is_tightly_packed();
  test_m8_special_3x5_glyphs();
  test_no_supplemental_cyrillic_glyphs();
  test_m8_special_5x8_glyphs();
  test_text_grid();
  test_text_grid_skips_unchanged_cells();
  test_text_grid_wide_rows();
  test_text_grid_geometry_bounds();
  test_page_damage();
  test_uc1609_buffer_geometry();
  if(argc > 1) validate_external_font(argv[1], argc > 2 && strcmp(argv[2], "--require-ink") == 0);
  printf("display_font_self_test: ok\n");
  return 0;
}
