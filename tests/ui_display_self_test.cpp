#include "display.hpp"
#include "display_buffer_loan.hpp"
#include "calculator_face.hpp"
#include "calculator_segment_reference.hpp"
#include "display_symbols.hpp"
#include "exclusive_buffer.hpp"
#include "lcd_ru.hpp"
#include "mk8_codec.hpp"
#include "mk8_literal.hpp"
#include "rtc_idle_clock_core.hpp"
#include "shared_scratch.hpp"
#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <new>

static bool allocation_forbidden = false;
void* operator new(std::size_t bytes) {
  assert(!allocation_forbidden);
  if(void* value = std::malloc(bytes ? bytes : 1)) return value;
  throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

namespace ui_display_test {
const u8* scratch_bytes = nullptr;
usize scratch_size = 0;
const u8* workspace_bytes = nullptr;
usize workspace_size = 0;
u8* bulk_bytes = nullptr;
usize bulk_size = 0;
bool bulk_owned = false;
}

MK61Display* main_lcd_pointer = nullptr;

// Rendering may service device I/O. This host fixture has no storage worker.
void storage_io_process() {}

namespace exclusive_buffer {
bool acquire(Owner owner, usize size) {
  if(owner != Owner::DISPLAY_FONT || !ui_display_test::bulk_bytes || size > ui_display_test::bulk_size) return false;
  ui_display_test::bulk_owned = true;
  return true;
}
void release(Owner owner) { if(owner == Owner::DISPLAY_FONT) ui_display_test::bulk_owned = false; }
u8* data(Owner owner) { return owner == Owner::DISPLAY_FONT && ui_display_test::bulk_owned ? ui_display_test::bulk_bytes : nullptr; }
Owner current_owner() { return ui_display_test::bulk_owned ? Owner::DISPLAY_FONT : Owner::NONE; }
}
namespace shared_scratch {
Owner current_owner() { return ui_display_test::scratch_bytes ? Owner::EXPLORER_VIEW : Owner::NONE; }
}
namespace shared_memory {
Owner active_owner(Arena arena) {
  return arena == Arena::WORKSPACE && ui_display_test::workspace_bytes
      ? Owner::SETUP : Owner::NONE;
}
bool contains(Arena arena, const void* pointer, usize size) {
  if(arena == Arena::BULK) {
    return ui_display_test::bulk_owned && pointer == ui_display_test::bulk_bytes &&
        size <= ui_display_test::bulk_size;
  }
  if(arena == Arena::WORKSPACE) {
    return pointer == ui_display_test::workspace_bytes &&
        size <= ui_display_test::workspace_size;
  }
  return arena == Arena::SCRATCH && pointer == ui_display_test::scratch_bytes &&
         size <= ui_display_test::scratch_size;
}
}

namespace {
using ui_display_test::Frame;

bool sameProfile(lcd_display::TextProfile a, lcd_display::TextProfile b) {
  return a.rows == b.rows && a.glyph_width == b.glyph_width &&
      a.glyph_height == b.glyph_height && a.line_gap == b.line_gap;
}

void putPixel(Frame& frame, int x, int y) {
  assert(x >= 0 && x < 192 && y >= 0 && y < 64);
  frame[(unsigned) y / 8U * 192U + (unsigned) x] |= (u8) (1U << (y & 7));
}

u8 referenceUiRows(ui_font::Face face) {
  const auto metrics = ui_font::metrics(face);
  return (u8) ((64U + metrics.line_gap) /
               (metrics.height + metrics.line_gap));
}

u8 referenceUiTop(ui_font::Face face) {
  const auto metrics = ui_font::metrics(face);
  const u8 rows = referenceUiRows(face);
  const unsigned occupied = rows * metrics.height +
      (rows - 1U) * metrics.line_gap;
  return (u8) ((64U - occupied) / 2U);
}

// Independent full-frame reference: no page iteration, damage map or Grid.
// It uses the same atlas bytes so the comparison concerns display layout.
void referenceGlyph(Frame& frame, ui_font::Face face, u16 cp,
                     int pen, u8 row, int right = 190) {
  const auto metrics = ui_font::metrics(face);
  const auto glyph = ui_font::glyph(face, cp);
  const int top = referenceUiTop(face) +
      row * (metrics.height + metrics.line_gap) + metrics.ascent - glyph.bearing_y;
  for(u8 y = 0; y < glyph.height; ++y) {
    for(u8 x = 0; x < glyph.width; ++x) {
      const int px = pen + glyph.bearing_x + x;
      if(px >= right) continue;
      if(font_glyph::pixel(glyph, x, y)) putPixel(frame, px, top + y);
    }
  }
}

void referenceBuiltin(Frame& frame, ui_font::Face face, u16 cp,
                       int pen, u8 row) {
  builtin_font::Raster raster{};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8, cp, raster));
  const auto metrics = ui_font::metrics(face);
  const int top = referenceUiTop(face) +
      row * (metrics.height + metrics.line_gap) + metrics.ascent - 8;
  for(u8 y = 0; y < raster.height; ++y) {
    for(u8 x = 0; x < raster.width; ++x) {
      if(fmk::bitmapPixel(raster.data, raster.width, x, y)) putPixel(frame, pen + x, top + y);
    }
  }
}

void putMsbBit(u8* bytes, usize& bit, bool value) {
  if(value) bytes[bit / 8U] |= (u8) (0x80U >> (bit & 7U));
  ++bit;
}

// Minimal, valid FMK2 UI face: space plus '?'..'A', mono 3x12 with a four-pixel
// advance.  It is built without heap allocation so the display test keeps
// enforcing the firmware's allocation-free rendering contract.
void makeExternalUiFont(u8 (&font)[39]) {
  std::memset(font, 0, sizeof(font));
  std::memcpy(font, "FMK2", 4);
  font[4] = fmk::FLAG_MONOSPACED;
  font[5] = 3;
  font[6] = 12;
  font[7] = 0x31; // advance=4, line gap=1
  font[8] = 4;
  font[10] = 2;
  font[12] = (u8) sizeof(font);
  font[16] = ' ';
  font[17] = 0;
  font[18] = '?';
  font[19] = 2; // '?', '@', 'A'
  usize bit = 20U * 8U;
  for(u8 glyph = 0; glyph < 4; ++glyph) {
    putMsbBit(font, bit, false); // raw bitmap
    for(u8 y = 0; y < 12; ++y) {
      for(u8 x = 0; x < 3; ++x) {
        bool pixel = false;
        if(glyph == 1) { // '?'
          pixel = y == 0 || (x == 2 && y < 4) ||
              (x == 1 && (y == 4 || y == 7));
        } else if(glyph == 2) { // '@'
          pixel = y == 0 || y == 6 || x == 0 || x == 2;
        } else if(glyph == 3) { // 'A'
          pixel = (x == 1 && y == 0) ||
              ((x == 0 || x == 2) && y > 0) || y == 5;
        }
        putMsbBit(font, bit, pixel);
      }
    }
  }
  assert(bit <= sizeof(font) * 8U && bit > (sizeof(font) - 1U) * 8U);
  const u16 crc = fmk::checksum(font, sizeof(font));
  font[14] = (u8) crc;
  font[15] = (u8) (crc >> 8);
}

// The game face deliberately uses the smallest supported geometry. Four
// glyph records are exactly two bytes each at 3x5 (raw flag + 15 pixels).
void makeExternalRuntimeFont(u8 (&font)[28], u8 advance = 4) {
  std::memset(font, 0, sizeof(font));
  std::memcpy(font, "FMK2", 4);
  font[4] = fmk::FLAG_MONOSPACED;
  font[5] = 3;
  font[6] = 5;
  assert(advance >= 3 && advance <= 16);
  font[7] = (u8) (((advance - 1U) << 4U) | 1U);
  font[8] = 4;
  font[10] = 2;
  font[12] = (u8) sizeof(font);
  font[16] = ' ';
  font[17] = 0;
  font[18] = '?';
  font[19] = 2; // '?', '@', 'A'
  usize bit = 20U * 8U;
  for(u8 glyph = 0; glyph < 4; ++glyph) {
    putMsbBit(font, bit, false);
    for(u8 y = 0; y < 5; ++y) {
      for(u8 x = 0; x < 3; ++x) {
        const bool pixel = glyph != 0 &&
            (y == 0 || y == 4 || x == 0 || x == 2);
        putMsbBit(font, bit, pixel);
      }
    }
  }
  assert(bit == sizeof(font) * 8U);
  const u16 crc = fmk::checksum(font, sizeof(font));
  font[14] = (u8) crc;
  font[15] = (u8) (crc >> 8);
}

// Runtime proportional faces retain a nominal advance in their header. It is
// the cell-oriented COLS contract for BASIC even though rendering uses each
// glyph's own advance.
void makeExternalRuntimeProportionalFont(u8 (&font)[31]) {
  std::memset(font, 0, sizeof(font));
  std::memcpy(font, "FMK2", 4);
  font[5] = 3;
  font[6] = 5;
  font[7] = 0x31; // nominal advance=4, line gap=1
  font[8] = 4;
  font[10] = 2;
  font[12] = (u8) sizeof(font);
  font[16] = ' ';
  font[17] = 0;
  font[18] = '?';
  font[19] = 2; // '?', '@', 'A'
  usize bit = 20U * 8U;
  for(u8 glyph = 0; glyph < 4; ++glyph) {
    const u8 width = glyph == 0 ? 1U : 3U;
    const u8 advance = glyph == 0 ? 2U : 4U;
    for(i8 shift = 3; shift >= 0; --shift)
      putMsbBit(font, bit, ((width - 1U) & (1U << shift)) != 0);
    for(i8 shift = 3; shift >= 0; --shift)
      putMsbBit(font, bit, ((advance - 1U) & (1U << shift)) != 0);
    putMsbBit(font, bit, false);
    for(u8 y = 0; y < 5; ++y) {
      for(u8 x = 0; x < width; ++x) {
        const bool pixel = glyph != 0 &&
            (y == 0 || y == 4 || x == 0 || x + 1U == width);
        putMsbBit(font, bit, pixel);
      }
    }
  }
  assert(bit <= sizeof(font) * 8U && bit > (sizeof(font) - 1U) * 8U);
  const u16 crc = fmk::checksum(font, sizeof(font));
  font[14] = (u8) crc;
  font[15] = (u8) (crc >> 8);
}

void referenceExternal(Frame& frame, const prepared_font::Face& face, u16 cp,
                       int pen, u8 row, int right = 190) {
  prepared_font::Glyph glyph = {};
  if(!face.glyph(cp, glyph)) assert(face.glyph('?', glyph));
  u8 bitmap[fmk::MAX_BITMAP_SIZE] = {};
  assert(face.decode(glyph, bitmap, sizeof(bitmap)));
  const auto& metrics = face.metrics();
  const u8 rows = (u8) ((64U + metrics.line_gap) /
                        (metrics.height + metrics.line_gap));
  const unsigned occupied = rows * metrics.height +
      (rows - 1U) * metrics.line_gap;
  const int top = (64U - occupied) / 2U +
      row * (metrics.height + metrics.line_gap);
  for(u8 y = 0; y < glyph.height; ++y) {
    for(u8 x = 0; x < glyph.width; ++x) {
      if(pen + x < right && fmk::bitmapPixel(bitmap, glyph.width, x, y)) {
        putPixel(frame, pen + x, top + y);
      }
    }
  }
}

template<usize N>
usize prepareFont(const u8 (&source)[N], u8* output, usize capacity) {
  fmk::Face face;
  assert(face.open(source, N));
  usize size = 0;
  assert(fmk::prepare(face, output, capacity, size));
  return size;
}

void referenceMono(Frame& frame, u16 cp, int pen, u8 row) {
  builtin_font::Raster raster{};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8, cp, raster));
  const int top = row * 8;
  for(u8 y = 0; y < raster.height; ++y) {
    for(u8 x = 0; x < raster.width; ++x) {
      if(fmk::bitmapPixel(raster.data, raster.width, x, y)) {
        putPixel(frame, pen + x, top + y);
      }
    }
  }
}

void referenceClassic10x16(Frame& frame, u16 cp, int pen, u8 row) {
  builtin_font::Raster raster{};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_5X8, cp, raster));
  for(u8 y = 0; y < raster.height; ++y) {
    for(u8 x = 0; x < raster.width; ++x) {
      if(!fmk::bitmapPixel(raster.data, raster.width, x, y)) continue;
      for(u8 dy = 0; dy < 2; ++dy) {
        for(u8 dx = 0; dx < 2; ++dx) {
          putPixel(frame, pen + x * 2 + dx, row * 16 + y * 2 + dy);
        }
      }
    }
  }
}

void referenceCompact3x5(Frame& frame, u16 cp, int pen, u8 row) {
  builtin_font::Raster raster{};
  assert(builtin_font::decode(builtin_font::FaceId::FONT_3X5, cp, raster));
  const int top = 2 + row * 6;
  for(u8 y = 0; y < raster.height; ++y) {
    for(u8 x = 0; x < raster.width; ++x) {
      if(fmk::bitmapPixel(raster.data, raster.width, x, y)) {
        putPixel(frame, pen + x, top + y);
      }
    }
  }
}

template<std::size_t N>
void referenceText(Frame& frame, ui_font::Face face, const u16 (&text)[N],
                    u8 row, int left = 2, int right = 190) {
  for(u16 cp : text) {
    referenceGlyph(frame, face, cp, left, row, right);
    left += ui_font::glyph(face, cp).advance;
  }
}

void expectFrame(const Frame& expected) {
  if(ui_display_test::frame != expected) {
    for(unsigned byte = 0; byte < expected.size(); ++byte) {
      if(ui_display_test::frame[byte] == expected[byte]) continue;
      std::fprintf(stderr, "frame mismatch: page=%u x=%u actual=%02x expected=%02x\n",
          byte / 192U, byte % 192U, ui_display_test::frame[byte], expected[byte]);
      break;
    }
    assert(false);
  }
}

void startUi(MK61Display& display, u8 family = 1, u8 size = 14) {
  ui_display_test::reset();
  display.begin();
  display.setUiFont(family, size);
  display.beginUiText();
  const u8 expected_rows = family == 5 ? 10U :
      (family == 0 ? 8U : (family == 4 ? 4U
                                    : referenceUiRows(display.uiFontFace())));
  assert(display.uiTextActive() && display.rows() == expected_rows);
}

void test_basic_text_bitmap() {
  u8 letter[8],space[8],question[8],cyrillic[8];
  assert(builtin_font::copyRows5x8('A',letter));
  assert(builtin_font::copyRows5x8(' ',space));
  assert(builtin_font::copyRows5x8('?',question));
  assert(builtin_font::copyRows5x8(0x0416,cyrillic));
  assert(std::memcmp(letter,space,8)!=0 && std::memcmp(letter,question,8)!=0);
  for(u8 value:space)assert(value==0);
  for(unsigned surface=0;surface<(MK61_ENABLE_USB_SCREEN?2U:1U);++surface) {
    for(unsigned font=0;font<4;++font) {
      MK61Display display;
      ui_display_test::reset();display.begin();
      if(font){display.setUiFont(font==1?1:font==2?4:5,12);display.beginUiText();}
#if MK61_ENABLE_USB_SCREEN
      if(surface)assert(display.enterUsbScreen());
#endif
      display.cursorOff();display.clear();
      display.printWrappedText("ABC 123",7,0,1,false,true);
      display.printWrappedText(M8("ТЕСТ"),4,1,1,false,true);
      display.flush();
      Frame expected=ui_display_test::frame;
#if MK61_ENABLE_USB_SCREEN
      if(surface)std::memcpy(expected.data(),display.usbScreenFramebuffer(),expected.size());
#endif
      Frame captured{};
      assert(display.copyTextBitmap(captured.data(),captured.size(),0,display.rows()));
      assert(captured==expected);
      const unsigned sends=ui_display_test::transfers;
      assert(display.beginFullscreenBitmap());
      captured.fill(0xA5);
      Frame replacement=expected;
      assert(display.flowTextBitmap(captured.data(),captured.size(),"Z",1,0,1,true)==1);
      // Capturing text while BASIC owns the screen must not present a frame.
      assert(ui_display_test::transfers==sends);
      assert(display.copyTextBitmap(replacement.data(),replacement.size(),0,1));
      bool changed=false,preserved=false;
      for(unsigned i=0;i<captured.size();++i) {
        changed|=captured[i]!=0xA5;
        preserved|=captured[i]==0xA5;
        // Every replaced bit agrees with the normal text renderer.
        assert(((captured[i]^replacement[i]) & (captured[i]^0xA5))==0);
      }
      assert(changed && preserved);
      display.endFullscreenBitmap();
#if MK61_ENABLE_USB_SCREEN
      if(surface)display.leaveUsbScreen();
#endif
    }
  }
}

void test_profile_and_scope() {
  MK61Display display;
  display.begin();
  const auto calculator = lcd_display::textProfile3x5();
  display.setTextProfile(calculator);
  assert(!display.uiTextActive() && display.rows() == 10);
  display.setUiFont(1, 12);
  {
    MK61DisplayTextScope ui(display);
    assert(display.uiTextActive() && display.rows() == 5);
    assert(sameProfile(display.textProfile(), calculator));
    display.printUiLine(0, M8("Меню"));
    {
      MK61DisplayTextScope code(display, false);
      assert(!display.uiTextActive() && display.rows() == 10);
      display.setCursor(15, 9);
      display.writeCodepoint('5');
      assert(display.cursorX() == 0 && display.cursorY() == 9);
    }
    assert(display.uiTextActive() && display.rows() == 5);
    display.setUiFont(2, 14);
    // A persisted/portable legacy Roboto value is migrated to Pixel at the
    // display boundary, so no stale third family can leak back into the UI.
    assert(display.uiFontFamily() == 1 && display.uiFontSize() == 14 &&
           display.rows() == 4);
    assert(sameProfile(display.textProfile(), calculator));
    display.setUiFont(0, 14);
    assert(display.uiTextActive() && display.rows() == 8);
    assert(sameProfile(display.textProfile(), calculator));
    display.setUiFont(1, 14);
    assert(display.uiTextActive() && display.rows() == 4);
    display.setUiFont(1, 16);
    assert(display.uiTextActive() && display.rows() == 3);
    display.setUiFont(4, 12);
    assert(display.uiFontFamily() == 4 && display.uiFontSize() == 16 &&
           display.rows() == 4 && display.cols() == 16);
  }
  assert(!display.uiTextActive() && display.rows() == 10);
  assert(sameProfile(display.textProfile(), calculator));
}

void test_localized_message_selects_ui_renderer() {
  MK61Display display;
  main_lcd_pointer = &display;
  ui_display_test::reset();
  display.begin();
  display.setUiFont(1, 14);
  display.beginCalculatorFace();
  assert(!display.uiTextActive());

  lcd_ru::print_lines("USB Disk", "starting...");
  assert(display.uiTextActive());
  assert(display.uiFontFamily() == 1);

  lcd_ru::print_fixed_lines("CGRAM", "diagnostic");
  assert(!display.uiTextActive());
}

void test_preview_of_same_calculator_profile() {
  // One 3x5 A, same geometry as the calculator's profile. This deliberately
  // exercises the unchanged-profile path while UI mode changes underneath.
  u8 font[] = {'F','M','K','2',1,3,5,0x31,1,0,1,0,20,0,0,0,
               'A',0,0x2B,0xED};
  const u16 crc = fmk::checksum(font, sizeof(font));
  font[14] = (u8) crc;
  font[15] = (u8) (crc >> 8);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  ui_display_test::workspace_bytes = prepared;
  ui_display_test::workspace_size = prepared_size;
  MK61Display display;
  startUi(display);
  display.endUiText();
  display.setTextProfile(lcd_display::textProfile3x5());
  display.beginUiText();
  assert(display.rows() == 4);
  assert(display.setFontPreview(prepared, (u16) prepared_size));
  assert(!display.uiTextActive() && display.rows() == 10);
  display.setCursor(15, 9);
  display.writeCodepoint('A');
  assert(display.cursorX() == 0 && display.cursorY() == 9);
  display.clearFontPreview();
  assert(display.uiTextActive() && display.rows() == 4);
  display.printUiLine(0, "A");
  Frame expected{};
  static constexpr u16 text[] = {'A'};
  referenceText(expected, display.uiFontFace(), text, 0);
  expectFrame(expected);
  ui_display_test::workspace_bytes = nullptr;
  ui_display_test::workspace_size = 0;
}

void test_live_ui_font_sample() {
  MK61Display display;
  display.begin();
  const auto calculator = lcd_display::textProfile3x5();
  display.setTextProfile(calculator);
  // The chooser renders its sample on the last UI row, aligned to the text
  // after the menu gutter. Use the real paged renderer, not a mock.
  const u8 faces[][2] = {{1, 12}, {1, 14}, {1, 16}, {2, 16}, {1, 16}};
  static constexpr u16 sample[] = {0x0410, 0x0430, ' ', 0x0411, 0x0431,
                                 ' ', 'W', 'i', ' ', '1', '2', '3'};
  Frame previous{};
  for(unsigned i = 0; i < sizeof(faces) / sizeof(faces[0]); ++i) {
    display.setUiFont(faces[i][0], faces[i][1]);
    display.beginUiText();
    display.clear();
    const u8 sample_row = (u8) (display.rows() - 1U);
    display.printUiLine(sample_row, M8("Аа Бб Wi 123"), ' ');
    Frame expected{};
    referenceText(expected, display.uiFontFace(), sample, sample_row, 14);
    expectFrame(expected);
    assert(sameProfile(display.textProfile(), calculator));
    if(i > 0 && i < 3) assert(ui_display_test::frame != previous);
    if(i >= 3) assert(ui_display_test::frame == previous);
    previous = ui_display_test::frame;
  }
  display.setUiFont(0, 14);
  assert(display.uiTextActive() && display.rows() == 8);
}

void test_mono_ui_is_fixed_and_independent() {
  MK61Display display;
  startUi(display, 0, 14);
  display.printUiLine(0, M8("Аа Wi"));
  Frame expected{};
  const u16 text[] = {0x0410, 0x0430, ' ', 'W', 'i'};
  int pen = 2;
  for(u16 cp : text) {
    referenceMono(expected, cp, pen, 0);
    pen += 6;
  }
  expectFrame(expected);
  const Frame at_14 = ui_display_test::frame;
  display.setUiFont(0, 12);
  display.printUiLine(0, M8("Аа Wi"));
  expectFrame(expected);
  assert(ui_display_test::frame == at_14);
  assert(display.measureUiText("WWW") == display.measureUiText("iii"));

  // Every physical page now holds a complete 5x8 row. Check the last row,
  // partial updates and erasure: stale 16px damage geometry lost odd rows.
  for(u8 row = 1; row < 8; ++row) {
    const char text[] = {(char) ('0' + row), 0};
    display.printUiLine(row, text);
    referenceMono(expected, (u8) text[0], 2, row);
    expectFrame(expected);
  }
  display.printUiLine(3, "");
  std::memset(expected.data() + 3 * 192, 0, 192);
  expectFrame(expected);
#if MK61_ENABLE_USB_SCREEN
  assert(display.enterUsbScreen());
  assert(display.rows() == 8);
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(), expected.size()) == 0);
  display.printUiLine(7, "Z");
  std::memset(expected.data() + 7 * 192, 0, 192);
  referenceMono(expected, 'Z', 2, 7);
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(), expected.size()) == 0);
  display.leaveUsbScreen();
  assert(display.uiTextActive() && display.rows() == 8);
  // UI owners redraw after displayModeRevision changes (row decorations are
  // deliberately reset at that boundary), just as for proportional faces.
  display.printUiLine(0, M8("Аа Wi"));
  for(u8 row = 1; row < 8; ++row) {
    const char text[] = {(char) (row == 7 ? 'Z' : '0' + row), 0};
    display.printUiLine(row, row == 3 ? "" : text);
  }
  expectFrame(expected);
#endif
}

void test_classic_ui_is_exact_2x_builtin() {
  MK61Display display;
  startUi(display, 4, 16);
  assert(display.uiFontClassic10x16());
  assert(display.uiTextWidth() == 192);
  assert(display.cols() == 16 && display.rows() == 4);
  assert(display.measureUiText("WWW") == 36);
  assert(display.measureUiText("iii") == 36);

  display.printUiLine(0, "Awi");
  display.printUiLine(1, "Settings", '>');
  display.printUiLine(2, "Classic", 0, 'M');
  Frame expected{};
  int pen = 0;
  for(u16 cp : {u16('A'), u16('w'), u16('i')}) {
    referenceClassic10x16(expected, cp, pen, 0);
    pen += 12;
  }
  referenceClassic10x16(expected, '>', 0, 1);
  pen = 12;
  for(const char* text = "Settings"; *text; ++text) {
    referenceClassic10x16(expected, (u8) *text, pen, 1);
    pen += 12;
  }
  pen = 0;
  for(const char* text = "Classic"; *text; ++text) {
    referenceClassic10x16(expected, (u8) *text, pen, 2);
    pen += 12;
  }
  referenceClassic10x16(expected, 'M', 180, 2);
  expectFrame(expected);
}

void test_compact_ui_uses_builtin_3x5() {
  MK61Display display;
  startUi(display, 5, 5);
  assert(display.uiFontCompact3x5() && !display.uiFontClassic10x16());
  assert(display.uiFontFamily() == 5 && display.uiFontSize() == 5);
  assert(display.uiTextWidth() == 188);
  assert(display.cols() == 47 && display.rows() == 10);
  assert(display.measureUiText("WWW") == 12);

  display.printUiLine(0, "Awi");
  display.printUiLine(1, "Settings", '>');
  display.printUiLine(9, "Compact", 0, 'M');
  Frame expected{};
  int pen = 2;
  for(u16 cp : {u16('A'), u16('w'), u16('i')}) {
    referenceCompact3x5(expected, cp, pen, 0);
    pen += 4;
  }
  referenceCompact3x5(expected, '>', 2, 1);
  pen = 14;
  for(const char* text = "Settings"; *text; ++text) {
    referenceCompact3x5(expected, (u8) *text, pen, 1);
    pen += 4;
  }
  pen = 2;
  for(const char* text = "Compact"; *text; ++text) {
    referenceCompact3x5(expected, (u8) *text, pen, 9);
    pen += 4;
  }
  referenceCompact3x5(expected, 'M', 178, 9);
  expectFrame(expected);
}

void writeGridLine(text_screen::Grid& grid, u8 row, u8 column,
                   const char* text) {
  grid.setCursor(column, row);
  while(*text) grid.writeCodepoint((u8) *text++);
}

void writeDisplayLine(MK61Display& display, u8 row, u8 column,
                      const char* text) {
  display.setCursor(column, row);
  while(*text) display.writeCodepoint((u8) *text++);
}

bool framePixel(const Frame& frame, unsigned x, unsigned y) {
  return (frame[y / 8U * 192U + x] & (1U << (y & 7U))) != 0;
}

void test_segment_source_and_scaled_pixels() {
  using calculator_segment_reference::planes;
  for(unsigned mask = 0; mask < 256; ++mask) {
    for(unsigned row = 0; row < 256; ++row) {
      u16 expected = 0;
      if(row < 35)
        for(unsigned segment = 0; segment < 8; ++segment)
          if(mask & (1U << segment)) expected |= planes[segment][row];
      assert(calculator_face::sourceRow((u8)mask, (u8)row) == expected);
    }
  }
  calculator_face::setFont(calculator_face::Font::MK61);
  text_screen::Grid model;
  model.reset(6);
  for(unsigned mask = 0; mask < 256; ++mask) {
    u8 masks[12];
    Frame expected{}, actual{};
    // The blank service row's three rails occupy only rows 11 and 12.
    const unsigned rails[3][2] = {{1,61}, {65,45}, {113,78}};
    for(const auto& rail : rails) {
      for(unsigned x = rail[0]+2; x < rail[0]+rail[1]-2; ++x)
        putPixel(expected, (int)x, 12);
      putPixel(expected, (int)(rail[0]+1), 11);
      putPixel(expected, (int)(rail[0]+rail[1]-2), 11);
    }
    for(unsigned slot = 0; slot < 12; ++slot) {
      masks[slot] = (u8)(mask + slot*37);
      for(unsigned row = 0; row < 35; ++row) {
        u16 bits = 0;
        for(unsigned segment = 0; segment < 8; ++segment)
          if(masks[slot] & (1U << segment)) bits |= planes[segment][row];
        for(unsigned col = 0; col < 16; ++col)
          if(bits & (0x8000U >> col))
            putPixel(expected, (int)(slot*16+3+(col*16+13)/27),
                     (int)(31+(row*16+13)/27));
      }
    }
    calculator_face::setSegmentFrame(masks);
    calculator_face::renderFrame(model, actual.data());
    assert(actual == expected);
  }
  calculator_face::setSegmentFrame(nullptr);
}

void test_fixed_calculator_face() {
  text_screen::Grid model;
  model.reset(6);
  writeGridLine(model, 0, 0, "RUN");
  model.setCursor(6, 0);
  model.writeCodepoint(display_symbol::uc1609::CYR_GHE);
  model.writeCodepoint('P');
  model.writeCodepoint(display_symbol::uc1609::CYR_DE);
  writeGridLine(model, 0, 10, "F SIN");
  writeGridLine(model, 1, 0, "-12.34567 -09");
  Frame expected{};
  calculator_face::renderFrame(model, expected.data());

  MK61Display display;
  display.begin();
  ui_display_test::reset();
  {
    MK61DisplayUpdate update(display);
    display.clear();
    writeDisplayLine(display, 0, 0, "RUN");
    display.setCursor(6, 0);
    display.writeCodepoint(display_symbol::uc1609::CYR_GHE);
    display.writeCodepoint('P');
    display.writeCodepoint(display_symbol::uc1609::CYR_DE);
    writeDisplayLine(display, 0, 10, "F SIN");
    writeDisplayLine(display, 1, 0, "-12.34567 -09");
    display.beginCalculatorFace();
  }
  assert(display.calculatorFaceActive());
  assert(ui_display_test::transfers == 8);
  expectFrame(expected);

  // В покое часы занимают правое поле текущей команды. Скрытие обязано
  // восстановить исходную мнемонику пиксель-в-пиксель и на новом фиксированном
  // лице калькулятора, а не только в обычном текстовом UI.
  const Frame without_clock = expected;
  u32 clock[rtc_idle_clock::GRAPHIC_CLOCK_HEIGHT] = {};
  assert(rtc_idle_clock::build_graphic_clock(12, 34, clock));
  assert(display.showTopRightOverlay(
      clock, rtc_idle_clock::GRAPHIC_CLOCK_WIDTH,
      rtc_idle_clock::GRAPHIC_CLOCK_HEIGHT,
      rtc_idle_clock::GRAPHIC_CLOCK_CLEAR_BORDER));
  const unsigned clock_total_width = rtc_idle_clock::GRAPHIC_CLOCK_WIDTH +
      rtc_idle_clock::GRAPHIC_CLOCK_CLEAR_BORDER * 2U;
  const unsigned clock_total_height = rtc_idle_clock::GRAPHIC_CLOCK_HEIGHT +
      rtc_idle_clock::GRAPHIC_CLOCK_CLEAR_BORDER * 2U;
  const unsigned clock_left = 192U - clock_total_width;
  expected = without_clock;
  for(unsigned y = 0; y < clock_total_height; ++y) {
    for(unsigned x = clock_left; x < 192U; ++x) {
      expected[y / 8U * 192U + x] &= (u8) ~(1U << (y & 7U));
    }
  }
  for(unsigned y = 0; y < rtc_idle_clock::GRAPHIC_CLOCK_HEIGHT; ++y) {
    for(unsigned x = 0; x < rtc_idle_clock::GRAPHIC_CLOCK_WIDTH; ++x) {
      if((clock[y] & ((u32) 1U << x)) != 0) {
        putPixel(expected,
                 (int) (clock_left + rtc_idle_clock::GRAPHIC_CLOCK_CLEAR_BORDER + x),
                 (int) (rtc_idle_clock::GRAPHIC_CLOCK_CLEAR_BORDER + y));
      }
    }
  }
  expectFrame(expected);
  display.hideTopRightOverlay();
  expected = without_clock;
  expectFrame(expected);

  // The original 16x35 pixels and 27-pixel advance are scaled together by
  // 16/27. Twelve cells still fit, but each glyph is 10x21 with a six-pixel
  // gap; the rightmost decimal point remains inside the glass.
  assert(framePixel(expected, 43, 48) && framePixel(expected, 43, 51));
  assert(framePixel(expected, 54, 31));
  assert(framePixel(expected, 149, 39) && !framePixel(expected, 148, 39));

  // Preserve the asymmetric chamfers and widening of the supplied raster;
  // replacing it with a generic straight seven-segment face is a regression.
  text_screen::Grid one;
  one.reset(6);
  writeGridLine(one, 1, 0, "1");
  Frame straight{};
  calculator_face::renderFrame(one, straight.data());
  assert(framePixel(straight, 11, 32));
  assert(!framePixel(straight, 10, 32));
  assert(framePixel(straight, 10, 34));
  assert(framePixel(straight, 11, 34));
  assert(!framePixel(straight, 9, 34));
  assert(framePixel(straight, 8, 43));
  assert(framePixel(straight, 10, 43));
  assert(!framePixel(straight, 7, 43));
  assert(!framePixel(straight, 11, 43));

  // Г and L are full-height derivatives of E. In particular, Г must retain
  // E's lower-left segment and L must retain its upper-left segment.
  text_screen::Grid letters;
  letters.reset(6);
  letters.setCursor(0, 1);
  letters.writeCodepoint('E');
  letters.writeCodepoint(display_symbol::uc1609::CYR_GHE);
  letters.writeCodepoint('L');
  Frame letter_frame{};
  calculator_face::renderFrame(letters, letter_frame.data());
  assert(framePixel(letter_frame, 16 + 6, 31));  // Г: top
  assert(framePixel(letter_frame, 16 + 3, 43));  // Г: lower stem
  assert(!framePixel(letter_frame, 16 + 3, 46)); // Г: no bottom
  assert(!framePixel(letter_frame, 32 + 6, 31)); // L: no top
  assert(framePixel(letter_frame, 32 + 4, 35));  // L: upper stem
  assert(framePixel(letter_frame, 32 + 3, 46));  // L: bottom

  text_screen::Grid without_dot;
  without_dot.reset(6);
  writeGridLine(without_dot, 1, 0, "-1234567 -09");
  text_screen::Grid with_dot;
  with_dot.reset(6);
  writeGridLine(with_dot, 1, 0, "-12.34567 -09");
  Frame plain{};
  Frame dotted{};
  calculator_face::renderFrame(without_dot, plain.data());
  calculator_face::renderFrame(with_dot, dotted.data());
  unsigned changed_bits = 0;
  for(unsigned i = 0; i < plain.size(); ++i) {
    u8 bits = (u8) (plain[i] ^ dotted[i]);
    while(bits) { changed_bits += bits & 1U; bits >>= 1U; }
  }
  assert(changed_bits == 8);

  // A decimal after the twelfth (rightmost) digit still belongs to that
  // digit, and its last pixel must fit exactly inside the 192x64 framebuffer.
  text_screen::Grid rightmost;
  rightmost.reset(6);
  writeGridLine(rightmost, 1, 0, "012345678901.");
  Frame rightmost_frame{};
  calculator_face::renderFrame(rightmost, rightmost_frame.data());
  assert(framePixel(rightmost_frame, 176 + 11, 32));
  assert(framePixel(rightmost_frame, 188, 51));
  for(unsigned x = 0; x < 192; ++x) {
    assert(!framePixel(rightmost_frame, x, 52));
  }
  for(unsigned slot = 0; slot < 12; ++slot) {
    for(unsigned x = slot * 16; x < slot * 16 + 3; ++x) {
      for(unsigned y = 31; y <= 51; ++y) {
        assert(!framePixel(rightmost_frame, x, y));
      }
    }
    for(unsigned x = slot * 16 + 13; x < slot * 16 + 16; ++x) {
      for(unsigned y = 31; y <= 51; ++y) {
        assert(!framePixel(rightmost_frame, x, y));
      }
    }
  }

  // A raw mask uses the same seven segment planes plus the decimal-point
  // plane, independently of the text/X2 model underneath. The former sign
  // position is a full seven-segment cell in this graphical view too.
  u8 raw_masks[12] = {};
  raw_masks[0] = 0xFF;
  raw_masks[1] = 0x81; // A and point in the second physical position
  calculator_face::setSegmentFrame(raw_masks);
  Frame raw_frame{};
  calculator_face::renderFrame(model, raw_frame.data());
  assert(framePixel(raw_frame, 16 + 6, 31));
  assert(framePixel(raw_frame, 16 + 12, 51));
  assert(framePixel(raw_frame, 6, 31));
  assert(framePixel(raw_frame, 12, 51));
  display.invalidateCalculatorFace();
  expectFrame(raw_frame);
  calculator_face::setSegmentFrame(nullptr);
  display.invalidateCalculatorFace();
  expectFrame(expected);

  // The graph replaces all digits, including decimal points, but leaves
  // every pixel outside the indicator identical to the calculator face.
  u8 plot[192*4] = {};
  plot[0]=1; plot[192+73]=0x81; plot[192*4-1]=0x80;
  Frame graphed = expected;
  for(unsigned y=28; y<60; ++y) for(unsigned x=0; x<192; ++x) {
    auto& column = graphed[y/8*192+x];
    const unsigned bit=1U<<(y%8);
    if(plot[(y-28)/8*192+x] & (1U<<((y-28)%8))) column |= bit;
    else column &= ~bit;
  }
  calculator_face::setPlotFrame(plot);
  display.invalidateCalculatorFace();
  expectFrame(graphed);
  calculator_face::setPlotFrame(nullptr);
  display.invalidateCalculatorFace();
  expectFrame(expected);

#if MK61_ENABLE_USB_SCREEN
  assert(display.enterUsbScreen());
  assert(display.usbScreenActive() && display.calculatorFaceActive());
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  calculator_face::setPlotFrame(plot);
  display.invalidateCalculatorFace();
  display.flush();
  assert(std::memcmp(display.usbScreenFramebuffer(), graphed.data(),graphed.size())==0);
  calculator_face::setPlotFrame(nullptr);
  calculator_face::setSegmentFrame(raw_masks);
  display.invalidateCalculatorFace();
  display.flush();
  assert(std::memcmp(display.usbScreenFramebuffer(), raw_frame.data(),
                     raw_frame.size()) == 0);
  calculator_face::setSegmentFrame(nullptr);
  display.invalidateCalculatorFace();
  display.flush();
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.setCursor(12, 1);
  display.writeCodepoint('8');
  model.setCursor(12, 1);
  model.writeCodepoint('8');
  calculator_face::renderFrame(model, expected.data());
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.leaveUsbScreen();
  assert(display.calculatorFaceActive());
  expectFrame(expected);
#endif

  display.clear();
  assert(!display.calculatorFaceActive());
}

void test_calculator_face_after_fullscreen_bitmap() {
  for(u8 font = 0; font < 2; ++font) {
    calculator_face::setSegmentFrame(nullptr);
    MK61Display display;
    display.begin();
    display.clear();
    display.setCalculatorFont(font);
    writeDisplayLine(display, 0, 0, "P");
    writeDisplayLine(display, 1, 0, "-12.34567");
    display.beginCalculatorFace();
    Frame bitmap{};
    bitmap.fill(0xA5);

    // The public APP graphics API is temporary, including repeated begin.
    // Exiting it must preserve the chosen calculator renderer on UC1609.
    assert(display.beginFullscreenBitmap());
    assert(display.beginFullscreenBitmap());
    assert(display.showFullscreenBitmap(bitmap.data(), bitmap.size()));
    display.endFullscreenBitmap();
    assert(display.calculatorFaceActive());
    assert(calculator_face::font() == (font ? calculator_face::Font::CLASSIC_10X16
                                          : calculator_face::Font::MK61));

#if MK61_ENABLE_USB_SCREEN
    display.clear();
    writeDisplayLine(display, 0, 0, "P");
    writeDisplayLine(display, 1, 0, "-12.34567");
    display.beginCalculatorFace();
    text_screen::Grid model;
    model.reset(display.rows());
    writeGridLine(model, 0, 0, "P");
    writeGridLine(model, 1, 0, "-12.34567");
    Frame expected{};
    calculator_face::renderFrame(model, expected.data());
    assert(display.enterUsbScreen());
    assert(display.beginFullscreenBitmap());
    assert(display.beginFullscreenBitmap());
    assert(display.showFullscreenBitmap(bitmap.data(), bitmap.size()));
    display.endFullscreenBitmap();
    assert(display.calculatorFaceActive());
    assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(), expected.size()) == 0);
    display.leaveUsbScreen();
    assert(display.calculatorFaceActive());
    expectFrame(expected);

    // A heartbeat timeout/detach can happen before graphics_end(). The
    // physical display must recover the calculator role without rebooting.
    assert(display.enterUsbScreen());
    assert(display.beginFullscreenBitmap());
    assert(display.showFullscreenBitmap(bitmap.data(), bitmap.size()));
    display.leaveUsbScreen();
    assert(display.calculatorFaceActive());
    expectFrame(expected);
    display.endFullscreenBitmap();
    assert(display.calculatorFaceActive());
#endif

    // An explicit clear selects ordinary text, even if called during a
    // bitmap. The saved calculator role must not override that decision.
#if MK61_ENABLE_USB_SCREEN
    assert(display.enterUsbScreen());
#endif
    assert(display.beginFullscreenBitmap());
    display.clear();
    display.endFullscreenBitmap();
    assert(!display.calculatorFaceActive());
#if MK61_ENABLE_USB_SCREEN
    display.leaveUsbScreen();
    assert(!display.calculatorFaceActive());
#endif
  }
  calculator_face::setFont(calculator_face::Font::MK61);
}

void test_classic_calculator_font() {
  text_screen::Grid model;
  model.reset(6);
  writeGridLine(model, 0, 0, "RUN");
  writeGridLine(model, 1, 0, "012345678901.");
  Frame segments{};
  calculator_face::setFont(calculator_face::Font::MK61);
  calculator_face::renderFrame(model, segments.data());
  Frame expected = segments;
  std::memset(expected.data() + 2 * 192, 0, expected.size() - 2 * 192);
  for(u8 slot = 0; slot < 12; ++slot) {
    referenceClassic10x16(expected, (u8) ('0' + slot % 10), slot * 16 + 3, 2);
  }
  for(u8 y = 46; y < 48; ++y) {
    putPixel(expected, 190, y);
    putPixel(expected, 191, y);
  }

  MK61Display display;
  display.begin();
  display.clear();
  {
    MK61DisplayUpdate update(display);
    writeDisplayLine(display, 0, 0, "RUN");
    writeDisplayLine(display, 1, 0, "012345678901.");
    display.beginCalculatorFace();
  }
  expectFrame(segments);
  display.setCalculatorFont(1);
  assert(calculator_face::font() == calculator_face::Font::CLASSIC_10X16);
  expectFrame(expected);
  display.setCalculatorFont(255);
  expectFrame(expected);
  display.setUiFont(1, 16);
  expectFrame(expected); // UI selection cannot change calculator digits.

  // Native core masks and the semantic text representation agree on digits
  // and decimal points even when the underlying text grid is different.
  const u8 masks[] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D,
                     0x7D, 0x07, 0x7F, 0x6F, 0x3F, 0x86};
  calculator_face::setSegmentFrame(masks);
  display.invalidateCalculatorFace();
  expectFrame(expected);
#if MK61_ENABLE_USB_SCREEN
  assert(display.enterUsbScreen());
  assert(display.calculatorFaceActive());
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(), expected.size()) == 0);
  display.setCalculatorFont(0);
  display.flush();
  assert(std::memcmp(display.usbScreenFramebuffer(), segments.data(), segments.size()) == 0);
  display.setCalculatorFont(1);
  display.flush();
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(), expected.size()) == 0);
  display.leaveUsbScreen();
  expectFrame(expected);
#endif
  calculator_face::setSegmentFrame(nullptr);

  // Private calculator signs must use the same enlarged builtin decoder as
  // the UI; no seven-segment-only omissions for Г, arrows or error letters.
  text_screen::Grid symbols;
  symbols.reset(6);
  const u16 tokens[] = {'-', 'E', 'L', 'C', display_symbol::uc1609::CYR_GHE,
                        display_symbol::uc1609::RT_ARROW};
  Frame symbols_expected{};
  for(u8 slot = 0; slot < sizeof(tokens) / sizeof(tokens[0]); ++slot) {
    symbols.setCursor(slot, 1);
    symbols.writeCodepoint(tokens[slot]);
    referenceClassic10x16(symbols_expected, tokens[slot], slot * 16 + 3, 2);
  }
  Frame actual{};
  calculator_face::renderFrame(symbols, actual.data());
  // Empty service fields still draw their separators.
  std::memcpy(symbols_expected.data(), actual.data(), 2 * 192);
  assert(actual == symbols_expected);

  // A non-textual mask must retain its actual segments, not turn into '?'.
  const u8 arbitrary[12] = {0x81};
  calculator_face::setSegmentFrame(arbitrary);
  calculator_face::renderFrame(symbols, actual.data());
  display.setCalculatorFont(0);
  calculator_face::renderFrame(symbols, symbols_expected.data());
  assert(actual == symbols_expected);
  calculator_face::setSegmentFrame(nullptr);
  display.invalidateCalculatorFace();
  expectFrame(segments);
}

void test_invalid_custom_slot_uses_ui_fallback() {
  MK61Display display;
  startUi(display);
  display.endUiText();
  display.setTextProfile(lcd_display::textProfile3x5());
  display.beginUiText();
  u8 glyph[8] = {31,17,31,17,31,17,31,0};
  display.createChar(3, glyph);
  display.setCursor(0, 0);
  display.write(3);
  display.writeCodepoint('A');
  display.clearCustomChar(3);
  Frame expected{};
  referenceBuiltin(expected, display.uiFontFace(), '?', 2, 0);
  referenceGlyph(expected, display.uiFontFace(), 'A', 8, 0);
  expectFrame(expected);
}

void test_external_calculator_font_is_isolated_from_ui() {
  // Oversized solid '?' makes inherited calculator metrics visibly wrong.
  // The production FMK parser validates this fixture before installation.
  u8 font[83] = {'F','M','K','2',1,16,32,0xF0,1,0,1,0,83,0,0,0,
                 '?',0};
  font[18] = 0x7F; // raw bitmap mode bit followed by seven foreground pixels
  std::memset(font + 19, 0xFF, 63);
  font[82] = 0x80; // last pixel and zero padding
  const u16 crc = fmk::checksum(font, sizeof(font));
  font[14] = (u8) crc;
  font[15] = (u8) (crc >> 8);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  u8 bulk[prepared_font::MAX_IMAGE_SIZE]{};
  ui_display_test::bulk_bytes = bulk;
  ui_display_test::bulk_size = sizeof(bulk);
  MK61Display display;
  startUi(display);
  assert(display.installPreparedFont(prepared, (u16) prepared_size));
  assert(display.externalFontActive() && display.uiTextActive());
  display.printUiLine(0, "A");
  Frame expected{};
  referenceGlyph(expected, display.uiFontFace(), 'A', 2, 0);
  expectFrame(expected);

  display.clear();
  u8 custom[8] = {31,31,31,31,31,31,31,31};
  display.createChar(1, custom);
  display.write(1);
  display.writeCodepoint('A');
  display.clearCustomChar(1);
  expected.fill(0);
  referenceBuiltin(expected, display.uiFontFace(), '?', 2, 0);
  referenceGlyph(expected, display.uiFontFace(), 'A', 8, 0);
  expectFrame(expected);

  display.endUiText();
  assert(display.externalFontActive());
  display.writeCodepoint('?');
  expected.fill(0);
  for(unsigned y = 0; y < 16; ++y) {
    for(unsigned x = 1; x < 11; ++x) putPixel(expected, (int) x, (int) y);
  }
  expectFrame(expected);
  display.useBuiltinFont();
  assert(!display.externalFontActive() && !ui_display_test::bulk_owned);
  ui_display_test::bulk_bytes = nullptr;
  ui_display_test::bulk_size = 0;
}

void test_external_ui_font_layout_fallback_and_lifetime() {
  u8 font[39];
  makeExternalUiFont(font);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  u8 bulk[prepared_font::MAX_IMAGE_SIZE]{};
  ui_display_test::bulk_bytes = bulk;
  ui_display_test::bulk_size = sizeof(bulk);

  MK61Display display;
  ui_display_test::reset();
  display.begin();
  // A wrong size is rejected before it can evict an already active face.
  assert(!display.installPreparedUiFont(prepared, (u16) prepared_size, 14));
  assert(!display.externalFontActive() && !ui_display_test::bulk_owned);
  assert(display.installPreparedUiFont(prepared, (u16) prepared_size, 12));
  assert(display.externalFontActive() && display.externalUiFont() != nullptr);
  display.setUiFont(3, 12);
  display.beginUiText();
  assert(display.uiTextActive() && display.rows() == 5);
  assert(display.measureUiText("AA") == 8);

  // Cyrillic А is absent and has no legacy icon in this tiny FMK, so the FMK
  // '?' is used. A private right-arrow token deliberately keeps its familiar
  // resident art.
  static const char absent_m8[] = {'A', (char) 0xC0, 0};
  display.printUiLine(0, absent_m8);
  display.setCursor(0, 1);
  display.writeCodepoint(display_symbol::uc1609::RT_ARROW);
  display.writeCodepoint('A');
  Frame expected{};
  referenceExternal(expected, *display.externalUiFont(), 'A', 2, 0);
  referenceExternal(expected, *display.externalUiFont(), '?', 6, 0);
  referenceBuiltin(expected, display.uiFontFace(),
                   display_symbol::uc1609::RT_ARROW, 2, 1);
  referenceExternal(expected, *display.externalUiFont(), 'A', 8, 1);
  for(u8 row = 2; row < 4; ++row) {
    const u8 count = row == 2 ? 16U : 2U;
    char private_symbols[17] = {};
    for(u8 col = 0; col < count; ++col) {
      const u8 byte = (u8) (mk8::BYTE_LEFT_ARROW +
          (row - 2U) * 16U + col);
      private_symbols[col] = (char) byte;
      referenceBuiltin(expected, display.uiFontFace(), mk8::codepoint(byte),
                       2 + col * 6, row);
    }
    display.printUiLine(row, private_symbols);
    assert(display.measureUiText(private_symbols) == count * 6U);
  }
  expectFrame(expected);

  // Calculator rendering stays its own fixed face even while an external UI
  // family owns BULK.
  display.beginCalculatorFace();
  display.clear();
  writeDisplayLine(display, 1, 0, "1.");
  display.beginCalculatorFace();
  text_screen::Grid model;
  model.reset(6);
  writeGridLine(model, 1, 0, "1.");
  calculator_face::renderFrame(model, expected.data());
  expectFrame(expected);

  display.clearExternalUiFont();
  assert(!display.externalFontActive() && display.externalUiFont() == nullptr &&
         !ui_display_test::bulk_owned);
  ui_display_test::bulk_bytes = nullptr;
  ui_display_test::bulk_size = 0;
}

void test_runtime_font_uses_full_47_by_10_grid() {
  u8 font[28];
  makeExternalRuntimeFont(font);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  u8 bulk[prepared_font::MAX_IMAGE_SIZE]{};
  ui_display_test::bulk_bytes = bulk;
  ui_display_test::bulk_size = sizeof(bulk);

  MK61Display display;
  ui_display_test::reset();
  display.begin();
  assert(display.installPreparedUiFont(prepared, (u16) prepared_size, 0));
  display.setUiFont(3, 12);
  display.beginUiText();
  assert(display.rows() == 10 && display.cols() == 47);

  char full_row[48];
  std::memset(full_row, 'A', sizeof(full_row) - 1U);
  full_row[sizeof(full_row) - 1U] = 0;
  display.printUiLine(0, full_row);
  Frame expected{};
  for(u8 col = 0; col < 47; ++col) {
    referenceExternal(expected, *display.externalUiFont(), 'A',
                      (u8) (2U + col * 4U), 0);
  }
  expectFrame(expected);

  // Row nine proves the gutter/tail damage maps also cover all ten rows.
  display.printUiLine(9, "A", ' ', 'A');
  referenceExternal(expected, *display.externalUiFont(), 'A', 14, 9);
  referenceExternal(expected, *display.externalUiFont(), 'A', 178, 9);
  expectFrame(expected);

  display.clearExternalUiFont();
  ui_display_test::bulk_bytes = nullptr;
  ui_display_test::bulk_size = 0;
}

void test_runtime_font_columns_follow_advance() {
  u8 font[28];
  makeExternalRuntimeFont(font, 6);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  u8 bulk[prepared_font::MAX_IMAGE_SIZE]{};
  ui_display_test::bulk_bytes = bulk;
  ui_display_test::bulk_size = sizeof(bulk);

  MK61Display display;
  ui_display_test::reset();
  display.begin();
  assert(display.installPreparedUiFont(prepared, (u16) prepared_size, 0));
  display.setUiFont(3, 12);
  display.beginUiText();
  assert(display.rows() == 10);
  assert(display.cols() == 31); // floor((192 - 2*2) / 6)

  display.clearExternalUiFont();
  ui_display_test::bulk_bytes = nullptr;
  ui_display_test::bulk_size = 0;
}

void test_runtime_proportional_font_keeps_nominal_columns() {
  u8 font[31];
  makeExternalRuntimeProportionalFont(font);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  u8 bulk[prepared_font::MAX_IMAGE_SIZE]{};
  ui_display_test::bulk_bytes = bulk;
  ui_display_test::bulk_size = sizeof(bulk);

  MK61Display display;
  ui_display_test::reset();
  display.begin();
  assert(display.installPreparedUiFont(prepared, (u16) prepared_size, 0));
  display.setUiFont(3, 12);
  display.beginUiText();
  assert(display.rows() == 10);
  assert(display.cols() == 47); // nominal floor((192 - 2*2) / 4)
  assert(display.measureUiText("A A") == 10); // 4 + 2 + 4, truly proportional
  assert(display.uiTextWidth() == 188);

  char wrapped[52];
  std::memset(wrapped, 'A', 45);
  wrapped[45] = ' ';
  std::memset(wrapped + 46, 'A', 5);
  wrapped[51] = 0;
  assert(display.printWrappedText(wrapped, 51, 0, 3) == 2);
  Frame expected{};
  const prepared_font::Face* const external = display.externalUiFont();
  assert(external != nullptr);
  for(u8 column = 0; column < 45; ++column)
    referenceExternal(expected, *external, 'A', 2 + column * 4, 0);
  for(u8 column = 0; column < 5; ++column)
    referenceExternal(expected, *external, 'A', 2 + column * 4, 1);
  expectFrame(expected);

  display.clear();
  assert(display.printWrappedText(wrapped, 51, 0, 1, true) == 1);
  expected.fill(0);
  for(u8 column = 0; column < 5; ++column)
    referenceExternal(expected, *external, 'A', 2 + column * 4, 0);
  expectFrame(expected);

  display.clearExternalUiFont();
  ui_display_test::bulk_bytes = nullptr;
  ui_display_test::bulk_size = 0;
}

void test_mixed_text_and_page_parity() {
  static constexpr u16 mixed[] = {'A', 0x0416, 'i', 0x0451, ' ', 'W', '9', 0x0443};
  for(u8 size : {12, 14, 16}) {
    MK61Display display;
    startUi(display, 1, size);
    Frame expected{};
    for(u8 row = 0; row < display.rows(); ++row) {
      display.printUiLine(row, M8("AЖiё W9у"));
      referenceText(expected, display.uiFontFace(), mixed, row);
    }
    expectFrame(expected);
    u16 advance = 0;
    for(u16 cp : mixed) advance = (u16) (advance + ui_font::glyph(display.uiFontFace(), cp).advance);
    assert(display.measureUiText(M8("AЖiё W9у")) == advance);
    assert(display.measureUiText("WWW") > display.measureUiText("iii"));

    // Incremental writes invalidate only intersecting pages. They must
    // produce the same pixels as whole-row replacement on every visible row.
    display.clear();
    for(u8 row = 0; row < display.rows(); ++row) {
      display.setCursor(0, row);
      for(u16 cp : mixed) display.writeCodepoint(cp);
    }
    expectFrame(expected);
  }
}

void test_m8_ui_text_metrics_and_pixels_agree() {
  for(u8 family : {0, 1}) {
    MK61Display display;
    startUi(display, family, 14);
    u16 expected_width = 0;
    const char* cursor = M8("Настройки");
    while(*cursor != 0) {
      const u16 codepoint = mk8::next(cursor);
      expected_width = (u16) (expected_width + (family == 0 ? 6U :
          ui_font::glyph(display.uiFontFace(), codepoint).advance));
    }
    assert(display.measureUiText(M8("Настройки")) == expected_width);
    display.printUiLine(0, M8("Настройки"));
    const Frame expected = ui_display_test::frame;
    display.clear();
    display.printUiLine(0, M8("Настройки"));
    expectFrame(expected);
  }
}

void test_all_private_m8_symbols_in_pixel_ui() {
  for(u8 size : {12, 14, 16}) {
    MK61Display display;
    startUi(display, 1, size);
    Frame expected{};
    for(u8 row = 0; row < 2; ++row) {
      const u8 count = row == 0 ? 16U : 2U;
      char text[17] = {};
      int pen = 2;
      for(u8 col = 0; col < count; ++col) {
        const u8 byte = (u8) (mk8::BYTE_LEFT_ARROW + row * 16U + col);
        const u16 codepoint = mk8::codepoint(byte);
        text[col] = (char) byte;
        const ui_font::Glyph glyph = ui_font::glyph(display.uiFontFace(), codepoint);
        if(glyph.fallback) {
          referenceBuiltin(expected, display.uiFontFace(), codepoint, pen, row);
          pen += 6;
        } else {
          referenceGlyph(expected, display.uiFontFace(), codepoint, pen, row);
          pen += glyph.advance;
        }
      }
      display.printUiLine(row, text);
      assert(display.measureUiText(text) == pen - 2);
    }
    expectFrame(expected);
  }
}

void test_short_replacement_and_gutters() {
  MK61Display display;
  startUi(display);
  display.printUiLine(0, M8("Очень длинная строка для замены"), '>','M');
  display.printUiLine(1, M8("Нижняя строка"));
  display.printUiLine(0, "A");
  Frame expected{};
  static constexpr u16 a[] = {'A'};
  static constexpr u16 lower[] = {0x041D,0x0438,0x0436,0x043D,0x044F,0x044F,' ',0x0441,0x0442,0x0440,0x043E,0x043A,0x0430};
  referenceText(expected, display.uiFontFace(), a, 0);
  referenceText(expected, display.uiFontFace(), lower, 1);
  expectFrame(expected);

  display.clear();
  display.printUiLine(0, "A", ' ', 'M');
  display.printUiLine(1, "A", '>', 'M');
  expected.fill(0);
  referenceText(expected, display.uiFontFace(), a, 0, 14, 178);
  referenceText(expected, display.uiFontFace(), a, 1, 14, 178);
  referenceGlyph(expected, display.uiFontFace(), '>', 2, 1);
  referenceGlyph(expected, display.uiFontFace(), 'M', 178, 0);
  referenceGlyph(expected, display.uiFontFace(), 'M', 178, 1);
  expectFrame(expected);
  display.printUiLine(0, nullptr);
  for(unsigned y = 0; y < 16; ++y) {
    for(unsigned x = 0; x < 192; ++x) {
      assert((ui_display_test::frame[y / 8U * 192U + x] & (1U << (y & 7U))) == 0);
    }
  }
}

void test_ellipsis_and_invalid_m8() {
  for(u8 size : {12, 14, 16}) {
    MK61Display display;
    startUi(display, 1, size);
    char text[101];
    for(char letter : {'W', 'i'}) {
      std::memset(text, letter, sizeof(text) - 1);
      text[sizeof(text) - 1] = 0;
      display.printUiLine(0, text);
      const auto face = display.uiFontFace();
      const unsigned advance = ui_font::glyph(face, letter).advance;
      const unsigned ellipsis = ui_font::glyph(face, 0x2026).advance;
      unsigned count = (188U - ellipsis) / advance;
      const unsigned token_limit = display.cols() - 1U;
      if(count > token_limit) count = token_limit;
      Frame expected{};
      int pen = 2;
      for(unsigned glyph = 0; glyph < count; ++glyph) {
        referenceGlyph(expected, face, letter, pen, 0);
        pen += advance;
      }
      referenceGlyph(expected, face, 0x2026, pen, 0);
      expectFrame(expected);
    }
    display.printUiLine(0, "\x01\x7F\x98");
    Frame expected{};
    static constexpr u16 invalid[] = {'?', '?', '?'};
    referenceText(expected, display.uiFontFace(), invalid, 0);
    expectFrame(expected);
    assert(display.measureUiText("\x01\x7F\x98") == display.measureUiText("???"));
  }
}

void test_cursor_and_stop_redraw() {
  MK61Display display;
  startUi(display);
  display.printUiLine(0, "WiA");
  const Frame no_cursor = ui_display_test::frame;
  display.setCursor(2, 0);
  display.cursorOn();
  Frame expected = no_cursor;
  const auto face = display.uiFontFace();
  const auto metrics = ui_font::metrics(face);
  const unsigned pen = 2U + ui_font::glyph(face, 'W').advance + ui_font::glyph(face, 'i').advance;
  const unsigned width = ui_font::glyph(face, 'A').advance - 1U;
  for(unsigned x = 0; x < width; ++x) putPixel(expected, (int) (pen + x), metrics.height);
  expectFrame(expected);
  assert(display.deepIdleReady());
  assert(display.prepareDeepIdle());
  assert(ui_display_test::sleeping);
  ui_display_test::frame.fill(0xA5); // panel lost its RAM while asleep
  const unsigned before = ui_display_test::transfers;
  assert(display.resumeDeepIdle());
  assert(!ui_display_test::sleeping && ui_display_test::transfers == before + 8);
  expectFrame(expected);
  assert(display.uiTextActive() && display.cursorX() == 2 && display.cursorY() == 0);
  display.cursorOff();
  expectFrame(no_cursor);
  display.blinkOn();
  expected = no_cursor;
  for(unsigned y = 1; y < 1U + metrics.height; ++y) {
    for(unsigned x = 0; x < width; ++x) {
      expected[y / 8U * 192U + pen + x] ^= (u8) (1U << (y & 7U));
    }
  }
  expectFrame(expected);
  display.blinkOff();
  expectFrame(no_cursor);
  assert(display.beginFullscreenBitmap());
  assert(!display.deepIdleReady());
  display.endFullscreenBitmap();
  assert(display.deepIdleReady());
}

void test_cursor_blinks_on_trailing_ui_marker() {
  MK61Display display;
  startUi(display);
  display.printUiLine(0, "Programs", 0, '/');
  const Frame no_cursor = ui_display_test::frame;
  assert(display.cols() > 40);

  display.setCursor((u8) (display.cols() - 1U), 0);
  display.blinkOn();
  const Frame with_cursor = ui_display_test::frame;
  assert(with_cursor != no_cursor);

  // The proportional trailing gutter starts at x=178.  The selected-row
  // cursor must blink there, not at the obsolete logical column 39 whose
  // accumulated proportional advance is already outside the panel.
  bool changed_in_trailing_gutter = false;
  for(unsigned y = 0; y < 16; ++y) {
    for(unsigned x = 178; x < 190; ++x) {
      const u8 bit = (u8) (1U << (y & 7U));
      const unsigned offset = y / 8U * 192U + x;
      if(((with_cursor[offset] ^ no_cursor[offset]) & bit) != 0) {
        changed_in_trailing_gutter = true;
      }
    }
  }
  assert(changed_in_trailing_gutter);
  display.blinkOff();
  expectFrame(no_cursor);
}

void test_partial_page_overlay_restoration() {
  MK61Display display;
  startUi(display);
  display.printUiLine(0, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW");
  const Frame original = ui_display_test::frame;
  const u32 overlay[] = {0x101,0x082,0x044,0x028,0x010,0x010,0x028,0x044,0x082,0x101};
  assert(display.showTopRightOverlay(overlay, 9, 10, 1));
  Frame expected = original;
  for(unsigned y = 0; y < 12; ++y) {
    for(unsigned x = 181; x < 192; ++x) {
      expected[y / 8U * 192U + x] &= (u8) ~(1U << (y & 7U));
    }
  }
  for(unsigned y = 0; y < 10; ++y) {
    for(unsigned x = 0; x < 9; ++x) {
      if(overlay[y] & (1U << x)) putPixel(expected, (int) (182 + x), (int) (1 + y));
    }
  }
  expectFrame(expected);
  display.hideTopRightOverlay();
  expectFrame(original);
}

void expectDiskCorner(const Frame& underlying, const u8* shown, u8 state) {
  bool different = false;
  for(unsigned i = 0; i < underlying.size(); ++i) {
    if(i / 192U >= 2 || i % 192U < 176) assert(shown[i] == underlying[i]);
    else different = different || shown[i] != underlying[i];
  }
  assert(different);
  // Disk silhouette, empty margin and animated activity dot.
  for(unsigned x = 178; x <= 186; ++x) assert(shown[x] & 4U);
  assert(shown[176] == 0 && shown[177] == 0);
  assert(shown[192 + 190] == (state == 2 ? 0x0C : 0));
  assert(shown[192 + 191] == (state == 2 ? 0x0C : 0));
}

void exportFrame(const Frame& frame, const char* name) {
  const char* directory = std::getenv("MK61_DISPLAY_TEST_FRAMES");
  if(!directory) return;
  char path[512];
  const int length = std::snprintf(path, sizeof(path), "%s/%s.pgm", directory, name);
  assert(length > 0 && (usize) length < sizeof(path));
  FILE* file = std::fopen(path, "wb");
  assert(file);
  std::fputs("P5\n192 64\n255\n", file);
  for(unsigned y = 0; y < 64; ++y)
    for(unsigned x = 0; x < 192; ++x)
      assert(std::fputc(framePixel(frame, x, y) ? 0 : 255, file) != EOF);
  assert(std::fclose(file) == 0);
}

void test_disk_activity_deadline() {
  static_assert(sizeof(disk_activity::Activity)==8,"activity must keep its RAM budget");
  disk_activity::Activity activity;
  assert(activity.indicator(0) == 0);
  activity.note(0);
  assert(activity.indicator(0) == 1);
  assert(activity.indicator(159) == 1);
  assert(activity.indicator(160) == 0);
  assert(activity.indicator(0) == 0); // no flash again one millis() wrap later
  activity.note(150);
  assert(activity.indicator(160) == 2);
  assert(activity.indicator(309) == 2);
  assert(activity.indicator(310) == 0);
  activity.note(UINT32_MAX - 79U);
  assert(activity.indicator(0) != 0);
  assert(activity.indicator(79) != 0);
  assert(activity.indicator(80) == 0);
  activity.note(100);activity.pause();
  assert(activity.indicator(100)==0);
  activity.note(101);activity.pause();activity.note(102);activity.resume();
  assert(activity.indicator(102)==0);
  activity.resume();assert(activity.indicator(102)==0); // No stale replay.
  activity.note(103);assert(activity.indicator(103)!=0);
}

void test_splash_disk_activity_is_quiet() {
  ui_display_test::now=0;ui_display_test::reset();
  MK61Display display;startUi(display);
  display.printUiLine(0,"Splash");
  const Frame before=ui_display_test::frame;
  display.noteDiskActivity(0);display.pollDiskActivity(0);
  assert(ui_display_test::frame!=before);
  {
    disk_activity::Pause quiet(display);
    expectFrame(before); // Pending icon is removed before the first logo.
    display.printUiLine(0,"Startup artwork");
    const Frame splash=ui_display_test::frame;
    for(unsigned t=1;t<400;t+=17) {
      ui_display_test::now=t;display.noteDiskActivity(t);display.pollDiskActivity(t);
      expectFrame(splash);
    }
    { disk_activity::Pause nested(display);display.noteDiskActivity(400); }
    display.pollDiskActivity(400);expectFrame(splash);
#if MK61_ENABLE_USB_SCREEN
    assert(display.enterUsbScreen());
    display.noteDiskActivity(401);display.pollDiskActivity(401);display.flush();
    const auto* pixels=display.usbScreenFramebuffer();
    Frame virtual_splash{};std::memcpy(virtual_splash.data(),pixels,virtual_splash.size());
    display.noteDiskActivity(500);display.pollDiskActivity(500);display.flush();
    assert(!std::memcmp(display.usbScreenFramebuffer(),virtual_splash.data(),virtual_splash.size()));
    display.leaveUsbScreen();
#endif
  }
  ui_display_test::now=600;display.pollDiskActivity(600);
  const Frame after=ui_display_test::frame;
  display.noteDiskActivity(600);display.pollDiskActivity(600);
  expectDiskCorner(after,ui_display_test::frame.data(),2); // Normal I/O restored.
  display.pollDiskActivity(760);expectFrame(after);
  ui_display_test::now=0;
}

void test_disk_catalog_io_is_quiet() {
  ui_display_test::now = 0;
  MK61Display display;
  startUi(display);
  display.printUiLine(0, "File list", 0, '/');
  const Frame original = ui_display_test::frame;
  main_lcd_pointer = &display;
  disk_activity::setFileOperation(false);

  // An arbitrarily long stream of catalog reads must not create activity.
  const unsigned before = ui_display_test::transfers;
  for(unsigned i = 0; i < 20; ++i) {
    ui_display_test::now += 100;
    disk_activity::storageIO();
  }
  expectFrame(original);
  assert(ui_display_test::transfers == before);

  disk_activity::setFileOperation(true);
  disk_activity::storageIO();
  expectDiskCorner(original, ui_display_test::frame.data(), 1);
  // An erase/program busy poll keeps the icon alive during a file operation.
  ui_display_test::now += 160;
  disk_activity::storageIO();
  expectDiskCorner(original, ui_display_test::frame.data(), 2);
  disk_activity::setFileOperation(false);
  ui_display_test::now += 160;
  disk_activity::storageIO();
  expectFrame(original); // directory reads do not extend its lifetime

  // A cached USB sector is still activity even without a C6 file scope.
  disk_activity::note();
  expectDiskCorner(original, ui_display_test::frame.data(), 1);
  ui_display_test::now += 160;
  disk_activity::poll();
  expectFrame(original);

  // Catalog/staging I/O outside a file scope must still advance USB saving.
  display.beginDiskSaving(false);
  const Frame saving = ui_display_test::frame;
  ui_display_test::now += 160;
  disk_activity::storageIO();
  assert(ui_display_test::frame != saving);
  display.endDiskSaving();
  expectFrame(original);
  main_lcd_pointer = nullptr;
  ui_display_test::now = 0;
}

void test_disk_restores_text_clock_and_calculator() {
  for(unsigned renderer = 0; renderer < 3; ++renderer) {
    ui_display_test::now = 0;
    ui_display_test::reset();
    MK61Display display;
    display.begin();
    display.clear();
    if(renderer == 1) {
      display.setUiFont(1, 14);
      display.beginUiText();
      display.printUiLine(0, "WWWWWWWWWWWWWWWWWWWWWWWW");
    } else {
      writeDisplayLine(display, 0, 0, "1234567890ABCDEF");
      if(renderer == 2) display.beginCalculatorFace();
    }
    const u32 clock[] = {0x1555, 0x0AAA, 0x1555, 0x0AAA};
    assert(display.showTopRightOverlay(clock, 13, 4, 1));
    const Frame original = ui_display_test::frame;
    const unsigned before = ui_display_test::transfers;
    display.noteDiskActivity(0);
    display.pollDiskActivity(0);
    expectDiskCorner(original, ui_display_test::frame.data(), 1);
    if(renderer == 2) exportFrame(ui_display_test::frame, "disk-activity");
    assert(ui_display_test::transfers == before + 2);
    assert(!display.deepIdleReady());
    for(unsigned now = 1; now < 160; ++now) display.pollDiskActivity(now);
    assert(ui_display_test::transfers == before + 2);
    display.pollDiskActivity(160);
    expectFrame(original);
    assert(display.deepIdleReady());
    assert(ui_display_test::transfers == before + 4);

    // Capture an independently redrawn result; then perform the same changes
    // behind the disk. Hiding it must restore the new clock and text, not the
    // snapshot from when the disk first appeared.
    auto change = [&](char letter) {
      display.hideTopRightOverlay();
      if(renderer == 1) display.printUiLine(0, letter == 'A' ? "A" : "B", 0, letter);
      else { display.setCursor(15, 0); display.writeCodepoint(letter); }
    };
    change('B');
    const Frame updated = ui_display_test::frame;
    change('A');
    display.noteDiskActivity(160);
    display.pollDiskActivity(160);
    change('B');
    expectDiskCorner(updated, ui_display_test::frame.data(), 2);
    display.pollDiskActivity(320);
    expectFrame(updated);

    display.noteDiskActivity(320);
    display.pollDiskActivity(320);
    display.clear();
    display.pollDiskActivity(480);
    expectFrame(Frame{});
  }
}

void test_disk_fullscreen_and_update_batching() {
  ui_display_test::now = 0;
  ui_display_test::reset();
  MK61Display display;
  display.begin();
  Frame bitmap{};
  for(usize i = 0; i < bitmap.size(); ++i) bitmap[i] = (u8) (i * 19U + 7U);
  assert(display.beginFullscreenBitmap());
  assert(display.showFullscreenBitmap(bitmap.data(), bitmap.size()));
  display.noteDiskActivity(0);
  display.pollDiskActivity(0);
  expectDiskCorner(bitmap, ui_display_test::frame.data(), 1);
  // A different owner frame can arrive while the icon is still on screen.
  for(u8& byte : bitmap) byte ^= 0xFF;
  assert(display.showFullscreenBitmap(bitmap.data(), bitmap.size()));
  expectDiskCorner(bitmap, ui_display_test::frame.data(), 1);
  display.pollDiskActivity(160);
  expectFrame(bitmap);
  display.endFullscreenBitmap();
  display.clear();

  const unsigned before = ui_display_test::transfers;
  display.beginUpdate();
  display.noteDiskActivity(160);
  display.pollDiskActivity(160);
  assert(ui_display_test::transfers == before);
  display.endUpdate();
  display.pollDiskActivity(160);
  expectDiskCorner(Frame{}, ui_display_test::frame.data(), 2);
  display.pollDiskActivity(320);
  expectFrame(Frame{});
}

void test_disk_saving_animation() {
  for(bool russian : {false, true}) {
    ui_display_test::now = 0;
    MK61Display display;
    startUi(display);
    display.printUiLine(0, "USB Disk");
    const Frame original = ui_display_test::frame;
    const unsigned before = ui_display_test::transfers;
    display.beginDiskSaving(russian);
    const Frame first = ui_display_test::frame;
    assert(first != original && !display.deepIdleReady());
    assert(ui_display_test::transfers == before + 8);
    display.beginDiskSaving(russian); // ESC after host eject: do not restart
    display.flush();
    display.pollDiskActivity(159);
    assert(ui_display_test::transfers == before + 8);
    ui_display_test::now = 160;
    display.pollDiskActivity(160);
    const Frame second = ui_display_test::frame;
    if(russian) {
      exportFrame(first, "disk-saving-0");
      exportFrame(second, "disk-saving-1");
    }
    assert(second != first);
    // Only the transfer/chip area moves. The title, rule and footer stay put.
    for(unsigned i = 0; i < first.size(); ++i) {
      if(i / 192U < 2 || i / 192U >= 6) assert(first[i] == second[i]);
    }
    assert(ui_display_test::transfers == before + 12);
    display.flush();
    assert(ui_display_test::transfers == before + 12);
    display.endDiskSaving();
    expectFrame(original);
    assert(display.deepIdleReady());
    const unsigned ended = ui_display_test::transfers;
    display.endDiskSaving(); // same cleanup after a failed commit
    assert(ui_display_test::transfers == ended);
  }
  ui_display_test::now = 0;
}

#if MK61_SCREEN_BUFFER_LOAN && !MK61_ENABLE_USB_SCREEN
void test_physical_page_loan() {
  MK61Display display; startUi(display);
  display.printUiLine(0,"Page loan");
  const Frame before=ui_display_test::frame;
  DisplayBufferLoan loan, other;
  assert(!loan.acquire(display,193) && loan.acquire(display,192));
  std::memset(loan.data(),0xA5,192);
  assert(!other.acquire(display,1) && !display.deepIdleReady());
  display.printUiLine(1,"Deferred draw");
  display.blinkOn(); ui_display_test::now+=500; display.flush();
  expectFrame(before);
  for(unsigned i=0;i<192;++i) assert(loan.data()[i]==0xA5);
  loan.reset();
  assert(ui_display_test::frame!=before);
  assert(other.acquire(display,32)); other.reset();
  ui_display_test::now=0;
}
#endif
#if MK61_ENABLE_USB_SCREEN
#if MK61_SCREEN_BUFFER_LOAN
void test_screen_buffer_loan() {
  MK61Display display;
  startUi(display);
  display.printUiLine(0,"Loan keeps screen");
  DisplayBufferLoan loan, other;
  assert(!loan.acquire(display,0) && !loan.acquire(display,1345));
  assert(loan.acquire(display,1344));
#if MK61_SCOPED_RESIDENT_BUFFERS
  assert(loan.data() && display.usbScreenFramebuffer()==nullptr);
#else
  assert(loan.data()==display.usbScreenFramebuffer()+192);
#endif
  std::memset(loan.data(),0xA5,1344);
  assert(!other.acquire(display,1));
  const u32 revision=display.displayModeRevision();
  assert(!display.enterUsbScreen() && !display.usbScreenActive());
  assert(display.displayModeRevision()==revision);
  display.printUiLine(1,"Physical still draws");
  display.blinkOn(); ui_display_test::now+=500; display.flush();
  for(unsigned i=0;i<1344;++i) assert(loan.data()[i]==0xA5);
  loan.reset();
  assert(display.enterUsbScreen());
  assert(!other.acquire(display,1));
  display.leaveUsbScreen();
  { DisplayBufferLoan scoped; assert(scoped.acquire(display,256)); }
  assert(other.acquire(display,256)); other.reset();
  ui_display_test::now=0;
}
#endif
void test_disk_usb_display_integration() {
  ui_display_test::now = 0;
  MK61Display display;
  startUi(display);
  display.printUiLine(0, "USB screen", 0, 'X');
  const Frame physical = ui_display_test::frame;
  assert(display.enterUsbScreen());
  main_lcd_pointer = &display;
  disk_activity::setFileOperation(false);
  disk_activity::storageIO();
  assert(std::memcmp(physical.data(), display.usbScreenFramebuffer(), physical.size()) == 0);
  disk_activity::setFileOperation(true);
  disk_activity::storageIO();
  expectDiskCorner(physical, display.usbScreenFramebuffer(), 1);
  expectFrame(physical); // no SPI display writes while USB owns the screen
  disk_activity::setFileOperation(false);
  ui_display_test::now = 160;
  disk_activity::storageIO();
  assert(std::memcmp(physical.data(), display.usbScreenFramebuffer(), physical.size()) == 0);
  display.leaveUsbScreen();
  main_lcd_pointer = nullptr;
  ui_display_test::now = 0;
}

#if MK61_SCOPED_RESIDENT_BUFFERS
void test_scoped_frame_coexists_and_releases() {
  using namespace shared_memory;
  MK61Display display; startUi(display);
  const usize total=capacity(Arena::OVERLAY);
  assert(display.usbScreenFramebuffer()==nullptr);
  display.printUiLine(0,"Allocation failure");
  const Frame physical=ui_display_test::frame;
  const u32 revision=display.displayModeRevision();
  {
    Lease full(Arena::OVERLAY,Owner::VFAT_STAGE,total);
    assert(full.ok()); std::memset(full.data(),0x91,full.size());
    assert(!display.enterUsbScreen() && !display.usbScreenActive());
    assert(display.usbScreenFramebuffer()==nullptr && display.displayModeRevision()==revision);
    expectFrame(physical);
    for(usize i=0;i<full.size();++i) assert(full.data()[i]==0x91);
    assert(validate_invariants());
  }
  for(unsigned order=0;order<2;++order) {
    Lease app(Arena::APP,Owner::LOADABLE_MODULE,APP_MAX_SIZE);
    LifetimeBuffer m61;
    assert(app.ok() && m61.acquire(Owner::M61_RUNTIME,2100));
    auto* const address=app.data();std::memset(address,0x42,app.size());
    assert(display.enterUsbScreen() && display.usbScreenFramebuffer());
    Frame before;std::memcpy(before.data(),display.usbScreenFramebuffer(),before.size());
    if(order==0)m61.reset();else app.reset();
    assert(std::memcmp(before.data(),display.usbScreenFramebuffer(),before.size())==0);
    assert(validate_invariants());display.leaveUsbScreen();
    assert(display.usbScreenFramebuffer()==nullptr);
    if(app.ok()) {
      assert(app.data()==address);
      for(usize i=0;i<app.size();++i)assert(address[i]==0x42);
      app.reset();
    }
    m61.reset();assert(capacity(Arena::OVERLAY)==total && validate_invariants());
  }
  for(unsigned cycle=0;cycle<100;++cycle) {
    assert(display.enterUsbScreen() && display.usbScreenFramebuffer());
    display.leaveUsbScreen();
    assert(display.usbScreenFramebuffer()==nullptr);
    assert(capacity(Arena::OVERLAY)==total && validate_invariants());
  }
}
#endif

void test_usb_waits_for_physical_display_ack() {
  MK61Display display;
  startUi(display);

  // A failed AE must neither publish USB Screen as active nor poison the
  // logical physical-screen state. A later ATTACH can retry cleanly.
  ui_display_test::sleep_failures_remaining = 1;
  display.printUiLine(0,"Failed attach keeps text");
  const Frame before_attach=ui_display_test::frame;
#if MK61_SCOPED_RESIDENT_BUFFERS
  const usize before_free=shared_memory::capacity(shared_memory::Arena::OVERLAY);
#endif
  const u8 before_cols=display.cols(), before_rows=display.rows();
  const u8 before_x=display.cursorX(), before_y=display.cursorY();
  assert(!display.enterUsbScreen());
  assert(!display.usbScreenActive());
#if MK61_SCOPED_RESIDENT_BUFFERS
  assert(display.usbScreenFramebuffer()==nullptr);
  assert(shared_memory::capacity(shared_memory::Arena::OVERLAY)==before_free);
#endif
  assert(!ui_display_test::sleeping);
  assert(ui_display_test::sleep_calls == 1);
  assert(display.deepIdleReady());
  display.flush(); expectFrame(before_attach);
  assert(display.cols()==before_cols && display.rows()==before_rows);
  assert(display.cursorX()==before_x && display.cursorY()==before_y);

  assert(display.enterUsbScreen());
  assert(display.usbScreenActive());
  assert(ui_display_test::sleeping);
  assert(ui_display_test::sleep_calls == 2);

  // AF is also acknowledged. If the first wake attempt fails, leave the
  // restored frame dirty and retry from the next regular display flush.
  ui_display_test::sleep_failures_remaining = 2;
  display.leaveUsbScreen();
  assert(!display.usbScreenActive());
  assert(ui_display_test::sleeping);
  assert(ui_display_test::sleep_calls == 4);
  display.flush();
  assert(!ui_display_test::sleeping);
  assert(ui_display_test::sleep_calls == 5);
  assert(display.deepIdleReady());
}

void test_usb_return_to_ui_geometry() {
  MK61Display display;
  startUi(display);
  const auto calculator = display.textProfile();
  display.printUiLine(0, "ABCD");
  Frame expected{};
  static constexpr u16 text[] = {'A', 'B', 'C', 'D'};
  referenceText(expected, display.uiFontFace(), text, 0);
  assert(display.enterUsbScreen());
  assert(display.usbScreenActive() && display.uiTextActive());
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  assert(!display.deepIdleReady());
  display.printUiLine(0, "Wiii");
  expected.fill(0);
  static constexpr u16 narrow[] = {'W', 'i', 'i', 'i'};
  referenceText(expected, display.uiFontFace(), narrow, 0);
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.clear();
  display.writeCodepoint('5');
  display.leaveUsbScreen();
  assert(!display.usbScreenActive() && display.uiTextActive());
  assert(display.rows() == 4);
  assert(sameProfile(display.textProfile(), calculator));
  display.printUiLine(0, "ABCD");
  expected.fill(0);
  referenceText(expected, display.uiFontFace(), text, 0);
  expectFrame(expected);
}

void test_repeated_usb_handoff_with_wide_ui_redraw() {
  MK61Display display;
  startUi(display, 5, 5);
  const auto redraw = [&](u8 value) {
    display.clear();
    display.setCursor(0, 0);
    display.writeCodepoint(0x0411);
    display.setCursor(46, 9);
    display.writeCodepoint('Z');
    display.setCursor(20, 2);
    display.writeCodepoint(value);
    display.flush();
  };
  redraw('A');
  assert(display.cols() == 47 && display.rows() == 10);

  for(u8 cycle = 0; cycle < 12; ++cycle) {
    const Frame before = ui_display_test::frame;
    assert(display.enterUsbScreen());
    assert(std::memcmp(before.data(), display.usbScreenFramebuffer(),
                       before.size()) == 0);
    display.setCursor(20, 2);
    display.writeCodepoint('B' + cycle);
    display.flush();
    Frame updated{};
    std::memcpy(updated.data(), display.usbScreenFramebuffer(), updated.size());
    expectFrame(before); // USB writes must not reach the sleeping panel.
    const u32 revision = display.displayModeRevision();
    display.leaveUsbScreen();
    display.flush();
    assert(display.cols() == 47 && display.rows() == 10);
    assert(display.displayModeRevision() == revision + 1);
    expectFrame(Frame{}); // UI owners redraw on a new display-mode epoch.
    redraw('B' + cycle);
    expectFrame(updated);
  }
}

void test_usb_classic_10x16_parity() {
  MK61Display display;
  startUi(display, 4, 16);
  display.printUiLine(0, "Classic");
  Frame expected{};
  int pen = 0;
  for(const char* text = "Classic"; *text; ++text) {
    referenceClassic10x16(expected, (u8) *text, pen, 0);
    pen += 12;
  }
  expectFrame(expected);
  assert(display.enterUsbScreen());
  assert(display.usbScreenActive() && display.uiTextActive());
  assert(display.rows() == 4 && display.cols() == 16);
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.printUiLine(1, "Settings", '>');
  referenceClassic10x16(expected, '>', 0, 1);
  pen = 12;
  for(const char* text = "Settings"; *text; ++text) {
    referenceClassic10x16(expected, (u8) *text, pen, 1);
    pen += 12;
  }
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.leaveUsbScreen();
  assert(display.uiTextActive() && display.uiFontClassic10x16());
  display.printUiLine(0, "Classic");
  display.printUiLine(1, "Settings", '>');
  expectFrame(expected);
}

void test_usb_compact_3x5_parity() {
  MK61Display display;
  startUi(display, 5, 5);
  display.printUiLine(0, "Compact");
  Frame expected{};
  int pen = 2;
  for(const char* text = "Compact"; *text; ++text) {
    referenceCompact3x5(expected, (u8) *text, pen, 0);
    pen += 4;
  }
  expectFrame(expected);
  assert(display.enterUsbScreen());
  assert(display.usbScreenActive() && display.uiTextActive());
  assert(display.rows() == 10 && display.cols() == 47);
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.printUiLine(1, "Settings", '>');
  referenceCompact3x5(expected, '>', 2, 1);
  pen = 14;
  for(const char* text = "Settings"; *text; ++text) {
    referenceCompact3x5(expected, (u8) *text, pen, 1);
    pen += 4;
  }
  assert(std::memcmp(display.usbScreenFramebuffer(), expected.data(),
                     expected.size()) == 0);
  display.leaveUsbScreen();
  assert(display.uiTextActive() && display.uiFontCompact3x5());
  display.printUiLine(0, "Compact");
  display.printUiLine(1, "Settings", '>');
  expectFrame(expected);
}

void test_usb_calculator_to_runtime_font_switches_renderer() {
  u8 font[28];
  makeExternalRuntimeFont(font);
  u8 prepared[prepared_font::MAX_IMAGE_SIZE] = {};
  const usize prepared_size = prepareFont(font, prepared, sizeof(prepared));
  u8 bulk[prepared_font::MAX_IMAGE_SIZE] = {};
  ui_display_test::bulk_bytes = bulk;
  ui_display_test::bulk_size = sizeof(bulk);

  MK61Display display;
  ui_display_test::reset();
  display.begin();
  display.clear();
  display.setCursor(0, 1);
  display.writeCodepoint('5');
  display.beginCalculatorFace();
  assert(display.enterUsbScreen());
  assert(display.usbScreenActive() && display.calculatorFaceActive());

  // This is the exact High Noon transition: LOADFONT installs a 3x5 runtime
  // face while USB Screen currently mirrors the fixed calculator renderer.
  assert(display.installPreparedUiFont(prepared, (u16) prepared_size, 0));
  display.setUiFont(3, 12);
  display.beginUiText();
  assert(!display.calculatorFaceActive());
  assert(display.rows() == 10 && display.cols() == 47);
  display.clear();
  display.setCursor(0, 0);
  display.writeCodepoint('A');

  const u8* frame = display.usbScreenFramebuffer();
  assert(frame != nullptr);
  bool first_glyph_visible = false;
  for(u8 y = 2; y < 7; ++y) {
    for(u8 x = 2; x < 5; ++x) {
      first_glyph_visible = first_glyph_visible ||
          (frame[(usize) (y / 8U) * 192U + x] & (u8) (1U << (y & 7U)));
    }
  }
  assert(first_glyph_visible);

  display.leaveUsbScreen();
  display.clearExternalUiFont();
  ui_display_test::bulk_bytes = nullptr;
  ui_display_test::bulk_size = 0;
}
#endif
}

int main() {
  static_assert(sizeof(text_screen::Grid) <= 1500,
                "UI must keep one bounded 64x10 grid");
  allocation_forbidden = true;
  test_basic_text_bitmap();
  test_profile_and_scope();
  test_localized_message_selects_ui_renderer();
  test_preview_of_same_calculator_profile();
  test_live_ui_font_sample();
  test_mono_ui_is_fixed_and_independent();
  test_classic_ui_is_exact_2x_builtin();
  test_compact_ui_uses_builtin_3x5();
  test_segment_source_and_scaled_pixels();
  test_fixed_calculator_face();
  test_calculator_face_after_fullscreen_bitmap();
  test_classic_calculator_font();
  test_invalid_custom_slot_uses_ui_fallback();
  test_external_calculator_font_is_isolated_from_ui();
  test_external_ui_font_layout_fallback_and_lifetime();
  test_runtime_font_uses_full_47_by_10_grid();
  test_runtime_font_columns_follow_advance();
  test_runtime_proportional_font_keeps_nominal_columns();
  test_mixed_text_and_page_parity();
  test_m8_ui_text_metrics_and_pixels_agree();
  test_all_private_m8_symbols_in_pixel_ui();
  test_short_replacement_and_gutters();
  test_ellipsis_and_invalid_m8();
  test_cursor_and_stop_redraw();
  test_cursor_blinks_on_trailing_ui_marker();
  test_partial_page_overlay_restoration();
  test_disk_activity_deadline();
  test_splash_disk_activity_is_quiet();
  test_disk_catalog_io_is_quiet();
  test_disk_restores_text_clock_and_calculator();
  test_disk_fullscreen_and_update_batching();
  test_disk_saving_animation();
#if MK61_SCREEN_BUFFER_LOAN && !MK61_ENABLE_USB_SCREEN
  test_physical_page_loan();
#endif
#if MK61_ENABLE_USB_SCREEN
#if MK61_SCREEN_BUFFER_LOAN
  test_screen_buffer_loan();
#endif
  test_disk_usb_display_integration();
#if MK61_SCOPED_RESIDENT_BUFFERS
  test_scoped_frame_coexists_and_releases();
#endif
  test_usb_waits_for_physical_display_ack();
  test_usb_return_to_ui_geometry();
  test_repeated_usb_handoff_with_wide_ui_redraw();
  test_usb_classic_10x16_parity();
  test_usb_compact_3x5_parity();
  test_usb_calculator_to_runtime_font_switches_renderer();
#endif
  allocation_forbidden = false;
  std::puts("ui_display_self_test: ok");
}
