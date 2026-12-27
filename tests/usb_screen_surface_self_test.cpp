#include "usb_screen_surface.hpp"

#if MK61_SHARED_SCREEN_GRID
#define TEST_SURFACE(name, pixels) \
  text_screen::Grid name##_grid; usb_screen::Surface name(pixels, name##_grid)
#else
#define TEST_SURFACE(name, pixels) usb_screen::Surface name(pixels)
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>

static unsigned input_service_calls;
void storage_io_process() { ++input_service_calls; }

namespace {

static bool pixel(const usb_screen::Surface& surface, u16 x, u8 y) {
  assert(x < usb_screen::WIDTH && y < usb_screen::HEIGHT);
  const u8 value = surface.framebuffer()[
    (usize) (y / usb_screen::PAGE_HEIGHT) * usb_screen::WIDTH + x];
  return (value & ((u8) 1U << (y & 7))) != 0;
}

static usize ink(const usb_screen::Surface& surface) {
  usize count = 0;
  for(u8 y = 0; y < usb_screen::HEIGHT; y++) {
    for(u16 x = 0; x < usb_screen::WIDTH; x++) {
      if(pixel(surface, x, y)) count++;
    }
  }
  return count;
}

#if MK61_PROPORTIONAL_UI_FONTS
static void test_ui_layout_envelope_and_lines() {
  u8 framebuffer[usb_screen::FRAME_BYTES]={};TEST_SURFACE(surface,framebuffer);
  surface.begin();
  const ui_font::Face face{ui_font::Family::PIXEL,ui_font::Size::PX16};
  assert(surface.setUiTextLayout({3,10,17,2},64));
  surface.setUiTextStyle(true,true,false,false,face);
  assert(surface.rows()==3 && surface.textProfile().glyph_height==17);
  assert(!surface.setUiTextLayout({4,10,17,2},64) && surface.rows()==3);
  surface.printUiLine(0,"A");surface.flush(0);
  const auto glyph=ui_font::glyph(face,'A');
  assert(surface.measureUiText("A",1)==glyph.advance && surface.uiTextWidth()==188);
  for(u8 y=0;y<64;++y) for(u16 x=0;x<192;++x) {
    const int gx=(int)x-2-glyph.bearing_x,gy=(int)y-4-14+glyph.bearing_y;
    const bool expected=gx>=0 && gx<glyph.width && gy>=0 && gy<glyph.height &&
        font_glyph::pixel(glyph,(u8)gx,(u8)gy);
    assert(pixel(surface,x,y)==expected);
  }
  char long_line[180];memset(long_line,'A',sizeof(long_line)-1);long_line[179]=0;
  surface.printUiLine(2,long_line,'>',0x2193);surface.flush(1);
  u16 value=0;bool custom=false;
  assert(surface.readCell(0,2,value,custom) && value=='>' && !custom);
  assert(surface.readCell(surface.cols()-1,2,value,custom) && value==0x2193);
  bool ellipsis=false;for(u8 x=1;x<surface.cols()-1;++x) {
    assert(surface.readCell(x,2,value,custom));ellipsis|=value==0x2026;
  }
  assert(ellipsis);
}
static void putLe16(u8* target, u16 value) {
  target[0] = (u8) value;
  target[1] = (u8) (value >> 8);
}

static prepared_font::Face narrowFont(u8 (&data)[27]) {
  memset(data, 0, sizeof(data));
  memcpy(data, "PFK2", 4);
  data[4] = prepared_font::FLAG_MONOSPACED;
  data[5] = 3;
  data[6] = 5;
  data[7] = 4;
  data[8] = 1;
  data[9] = 1;
  putLe16(data + 10, 1);
  putLe16(data + 12, 22);
  putLe16(data + 14, 22);
  putLe16(data + 16, sizeof(data));
  data[20] = 'A';
  data[21] = 0;
  data[22] = 0x40;
  data[23] = 0xA0;
  data[24] = 0xE0;
  data[25] = 0xA0;
  data[26] = 0xA0;
  putLe16(data + prepared_font::CRC_OFFSET,
          prepared_font::checksum(data, sizeof(data)));
  prepared_font::Face face;
  assert(face.open(data, sizeof(data)));
  return face;
}
#endif

static void test_profiles(void) {
  const usb_screen::TextProfile huge =
    usb_screen::normalizeProfile({255, 255, 255, 255});
  assert(huge.rows == 10);
  assert(huge.glyph_width == 10);
  assert(huge.glyph_height == 6);
  assert(huge.line_gap == 0);

  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin(usb_screen::profile5x8());
  surface.flush(0);
  assert(surface.active());
  assert(surface.rows() == 6);
  assert(surface.revision() >= 2);
  assert(ink(surface) == 0);

  surface.setTextProfile(usb_screen::profile3x5());
  surface.flush(1);
  assert(surface.rows() == 10);
}

static void test_text_unicode_and_cursor(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin();
  surface.setCursor(0, 0);
  surface.writeByte('A');
  surface.writeCodepoint(0x0411); // Кириллическая «Б».
  surface.flush(0);
  assert(ink(surface) > 10);
  assert(pixel(surface, 5, 0) || pixel(surface, 6, 0) ||
         pixel(surface, 7, 0));

  const u32 before = surface.revision();
  surface.setCursor(2, 0);
  surface.cursorOn();
  assert(surface.cursorX() == 2 && surface.cursorY() == 0);
  assert(surface.cursorUnderline());
  assert(!surface.cursorBlink());
  surface.flush(1);
  assert(surface.revision() > before);
  bool underline = false;
  for(u16 x = 24; x < 36; x++) underline = underline || pixel(surface, x, 7);
  assert(underline);

  surface.blinkOn(10);
  assert(surface.cursorBlink());
  surface.flush(10);
  const u32 blink_before = surface.revision();
  surface.flush(510);
  assert(surface.revision() > blink_before);
}

#if MK61_PROPORTIONAL_UI_FONTS
static void test_wide_external_font_layout(void) {
  u8 font_data[27] = {};
  prepared_font::Face font = narrowFont(font_data);
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin(usb_screen::profile3x5());
  surface.setFont(&font);
  surface.setTextLayout(usb_screen::profile3x5(), 40);
  assert(surface.cols() == 40);
  assert(surface.rows() == 10);
  surface.setCursor(39, 0);
  surface.writeByte('A');
  surface.flush(0);
  bool last_cell_visible = false;
  for(u16 x = 158; x <= 160; ++x) {
    for(u8 y = 2; y <= 6; ++y) {
      last_cell_visible = last_cell_visible || pixel(surface, x, y);
    }
  }
  assert(last_cell_visible);
  assert(!pixel(surface, 191, 0));
}
#endif

static void test_custom_glyph(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin();
  const u8 checker[8] = {
    0x15, 0x0A, 0x15, 0x0A, 0x15, 0x0A, 0x15, 0x0A,
  };
  surface.createChar(3, checker);
  surface.writeByte(3);
  surface.flush(0);
  u16 cell = 0;
  bool custom = false;
  assert(surface.readCell(0, 0, cell, custom));
  assert(cell == 3 && custom);
  u8 copied[8] = {};
  assert(surface.copyCustomChar(3, copied));
  assert(memcmp(copied, checker, sizeof(copied)) == 0);
  assert(ink(surface) == 20);
}

static void test_backend_switch_seed_and_session_reset(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  const u8 checker[8] = {
    0x15, 0x0A, 0x15, 0x0A, 0x15, 0x0A, 0x15, 0x0A,
  };

  surface.begin();
  surface.createChar(5, checker);
  surface.end();
  surface.begin();
  u8 copied[8] = {};
  assert(!surface.copyCustomChar(5, copied));

  text_screen::Grid source;
  source.reset(6);
  source.setCursor(0, 0);
  source.writeCodepoint('A');
  source.writeByte(3);
  source.setCursor(4, 2);
  u8 custom_glyphs[usb_screen::Surface::CUSTOM_GLYPHS][8] = {};
  bool custom_valid[usb_screen::Surface::CUSTOM_GLYPHS] = {};
  memcpy(custom_glyphs[3], checker, sizeof(checker));
  custom_valid[3] = true;

  surface.seedText(source, custom_glyphs, custom_valid, true, true, 100);
  surface.flush(100);
  u16 value = 0;
  bool custom = false;
  assert(surface.readCell(0, 0, value, custom));
  assert(value == 'A' && !custom);
  assert(surface.readCell(1, 0, value, custom));
  assert(value == 3 && custom);
  assert(surface.copyCustomChar(3, copied));
  assert(memcmp(copied, checker, sizeof(copied)) == 0);
  assert(surface.cursorX() == 4 && surface.cursorY() == 2);
  assert(surface.cursorUnderline());
  assert(surface.cursorBlink());
  assert(ink(surface) > 20);
}

static void test_fullscreen_and_overlay(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin();
  u8 bitmap[usb_screen::FRAME_BYTES] = {};
  bitmap[0] = 0x81;
  bitmap[usb_screen::WIDTH * 7 + 191] = 0x80;
  assert(surface.beginFullscreenBitmap());
  assert(surface.showFullscreenBitmap(bitmap, sizeof(bitmap)));
  assert(pixel(surface, 0, 0));
  assert(pixel(surface, 0, 7));
  assert(pixel(surface, 191, 63));
  surface.endFullscreenBitmap();
  surface.flush(1);
  assert(!pixel(surface, 191, 63));

  const u32 overlay[2] = {0b101, 0b010};
  assert(surface.showTopRightOverlay(overlay, 3, 2, 1));
  surface.flush(2);
  assert(pixel(surface, 188, 1));
  assert(!pixel(surface, 189, 1));
  assert(pixel(surface, 190, 1));
  assert(pixel(surface, 189, 2));
  u32 copied_overlay[usb_screen::Surface::OVERLAY_MAX_HEIGHT] = {};
  u8 copied_width = 0;
  u8 copied_height = 0;
  u8 copied_border = 0;
  assert(surface.copyTopRightOverlay(copied_overlay, copied_width,
                                     copied_height, copied_border));
  assert(copied_width == 3 && copied_height == 2 && copied_border == 1);
  assert(copied_overlay[0] == overlay[0] &&
         copied_overlay[1] == overlay[1]);

  // Clearing/redrawing the calculator text surface must not erase the
  // independently-owned clock overlay.  This is also how the physical
  // UC1609 backend behaves during the redraw that follows USB ATTACH.
  surface.clear();
  surface.flush(3);
  assert(surface.copyTopRightOverlay(copied_overlay, copied_width,
                                     copied_height, copied_border));
  assert(copied_width == 3 && copied_height == 2 && copied_border == 1);
  assert(copied_overlay[0] == overlay[0] &&
         copied_overlay[1] == overlay[1]);
  assert(pixel(surface, 188, 1));
  assert(!pixel(surface, 189, 1));
  assert(pixel(surface, 190, 1));
  assert(pixel(surface, 189, 2));

  surface.hideTopRightOverlay();
  assert(!surface.copyTopRightOverlay(copied_overlay, copied_width,
                                      copied_height, copied_border));
  assert(copied_width == 0 && copied_height == 0 && copied_border == 0);
  surface.flush(4);
  assert(!pixel(surface, 188, 1));
}

static void test_update_batching(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin();
  surface.flush(0);
  const u32 before = surface.revision();
  surface.beginUpdate();
  surface.writeByte('1');
  surface.writeByte('2');
  surface.flush(1);
  assert(surface.revision() == before);
  surface.endUpdate();
  surface.flush(2);
  assert(surface.revision() == before + 1);
}

static void test_noop_updates_do_not_render(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin();
  surface.flush(0);

  u32 revision = surface.revision();
  surface.setCursor(0, 0);
  surface.writeByte(' ');
  surface.flush(1);
  assert(surface.revision() == revision);

  surface.setCursor(0, 0);
  surface.writeByte('A');
  surface.flush(2);
  revision = surface.revision();
  surface.setCursor(0, 0);
  surface.writeByte('A');
  surface.flush(3);
  assert(surface.revision() == revision);

  const u8 glyph[8] = {0x1F, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1F};
  surface.createChar(2, glyph); // Пока слот не выведен, кадр не меняется.
  surface.flush(4);
  assert(surface.revision() == revision);
  surface.createChar(2, glyph);
  surface.flush(5);
  assert(surface.revision() == revision);
  surface.clearCustomChar(2);
  surface.flush(6);
  assert(surface.revision() == revision);
  surface.clearCustomChar(2);
  surface.flush(7);
  assert(surface.revision() == revision);

  const u32 overlay[2] = {0b101, 0b010};
  assert(surface.showTopRightOverlay(overlay, 3, 2, 1));
  surface.flush(8);
  revision = surface.revision();
  assert(surface.showTopRightOverlay(overlay, 3, 2, 1));
  surface.flush(9);
  assert(surface.revision() == revision);
}

static void test_disk_activity_overlay(void) {
  u8 framebuffer[usb_screen::FRAME_BYTES] = {};
  u8 reference[usb_screen::FRAME_BYTES] = {};
  TEST_SURFACE(surface, framebuffer);
  surface.begin();
  surface.setCursor(15, 0);
  surface.writeByte('W');
  const u32 clock[] = {0x1555, 0x0AAA, 0x1555, 0x0AAA};
  assert(surface.showTopRightOverlay(clock, 13, 4, 1));
  surface.flush(0);
  memcpy(reference, framebuffer, sizeof(reference));
  const u32 before = surface.revision();
  surface.setDiskActivity(1);
  assert(surface.revision() == before + 1);
  assert(memcmp(reference, framebuffer, sizeof(reference)) != 0);
  for(unsigned i = 0; i < sizeof(reference); ++i) {
    if(i / 192U >= 2 || i % 192U < 176) assert(reference[i] == framebuffer[i]);
  }
  surface.setDiskActivity(1);
  surface.flush(10);
  assert(surface.revision() == before + 1);
  surface.setDiskActivity(2);
  assert(pixel(surface, 190, 10) && pixel(surface, 191, 11));
  surface.setDiskActivity(0);
  assert(memcmp(reference, framebuffer, sizeof(reference)) == 0);

  // Redraw another clock/text owner underneath a visible icon.
  surface.hideTopRightOverlay();
  surface.flush(20);
  memcpy(reference, framebuffer, sizeof(reference));
  assert(surface.showTopRightOverlay(clock, 13, 4, 1));
  surface.flush(20);
  surface.setDiskActivity(1);
  surface.hideTopRightOverlay();
  surface.flush(30);
  assert(memcmp(reference, framebuffer, sizeof(reference)) != 0);
  surface.setDiskActivity(0);
  assert(memcmp(reference, framebuffer, sizeof(reference)) == 0);

  // Fullscreen owners do not use the text damage map at all.
  for(unsigned i = 0; i < sizeof(reference); ++i) reference[i] = (u8) (i * 19U + 7U);
  assert(surface.beginFullscreenBitmap());
  assert(surface.showFullscreenBitmap(reference, sizeof(reference)));
  surface.setDiskActivity(1);
  u32 revision = surface.revision();
  assert(surface.showFullscreenBitmap(reference, sizeof(reference)));
  assert(surface.revision() == revision); // no spurious frame for an unchanged bitmap
  assert(memcmp(reference, framebuffer, sizeof(reference)) != 0);
  for(u8& byte : reference) byte ^= 0xFF;
  assert(surface.showFullscreenBitmap(reference, sizeof(reference)));
  assert(surface.revision() == revision + 1);
  surface.setDiskActivity(0);
  assert(memcmp(reference, framebuffer, sizeof(reference)) == 0);
  surface.endFullscreenBitmap();
  surface.clear();
  surface.flush(40);
  assert(ink(surface) == 0);

  revision = surface.revision();
  surface.beginUpdate();
  surface.setDiskActivity(1);
  assert(surface.revision() == revision);
  surface.endUpdate();
  surface.setDiskActivity(1);
  assert(ink(surface) > 0);
  surface.end();
  surface.begin();
  surface.flush(50);
  assert(ink(surface) == 0); // no stale indicator on the next USB session
}

static void test_row_damage_matches_full_raster() {
  // The reference always takes the historical full-frame path. Include
  // cursor/overlay ownership, geometry, custom glyphs and batched writes.
#if MK61_PROPORTIONAL_UI_FONTS
  constexpr unsigned styles=6;
#else
  constexpr unsigned styles=1;
#endif
  for(usb_screen::TextProfile profile:{usb_screen::profile5x8(),
      usb_screen::profile3x5(),usb_screen::TextProfile{9,7,7,0}})
      for(unsigned style=0;style<styles;++style) {
    u8 actual_pixels[usb_screen::FRAME_BYTES],reference_pixels[usb_screen::FRAME_BYTES];
    memset(actual_pixels,0x5A,sizeof(actual_pixels));
    memset(reference_pixels,0xA5,sizeof(reference_pixels));
    TEST_SURFACE(actual,actual_pixels);TEST_SURFACE(reference,reference_pixels);
    actual.begin(profile);reference.begin(profile);
#if MK61_PROPORTIONAL_UI_FONTS
    actual.setTextLayout(profile,26);reference.setTextLayout(profile,26);
    u8 font_data[27]={};auto font=narrowFont(font_data);
    const ui_font::Face face={ui_font::Family::PIXEL,ui_font::Size::PX14};
    actual.setUiTextStyle(style!=0,style>1,style==3,style==4,face);
    reference.setUiTextStyle(style!=0,style>1,style==3,style==4,face);
    if(style==5){actual.setFont(&font);reference.setFont(&font);}
#endif
    u32 random=0x61F411U,now=0;
    auto next=[&](){random^=random<<13;random^=random>>17;random^=random<<5;return random;};
    for(unsigned n=0;n<768;++n) {
      const u32 a=next(),b=next();const u8 x=(u8)(a%actual.cols()),y=(u8)(b%actual.rows());
      switch(n%16) {
        case 0:actual.setCursor(x,y);reference.setCursor(x,y);break;
        case 1:actual.writeCodepoint((u16)(0x410+a%32));reference.writeCodepoint((u16)(0x410+a%32));break;
        case 2:actual.writeByte((u8)('A'+a%26));reference.writeByte((u8)('A'+a%26));break;
        case 3:{u8 glyph[8];for(u8& row:glyph)row=(u8)(next()&31);
          actual.createChar((u8)(a%8),glyph);reference.createChar((u8)(a%8),glyph);break;}
        case 4:actual.writeByte((u8)(a%8));reference.writeByte((u8)(a%8));break;
        case 5:actual.clearCustomChar((u8)(a%8));reference.clearCustomChar((u8)(a%8));break;
        case 6:if(a&1){actual.cursorOn();reference.cursorOn();}else{actual.cursorOff();reference.cursorOff();}break;
        case 7:if(a&1){actual.blinkOn(now);reference.blinkOn(now);}else{actual.blinkOff();reference.blinkOff();}break;
        case 8:{u32 rows[13];for(unsigned k=0;k<13;++k)rows[k]=k&1?a:b;
          assert(actual.showTopRightOverlay(rows,13,13,1));
          assert(reference.showTopRightOverlay(rows,13,13,1));break;}
        case 9:actual.hideTopRightOverlay();reference.hideTopRightOverlay();break;
        case 10:actual.setDiskActivity((u8)(a%3));reference.setDiskActivity((u8)(a%3));break;
        case 11:actual.beginUpdate();reference.beginUpdate();
          actual.writeByte('X');reference.writeByte('X');
          actual.flush(now);reference.flush(now);
          assert(memcmp(actual_pixels,reference_pixels,sizeof(actual_pixels))==0);
          actual.endUpdate();reference.endUpdate();break;
        case 12:actual.writeByte('\n');reference.writeByte('\n');break;
        case 13:if(a&1){actual.clear();reference.clear();}else{
#if MK61_SHARED_SCREEN_GRID
          const u8 rows=(u8)(1+a%actual.rows()),cols=(u8)(16+b%32);
          actual_grid.reshape(rows,cols);reference_grid.reshape(rows,cols);
#else
          actual.setTextProfile(profile);reference.setTextProfile(profile);
#endif
        }break;
        case 14:
#if MK61_PROPORTIONAL_UI_FONTS
          actual.setFont(a&1?&font:nullptr);reference.setFont(a&1?&font:nullptr);
#endif
          break;
        default:for(unsigned k=0;k<48;++k){actual.writeByte(' ');reference.writeByte(' ');}break;
      }
      now+=17;
      reference.forceFullRasterForTest();actual.flush(now);reference.flush(now);
      if(memcmp(actual_pixels,reference_pixels,sizeof(actual_pixels))) {
        fprintf(stderr,"row raster mismatch n=%u style=%u profile=%u/%u/%u\n",n,style,profile.rows,profile.glyph_width,profile.glyph_height);
        assert(false);
      }
    }
  }
}

} // безымянное пространство имён

#if MK61_SHARED_SCREEN_GRID
static void test_shared_grid_identity_and_alias_seed() {
  text_screen::Grid canonical;
  canonical.reset(6,47); canonical.writeByte(3); canonical.writeCodepoint(0x410);
  canonical.setCursor(20,5);
  u8 framebuffer[usb_screen::FRAME_BYTES]={};
  usb_screen::Surface surface(framebuffer,canonical);
  assert(canonical.cellIsCustom(0,0) && canonical.cell(1,0)==0x410);
  surface.begin(usb_screen::profile5x8(),true,47);
  u8 glyphs[8][8]={}; bool valid[8]={}; valid[3]=true;
  surface.seedText(canonical,glyphs,valid,true,true,0);
  assert(canonical.cols()==47 && canonical.rows()==6 && canonical.cursorX()==20);
  assert(canonical.cellIsCustom(0,0) && canonical.cell(1,0)==0x410);
  surface.writeCodepoint('R'); assert(canonical.cell(20,5)=='R');
  surface.end(); assert(canonical.cell(20,5)=='R');
  surface.begin();
  assert(canonical.cell(0,0)==' ' && !canonical.cellIsCustom(0,0));
}
#endif

static void test_cooperative_capture_keeps_surface_binding() {
  u8 framebuffer[usb_screen::FRAME_BYTES]={};TEST_SURFACE(surface,framebuffer);
  surface.begin();surface.writeCodepoint('A');
  input_service_calls=0;surface.flush(1000);
  assert(input_service_calls);
  u8 before[usb_screen::FRAME_BYTES],canvas[usb_screen::FRAME_BYTES];
  memcpy(before,framebuffer,sizeof(before));memset(canvas,0xA5,sizeof(canvas));
  input_service_calls=0;
  assert(surface.copyTextBitmap(canvas,sizeof(canvas),0,1));
  assert(input_service_calls && surface.framebuffer()==framebuffer);
  assert(!memcmp(before,framebuffer,sizeof(before)));
  input_service_calls=0;
  assert(!surface.copyTextBitmap(canvas,sizeof(canvas)-1,0,1) && !input_service_calls);
}

int main(void) {
#if !MK61_FIXED_CALCULATOR_FACE
  {
    u8 bitmap[usb_screen::FRAME_BYTES]={}, plot[192*4]={};
    TEST_SURFACE(surface,bitmap);
    surface.begin(usb_screen::profile5x8());
    surface.writeByte('R');
    surface.flush(0);
    u8 status[192];
    memcpy(status,bitmap,sizeof(status));
    plot[0]=1; plot[sizeof(plot)-1]=128;
    surface.setCalculatorPlot(plot);
    surface.flush(1);
    assert(!memcmp(bitmap,status,sizeof(status)) && !memcmp(bitmap+192*4,plot,sizeof(plot)));
    surface.clear();
    surface.flush(2);
    assert(!pixel(surface,0,32) && !pixel(surface,191,63));
  }
#endif
  test_cooperative_capture_keeps_surface_binding();
#if MK61_SHARED_SCREEN_GRID
  test_shared_grid_identity_and_alias_seed();
#endif
  test_profiles();
  test_text_unicode_and_cursor();
#if MK61_PROPORTIONAL_UI_FONTS
  test_ui_layout_envelope_and_lines();
  test_wide_external_font_layout();
#endif
  test_custom_glyph();
  test_backend_switch_seed_and_session_reset();
  test_fullscreen_and_overlay();
  test_update_batching();
  test_noop_updates_do_not_render();
  test_disk_activity_overlay();
  test_row_damage_matches_full_raster();
  printf("usb_screen_surface_self_test: ok\n");
  return 0;
}
