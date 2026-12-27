#ifndef MK61_CALCULATOR_FACE_HPP
#define MK61_CALCULATOR_FACE_HPP

#include "rust_types.h"
#include "text_screen.hpp"

// Calculator face for the 192x64 UC1609. It deliberately consumes the
// canonical 16-column text shadow: the emulator/core keeps its old contract,
// while presentation is no longer tied to a configurable text font.
namespace calculator_face {
// Original 16x35 segment planes, for panels with room for the native strike.
u16 sourceRow(u8 mask,u8 row);
u8 sourceSegments(u16 token);
u16 sourceToken(u8 mask);
u16 sourceArrowColumn(u8 column);

enum class Font : u8 { MK61 = 0, CLASSIC_10X16 = 1 };
Font font(void);
void setFont(Font value);

static constexpr u16 WIDTH = 192;
static constexpr u8 HEIGHT = 64;
static constexpr u8 PAGE_HEIGHT = 8;
static constexpr u8 PAGE_COUNT = HEIGHT / PAGE_HEIGHT;
static constexpr usize FRAME_BYTES = (usize) WIDTH * PAGE_COUNT;

// Null restores the ordinary numeric X2 face.  The pointed-to twelve-byte
// frame must remain valid until the next call (the core owns it).
void setSegmentFrame(const u8* masks);
// The plot replaces the digit band only. Leave the status rails and the
// optional clock (rows 18..24) untouched, including on the USB mirror.
static constexpr u8 PLOT_TOP = 28;
void setPlotFrame(const u8* pixels);
void renderPage(const text_screen::Grid& grid, u8 page, u8 out[WIDTH]);
void renderFrame(const text_screen::Grid& grid, u8 out[FRAME_BYTES]);

} // namespace calculator_face

#endif
