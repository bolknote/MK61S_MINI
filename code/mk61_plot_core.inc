// Included in mk61emu_core.cpp beside the other deferred 2F operations.
// No display driver or interpreter runs inside the ROM prefetch hook.
#if defined(MK61_CORE_STANDALONE)
static constexpr auto native_plot = mk61_plot::PICO;
#elif defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
static constexpr auto native_plot = mk61_plot::OLED;
#elif defined(MK61_DISPLAY_LCD1602)
static constexpr auto native_plot = mk61_plot::CGRAM;
#else
static constexpr auto native_plot = mk61_plot::CLASSIC;
#endif

static mk61_plot::Size plot_size = native_plot;
static constexpr usize plot_bytes =
#if MK61_ENABLE_USB_SCREEN
    native_plot.bytes() < mk61_plot::CLASSIC.bytes() ? mk61_plot::CLASSIC.bytes() :
#endif
    native_plot.bytes();

// Like far-bank storage the pixels stay in place during trap/context saves.
// A temporary math-core reset only clears the flags, never the saved buffers.
struct PlotState {
  enum : u8 { ACTIVE = 0x10, DIRTY = 0x20, VISIBLE = 0x40 };
  u8 flags;
  u8 drawing[plot_bytes], published[plot_bytes];
  double left, right, bottom, top;
  int pen_x, pen_y;

  void clear(bool publish) {
    memset(drawing, 0, sizeof(drawing));
    left = top = 0;
    right = mk61_plot::LOGICAL.width - 1;
    bottom = mk61_plot::LOGICAL.height - 1;
    pen_x = -1;
    flags = (flags & VISIBLE) | ACTIVE | (publish ? DIRTY : 0);
  }

  void show() {
    if(!(flags & DIRTY)) return;
    if(!(flags & VISIBLE) || memcmp(published, drawing, sizeof(drawing))) {
      memcpy(published, drawing, sizeof(drawing));
      ++extended_program.display_revision;
    }
    flags = ACTIVE | VISIBLE;
  }

  void reset() {
    if(flags & VISIBLE) ++extended_program.display_revision;
    flags = 0;
  }

  void draw(int x, int y, bool connect) {
    int i = connect && pen_x >= 0 ? pen_x : x;
    int j = connect && pen_x >= 0 ? pen_y : y;
    const int dx = abs(x - i), dy = -abs(y - j);
    int error = dx + dy;
    for(;;) {
      drawing[(j / 8) * plot_size.width + i] |= (u8)(1U << (j & 7));
      if(i == x && j == y) break;
      const int twice = 2 * error;
      if(twice >= dy) { error += dy; i += i < x ? 1 : -1; }
      if(twice <= dx) { error += dx; j += j < y ? 1 : -1; }
    }
    pen_x = x;
    pen_y = y;
    flags |= DIRTY;
  }

  bool execute(u8 op) {
    const unsigned w = plot_size.width, h = plot_size.height;
    if(op == 0x14 || op == 0x15) return write_x_unsigned(op == 0x14 ? w : h);
    if(op == 0x11) { clear(true); return true; }
    if(op == 0x12) { show(); return true; }
    // A coordinate calculation alone must not replace the number on STOP.
    if(!(flags & ACTIVE)) clear(false);
    if(op == 0x16) {
      // FLn visits w,w-1,...,1. Evaluate from the counter, without
      // accumulating rounding error or consuming a register for the step.
      u16 count;
      if(!read_x_unsigned(w + 1, count) || !count) return false;
      const double arg = count == 1 ? right :
          left + (right - left) * (w - count) / (w - 1);
      return mk61_ref::write({mk61_ref::Kind::X, 0}, arg);
    }
    double x, y;
    if(!mk61_ref::try_read_stack_number(Y, x) ||
       !mk61_ref::try_read_stack_number(X, y)) return false;
    if(op == 0x13) {
      double lo, hi;
      if(!mk61_ref::try_read_stack_number(T, lo) ||
         !mk61_ref::try_read_stack_number(Z, hi) || !(lo < hi && x < y))
        return false;
      left = lo; right = hi; bottom = x; top = y;
      pen_x = -1;
      return true;
    }
    // Clip in the caller's coordinate system, before any integer conversion.
    // An invisible sample breaks a polyline (e.g. either side of a pole).
    if(x < left || x > right || (y < top && y < bottom) ||
       (y > top && y > bottom)) {
      pen_x = -1;
      return true;
    }
    draw((int)((x - left) * (w - 1) / (right - left) + 0.5),
         (int)((y - top) * (h - 1) / (bottom - top) + 0.5), op == 0x17);
    return true;
  }
};

static PlotState plot;
