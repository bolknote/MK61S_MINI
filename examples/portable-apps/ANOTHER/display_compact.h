#ifndef ANOTHER_DISPLAY_COMPACT_H
#define ANOTHER_DISPLAY_COMPACT_H
#include "display.h"
/* Half-open horizontal bounds count packed INDEX4 pairs. Vertical bounds count rows. */
typedef struct { uint8_t x0, x1, y0, y1; } aw_display_window;
/* The previous frame lives losslessly in the borrowed framebuffer when it
 * fits, or in the reserved PSRAM range otherwise. Scratch is only used after
 * comparing the previous frame, so it may be the same borrowed framebuffer.
 * Rectangle submissions copy their pixels synchronously. All buffers are
 * owned by the caller. With capacity == AW_VIDEO_PAGE_BYTES the previous
 * frame is stored directly in SRAM and does not need an asset store. */
typedef struct aw_display_compact {
    uint8_t *previous, *scratch;
    uint32_t capacity, scratch_bytes, external_base;
    union {
        uint16_t offsets[AW_VIDEO_HEIGHT + 1]; /* Legacy row RLE in SRAM. */
        uint16_t band_sizes[AW_VIDEO_BANDS];   /* Two-page snapshots in PSRAM. */
    };
    uint32_t scroll_ids[AW_VIDEO_BANDS];
    uint16_t palette[16];
    aw_assets *assets;
    /* A one-frame plan supplied after verifying the *displayed* image and
     * the new image, including their palettes. A chain may omit PSRAM
     * writes between patches. Never diff against an outdated snapshot. */
    const aw_display_window *windows;
    uint8_t window_count;
    bool valid, external, snapshot_stale;
    /* A predicted strip came from the other LCD page. Compare against
     * that page once, then refresh our own PSRAM snapshot. */
    const struct aw_display_compact *source;
    uint32_t refresh;
    bool paced, pack_ahead;
    uint8_t lead_ms;
    bool defer_snapshot;
} aw_display_compact;
typedef bool (*aw_display_wait_fn)(void *ctx);
#ifdef __cplusplus
extern "C" {
#endif
#define AW_DISPLAY_HASH_INIT 2166136261u
uint32_t aw_display_frame_hash(const uint8_t *pixels, const uint16_t *palette);

/* A length-prefixed stream of independent, lossless eight-row bands.
 * The decoder may skip a range already copied into the destination. */
unsigned aw_pack_scenery_band(const uint8_t *pixels, uint8_t *out, unsigned room);
bool aw_unpack_scenery(const uint8_t *packed, unsigned bytes, uint8_t *pixels,
                       unsigned first_ready, unsigned ready_count);
bool aw_display_compact_init(aw_display_compact *d, aw_assets *a, uint32_t external_base,
                             uint8_t *previous, uint32_t capacity, uint8_t *scratch, uint32_t scratch_bytes);
bool aw_display_compact_present(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                                aw_display_rect_fn present, void *ctx);
/* Compare against a circularly shifted previous image. The caller applies
 * the same row mapping to GRAM and publishes it after the rectangles finish. */
bool aw_display_compact_present_scrolled(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                                         unsigned shift, aw_display_rect_fn present, void *ctx);
/* Nonzero VM band identities allow exact skips at an unchanged scan origin. */
bool aw_display_compact_present_tracked(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                                        unsigned shift, const uint32_t *ids, aw_display_rect_fn present, void *ctx);
/* Two-page output keeps independent bands in PSRAM. Prepare fills the dirty
 * mask before submitting rectangles. A wait callback gates writes to the
 * visible page. The caller can save one dirty band per busy LCD poll. */
bool aw_display_bands_prepare(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                              aw_display_rect_fn present, aw_display_wait_fn wait, void *ctx,
                              uint32_t known, uint32_t *dirty);
bool aw_display_bands_write_one(aw_display_compact *d, const uint8_t *pixels, uint32_t *dirty);
/* Store one packed-index band, without changing the slot's validity. */
bool aw_display_band_store(aw_display_compact *d, unsigned band, const uint8_t *source);
#ifdef __cplusplus
}
#endif
#endif
