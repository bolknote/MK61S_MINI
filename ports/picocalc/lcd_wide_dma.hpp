#ifndef MK61_PICOCALC_LCD_WIDE_DMA_HPP
#define MK61_PICOCALC_LCD_WIDE_DMA_HPP

#include "lcd_chain.hpp"
#include "lcd_index4_pairs.hpp"
#include <atomic>

namespace picocalc::lcd {

// Only core 1 uses this ring. The worker publishes the first two blocks and
// hands the cursor to DMA_IRQ_1 until the handler clears the channel mask.
// Both the queued INDEX4 snapshot and its palette stay owned by the worker.
struct WideRefill {
    std::atomic<uint32_t> mask{0};
    unsigned control, count, published, slot, height;
    Segment* segments;
    const uint8_t* pixels;
    const Index4Pairs* colors;
    uint16_t* buffers[3];
    // Worker-only timing spans the return from one FIFO job to the next.
    uint32_t started_us, setup_us;

    void arm(unsigned tx, unsigned ctrl, Stream& stream, unsigned next_slot,
             const mk61_service_color_frame& frame, const Index4Pairs& palette,
             uint16_t* a, uint16_t* b, uint16_t* c) {
        control = ctrl;
        count = stream.count;
        segments = stream.segments;
        published = 2;
        slot = next_slot;
        pixels = frame.pixels;
        height = frame.height;
        colors = &palette;
        buffers[0] = a;
        buffers[1] = b;
        buffers[2] = c;
        mask.store((1u << tx) | (1u << ctrl), std::memory_order_release);
    }

    void disarm() { mask.store(0, std::memory_order_release); }

    // Called only for the masked channels. Quiet TX signals a null trigger.
    // In that case the worker resumes from the actual SPI/RX pixel count.
    __attribute__((always_inline)) inline void interrupt(uint32_t pending, uintptr_t cursor) {
        const unsigned loaded = (cursor - reinterpret_cast<uintptr_t>(segments)) / sizeof(Segment);
        if (!loaded) return;
        if ((pending & ~(1u << control)) || loaded > published) {
            disarm();
            return;
        }
        // When DMA loads N, slot N-1 is free for N+2. Coalesced completions
        // can release two slots, but never the block currently on the wire.
        while (published < count && published <= loaded + 1) {
            const unsigned first = published * STRIP_ROWS;
            const unsigned rows = height - first < STRIP_ROWS ? height - first : STRIP_ROWS;
            auto* out = buffers[slot];
            colors->expand_aligned(pixels + first * (WIDTH / 2), out, rows * (WIDTH / 2));
            auto& desc = segments[published];
            desc.count = rows * WIDTH;
            std::atomic_thread_fence(std::memory_order_release);
            desc.source = reinterpret_cast<uintptr_t>(out);
            std::atomic_thread_fence(std::memory_order_release);
            if (++slot == 3) slot = 0;
            ++published;
        }
        if (published == count) disarm();
    }
};

extern WideRefill wide_refill;
}
#endif
