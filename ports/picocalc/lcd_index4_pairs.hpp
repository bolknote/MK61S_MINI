#ifndef MK61_PICOCALC_LCD_INDEX4_PAIRS_HPP
#define MK61_PICOCALC_LCD_INDEX4_PAIRS_HPP

#include "lcd_update.hpp"
#include "loadable_app_services.h"

namespace picocalc::lcd {

// Two little-endian RGB565 words in the order consumed by the LCD DMA.
class Index4Pairs {
public:
    static constexpr unsigned pixels_per_step = 64;

    static constexpr bool supports(uint16_t format) {
        return (format & ~MK61_COLOR_PRESERVE_OUTSIDE) == MK61_COLOR_INDEX4;
    }

    void refresh(const uint16_t* colors) {
        if (valid_ && std::memcmp(palette_, colors, sizeof(palette_)) == 0) return;
        for (unsigned high = 0; high < 16; ++high) {
            const uint32_t first = colors[high];
            for (unsigned low = 0; low < 16; ++low)
                words_[16 * high + low] = first | (uint32_t(colors[low]) << 16);
        }
        std::memcpy(palette_, colors, sizeof(palette_));
        valid_ = true;
    }

#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    // Both the scanline worker and the DMA IRQ expand into word-aligned SRAM.
    __attribute__((always_inline)) inline void expand_aligned(
            const uint8_t* packed, uint16_t* out, unsigned pairs) const {
        auto* aligned = static_cast<uint16_t*>(__builtin_assume_aligned(out, 4));
        for (unsigned i = 0; i < pairs; ++i) {
            const uint32_t pair = words_[packed[i]];
            __builtin_memcpy(aligned + 2 * i, &pair, sizeof(pair));
        }
    }

    // Keep the fixed-size Raster loop in SRAM. The variable-size scanline
    // and IRQ paths still use expand_aligned directly.
#if defined(PICO_ON_DEVICE) && defined(__arm__) && !defined(__clang__)
    __attribute__((noinline, noclone, section(".scratch_y.lcd_expand")))
#endif
    void expand_raster(const uint8_t* src, uint16_t* __restrict dst, unsigned pairs) const {
        if (pairs % 8) return expand_aligned(src, dst, pairs);
        while (pairs) {
            expand_aligned(src, dst, 8);
            src += 8;
            dst += 16;
            pairs -= 8;
        }
    }
#endif

#if defined(PICO_ON_DEVICE) && defined(__GNUC__)
    // Keep the scalar fallback inlined in the worker's original call sites.
    __attribute__((noinline))
#endif
    void line(const mk61_service_color_frame& f, const Rect& r, unsigned row,
              uint16_t* out, void (*progress)() = nullptr) const {
        unsigned x = r.x - f.x;
        const unsigned y = r.y - f.y + row;
        const uint8_t* packed = f.pixels + y * ((f.width + 1u) / 2);
        unsigned remaining = r.width;
        while (remaining) {
            const unsigned count = progress && remaining > pixels_per_step ? pixels_per_step : remaining;
            span(packed, x, count, out);
            if (progress) progress();
            remaining -= count;
            x += count;
            out += count;
        }
    }

private:
    void span(const uint8_t* p, unsigned x, unsigned count, uint16_t* out) const {
        p += x / 2;
        if (x & 1) {
            *out++ = static_cast<uint16_t>(words_[*p++] >> 16);
            --count;
        }
        const unsigned pairs = count / 2;
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if ((reinterpret_cast<uintptr_t>(out) & 3u) == 0) {
            expand_aligned(p, out, pairs);
        } else
#endif
        {
            for (unsigned i = 0; i < pairs; ++i) {
                const uint32_t pair = words_[p[i]];
                out[2 * i] = static_cast<uint16_t>(pair);
                out[2 * i + 1] = static_cast<uint16_t>(pair >> 16);
            }
        }
        if (count & 1) out[count - 1] = static_cast<uint16_t>(words_[p[pairs]]);
    }

    uint32_t words_[256];
    uint16_t palette_[16];
    bool valid_ = false;
};
}
#endif
