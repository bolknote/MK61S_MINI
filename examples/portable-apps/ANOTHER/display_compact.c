#include "display_compact.h"
#include "row_rle.h"
#include <string.h>

#define COMPACT_ROWS 10u
#define BAND_BYTES (AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE)
/* 3200 bytes is the minimum scratch capacity accepted by this renderer. */
#define MIN_SCRATCH_BYTES 3200u
#define MAX_ROWS 80u
#define MERGE_EXTRA_PIXELS 800u
_Static_assert(AW_VIDEO_HEIGHT % AW_VIDEO_BAND_ROWS == 0 && AW_VIDEO_BANDS < 32, "display band geometry");
typedef aw_display_window rectangle;

/* Fingerprint the whole indexed image before reusing cached rectangles. The
 * app's video buffers are word-aligned, but host callers need not align them. */
uint32_t aw_display_frame_hash(const uint8_t *pixels, const uint16_t *palette) {
    uint32_t hash = AW_DISPLAY_HASH_INIT;
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (!((uintptr_t)pixels & 3u)) {
        const uint8_t *aligned = (const uint8_t *)__builtin_assume_aligned(pixels, 4);
        for (unsigned i = 0; i < AW_VIDEO_PAGE_BYTES; i += 4) {
            uint32_t word;
            __builtin_memcpy(&word, aligned + i, sizeof(word));
            hash = (hash ^ word) * 16777619u;
        }
    } else
#endif
    for (unsigned i = 0; i < AW_VIDEO_PAGE_BYTES; i += 4) {
        const uint32_t word = pixels[i] | ((uint32_t)pixels[i + 1] << 8) |
            ((uint32_t)pixels[i + 2] << 16) | ((uint32_t)pixels[i + 3] << 24);
        hash = (hash ^ word) * 16777619u;
    }
    for (unsigned i = 0; i < 16; ++i) hash = (hash ^ palette[i]) * 16777619u;
    return hash;
}

bool aw_display_compact_init(aw_display_compact *d, aw_assets *a, uint32_t base, uint8_t *previous,
                             uint32_t capacity, uint8_t *scratch, uint32_t scratch_bytes) {
    if (!d || !a || !previous || !scratch || (previous == scratch && scratch_bytes > capacity) ||
        capacity > UINT16_MAX ||
        scratch_bytes < MIN_SCRATCH_BYTES || scratch_bytes > 12800 || base > a->capacity ||
        AW_VIDEO_PAGE_BYTES > a->capacity - base)
        return false;
    memset(d, 0, sizeof(*d));
    d->assets = a;
    d->external_base = base;
    d->previous = previous;
    d->capacity = capacity;
    d->scratch = scratch;
    d->scratch_bytes = scratch_bytes;
    return true;
}

/* Each row has independent run and literal packets, with lengths 1..128. */
static bool decode(const aw_display_compact *d, unsigned y, uint8_t *out) {
    unsigned pos = d->offsets[y], end = d->offsets[y + 1], n = 0;
    if (pos > end || end > d->capacity)
        return false;
    while (pos < end) {
        const uint8_t code = d->previous[pos++];
        const unsigned count = (code & 127u) + 1u;
        if (count > AW_VIDEO_STRIDE - n)
            return false;
        if (code & 128u) {
            if (pos >= end)
                return false;
            memset(out + n, d->previous[pos++], count);
        } else {
            if (count > end - pos)
                return false;
            memcpy(out + n, d->previous + pos, count);
            pos += count;
        }
        n += count;
    }
    return n == AW_VIDEO_STRIDE;
}

static bool compress(aw_display_compact *d, const uint8_t *pixels) {
    unsigned used = 0;
    for (unsigned y = 0; y < AW_VIDEO_HEIGHT; ++y) {
        d->offsets[y] = (uint16_t)used;
        const unsigned size = aw_pack_row(pixels + y * AW_VIDEO_STRIDE, d->previous + used, d->capacity - used);
        if (!size) return false;
        used += size;
        if ((y & 31u) == 31u)
            aw_assets_progress(d->assets);
    }
    d->offsets[AW_VIDEO_HEIGHT] = (uint16_t)used;
    return true;
}

static bool repeat_above(const uint8_t *row, const uint8_t *above, unsigned x) {
    return above && x + 2 < AW_VIDEO_STRIDE && row[x] == above[x] &&
           row[x + 1] == above[x + 1] && row[x + 2] == above[x + 2];
}
static uint32_t word_at(const uint8_t *p) {
    uint32_t word;
    __builtin_memcpy(&word, __builtin_assume_aligned(p, sizeof(word)), sizeof(word));
    return word;
}
static unsigned end_of_match(const uint8_t *row, const uint8_t *above, unsigned x, unsigned end) {
    if (!(((uintptr_t)row | (uintptr_t)above) & 3u)) {
        while (x < end && (x & 3u)) {
            if (row[x] != above[x]) return x;
            ++x;
        }
        while (x + 4 <= end && word_at(row + x) == word_at(above + x)) x += 4;
    }
    while (x < end && row[x] == above[x]) ++x;
    return x;
}

/* Each packet is limited to its row. The first row in a band is independent
 * of the preceding band; subsequent rows also permit a copy from above. */
static unsigned pack_band(const uint8_t *pixels, uint8_t *packed, unsigned capacity) {
    unsigned used = 0;
    for (unsigned y = 0; y < AW_VIDEO_BAND_ROWS; ++y) {
        const uint8_t *row = pixels + y * AW_VIDEO_STRIDE;
        const uint8_t *above = y ? row - AW_VIDEO_STRIDE : NULL;
        for (unsigned x = 0; x < AW_VIDEO_STRIDE;) {
            const unsigned start = x;
            if (repeat_above(row, above, x)) {
                const unsigned end = x + 128 < AW_VIDEO_STRIDE ? x + 128 : AW_VIDEO_STRIDE;
                x = end_of_match(row, above, x + 3, end);
                if (used == capacity) return 0;
                packed[used++] = (uint8_t)(x - start - 1);
                continue;
            }
            const unsigned end = x + 64 < AW_VIDEO_STRIDE ? x + 64 : AW_VIDEO_STRIDE;
            if (aw_row_run(row, x)) {
                x += 3;
                while (x < end && row[x] == row[start]) ++x;
                if (capacity - used < 2) return 0;
                packed[used++] = (uint8_t)(0x80u | (x - start - 1));
                packed[used++] = row[start];
            } else {
                ++x;
                while (x < end && !repeat_above(row, above, x) && !aw_row_run(row, x)) ++x;
                const unsigned count = x - start;
                if (capacity - used < 1 + count) return 0;
                packed[used++] = (uint8_t)(0xc0u | (count - 1));
                memcpy(packed + used, row + start, count);
                used += count;
            }
        }
    }
    return used;
}
static bool unpack_band(const uint8_t *packed, unsigned size, uint8_t *pixels) {
    unsigned at = 0;
    for (unsigned y = 0; y < AW_VIDEO_BAND_ROWS; ++y) {
        uint8_t *row = pixels + y * AW_VIDEO_STRIDE;
        for (unsigned x = 0; x < AW_VIDEO_STRIDE;) {
            if (at == size) return false;
            const unsigned tag = packed[at++];
            const unsigned count = (tag & (tag < 128 ? 127u : 63u)) + 1;
            if (count > AW_VIDEO_STRIDE - x) return false;
            if (tag < 128) {
                if (!y) return false;
                memcpy(row + x, row - AW_VIDEO_STRIDE + x, count);
            } else if (tag < 192) {
                if (at == size) return false;
                memset(row + x, packed[at++], count);
            } else {
                if (count > size - at) return false;
                memcpy(row + x, packed + at, count);
                at += count;
            }
            x += count;
        }
    }
    return at == size;
}

unsigned aw_pack_scenery_band(const uint8_t *pixels, uint8_t *out, unsigned room) {
    if (room <= 2) return 0;
    const unsigned size = pack_band(pixels, out + 2, room - 2);
    if (!size) return 0;
    out[0] = (uint8_t)size;
    out[1] = (uint8_t)(size >> 8);
    return size + 2;
}

bool aw_unpack_scenery(const uint8_t *packed, unsigned bytes, uint8_t *pixels,
                       unsigned first_ready, unsigned ready_count) {
    if (first_ready > AW_VIDEO_BANDS || ready_count > AW_VIDEO_BANDS - first_ready) return false;
    for (unsigned i = 0; i < AW_VIDEO_BANDS; ++i) {
        if (bytes < 2) return false;
        const unsigned size = packed[0] | ((unsigned)packed[1] << 8);
        if (!size || size > bytes - 2) return false;
        if ((i < first_ready || i >= first_ready + ready_count) &&
            !unpack_band(packed + 2, size, pixels)) return false;
        packed += size + 2;
        bytes -= size + 2;
        pixels += BAND_BYTES;
    }
    return bytes == 0;
}

/* Keep the compressed buffer disjoint from both the decoded band and any
 * rectangle being offered to the LCD service. */
static uint8_t *band_buffer(const aw_display_compact *d) {
    return d->scratch + d->scratch_bytes - BAND_BYTES;
}
static bool read_band(const aw_display_compact *d, unsigned band) {
    if (d->refresh & (1u << band)) d = d->source;
    const unsigned size = d->band_sizes[band];
    if (!size || size > BAND_BYTES) return false;
    const uint32_t offset = d->external_base + band * BAND_BYTES;
    if (size == BAND_BYTES) return aw_assets_read_direct(d->assets, offset, d->scratch, size);
    uint8_t *packed = band_buffer(d);
    return aw_assets_read_direct(d->assets, offset, packed, size) &&
           unpack_band(packed, size, d->scratch);
}

static bool prepare(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                    aw_display_rect_fn present, aw_display_wait_fn wait, void *ctx,
                    bool banded, unsigned shift, uint32_t known, uint32_t *dirty) {
    if (!d || !pixels || !palette || !present || pixels == d->previous || pixels == d->scratch)
        return false;
    const unsigned band_rows = banded ? AW_VIDEO_BAND_ROWS : COMPACT_ROWS;
    const unsigned bands = AW_VIDEO_HEIGHT / band_rows;
    bool full = !d->valid || d->snapshot_stale || memcmp(d->palette, palette, sizeof(d->palette));
    /* Equal strip identities prove that the entire index image already
     * matches the LCD. Identities 1 through 16 also specify a fill colour. */
    if (full && d->valid && !banded && known == (1u << bands) - 1u) {
        full = false;
        for (unsigned b = 0; b < AW_VIDEO_BANDS; ++b) {
            const uint32_t color = d->scroll_ids[b] - 1u;
            if (color >= 16 || d->palette[color] != palette[color]) {
                full = true;
                break;
            }
        }
    }
    rectangle rects[AW_VIDEO_BANDS];
    unsigned count = 0;
    *dirty = 0;
    if (banded && d->valid && d->windows && d->window_count && d->window_count <= AW_VIDEO_BANDS) {
        full = false;
        count = d->window_count;
        memcpy(rects, d->windows, count * sizeof(*rects));
        /* Known identities describe the panel, not the old PSRAM bands.
         * The last patch must save every band. A broken chain takes the
         * full path below before ordinary comparisons can resume. */
        if (!d->defer_snapshot)
            *dirty = ((1u << bands) - 1u) & (d->snapshot_stale ? ~0u : ~known);
        d->snapshot_stale = d->defer_snapshot;
    } else if (full) {
        d->snapshot_stale = false;
        *dirty = (1u << bands) - 1u;
        for (unsigned y = 0; y < AW_VIDEO_HEIGHT; y += MAX_ROWS) {
            unsigned end = y + MAX_ROWS;
            if (end > AW_VIDEO_HEIGHT)
                end = AW_VIDEO_HEIGHT;
            rects[count++] = (rectangle){0, AW_VIDEO_STRIDE, y, end};
        }
    } else {
        for (unsigned band = 0; band < bands; ++band) {
            if (known & (1u << band)) continue;
            const unsigned y = band * band_rows;
            unsigned left = AW_VIDEO_STRIDE, right = 0, top = AW_VIDEO_HEIGHT, bottom = 0;
            uint8_t row_previous[AW_VIDEO_STRIDE];
            if (banded || d->external) {
                bool ok;
                if (banded) ok = read_band(d, band);
                else {
                    const unsigned old_y = (y + shift) % AW_VIDEO_HEIGHT;
                    const unsigned first = old_y + band_rows <= AW_VIDEO_HEIGHT ? band_rows : AW_VIDEO_HEIGHT - old_y;
                    ok = aw_assets_read_direct(d->assets, d->external_base + old_y * AW_VIDEO_STRIDE,
                                              d->scratch, first * AW_VIDEO_STRIDE);
                    if (ok && first < band_rows)
                        ok = aw_assets_read_direct(d->assets, d->external_base,
                                                   d->scratch + first * AW_VIDEO_STRIDE,
                                                   (band_rows - first) * AW_VIDEO_STRIDE);
                }
                if (!ok) {
                    d->valid = false;
                    return false;
                }
                aw_assets_progress(d->assets);
            }
            for (unsigned row = y; row < y + band_rows; ++row) {
                const uint8_t *now = pixels + row * AW_VIDEO_STRIDE;
                const uint8_t *old;
                if (banded || d->external) old = d->scratch + (row - y) * AW_VIDEO_STRIDE;
                else if (d->capacity == AW_VIDEO_PAGE_BYTES)
                    old = d->previous + ((row + shift) % AW_VIDEO_HEIGHT) * AW_VIDEO_STRIDE;
                else {
                    if (!decode(d, (row + shift) % AW_VIDEO_HEIGHT, row_previous)) {
                        d->valid = false;
                        return false;
                    }
                    old = row_previous;
                }
                if (!memcmp(now, old, AW_VIDEO_STRIDE))
                    continue;
                if (top == AW_VIDEO_HEIGHT)
                    top = row;
                bottom = row + 1;
                for (unsigned x = 0; x < left; ++x)
                    if (now[x] != old[x]) {
                        left = x;
                        break;
                    }
                for (unsigned x = AW_VIDEO_STRIDE; x > right; --x)
                    if (now[x - 1] != old[x - 1]) {
                        right = x;
                        break;
                    }
            }
            if (top == AW_VIDEO_HEIGHT)
                continue;
            *dirty |= 1u << band;
            rectangle next = {left, right, top, bottom};
            if (count) {
                rectangle *prev = &rects[count - 1];
                const unsigned x0 = prev->x0 < next.x0 ? prev->x0 : next.x0;
                const unsigned x1 = prev->x1 > next.x1 ? prev->x1 : next.x1;
                const unsigned area = (x1 - x0) * 2 * (next.y1 - prev->y0);
                const unsigned separate = (prev->x1 - prev->x0) * 2 * (prev->y1 - prev->y0) +
                                          (next.x1 - next.x0) * 2 * (next.y1 - next.y0);
                if (next.y1 <= prev->y0 + MAX_ROWS && area <= separate + MERGE_EXTRA_PIXELS) {
                    *prev = (rectangle){x0, x1, prev->y0, next.y1};
                    continue;
                }
            }
            rects[count++] = next;
        }
    }
    if (banded) {
        *dirty |= d->refresh;
        d->refresh = 0;
    }
    unsigned packed = 0;
    if (banded && wait && d->paced && !full && count) {
        unsigned bytes = 0;
        for (unsigned i = 0; i < count; ++i) {
            const rectangle r = rects[i];
            bytes += (r.x1 - r.x0) * (r.y1 - r.y0);
        }
        /* Reserve the last band for PSRAM compression during the wait.
         * Each INDEX4 byte expands to four bytes on the panel bus. */
        d->pack_ahead = d->pack_ahead && count == 3 && bytes <= d->scratch_bytes - BAND_BYTES;
        const unsigned lead = (4 * bytes + (d->pack_ahead ? 2500u : 4000u) * count) / 2160u;
        d->lead_ms = lead > 9 ? 9 : lead;
        if (d->pack_ahead) {
            for (unsigned i = 0; i < count; ++i) {
                const rectangle r = rects[i];
                unsigned width = r.x1 - r.x0;
                for (unsigned row = r.y0; row < r.y1; ++row) {
                    memcpy(d->scratch + packed, pixels + row * AW_VIDEO_STRIDE + r.x0, width);
                    packed += width;
                }
            }
        }
    }
    if (wait && !wait(ctx)) return false;
    const uint8_t *queued = packed ? d->scratch : NULL;
    const bool clear = !d->valid;
    unsigned transfers = 0;
    for (unsigned i = 0; i < count; ++i) {
        const rectangle r = rects[i];
        const unsigned row_bytes = r.x1 - r.x0;
        const bool contiguous = row_bytes == AW_VIDEO_STRIDE;
        const unsigned scratch_bytes = banded && !contiguous ? d->scratch_bytes - BAND_BYTES : d->scratch_bytes;
        const unsigned max_rows = contiguous && banded ? MAX_ROWS : scratch_bytes / row_bytes;
        for (unsigned y = r.y0; y < r.y1;) {
            unsigned rows = r.y1 - y;
            if (rows > max_rows)
                rows = max_rows;
            const uint8_t *source = pixels + y * AW_VIDEO_STRIDE;
            /* The LCD service copies contiguous full rows directly. */
            if (queued) {
                source = queued;
                queued += rows * row_bytes;
            } else if (!contiguous) {
                for (unsigned row = 0; row < rows; ++row)
                    memcpy(d->scratch + row * row_bytes, source + row * AW_VIDEO_STRIDE + r.x0, row_bytes);
                source = d->scratch;
            }
            if (!present(ctx, 2 * r.x0, y, 2 * row_bytes, rows, source, palette, clear && !transfers)) {
                d->valid = false;
                return false;
            }
            ++transfers;
            y += rows;
        }
    }
    return true;
}

bool aw_display_compact_present(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                                aw_display_rect_fn present, void *ctx) {
    return aw_display_compact_present_scrolled(d, pixels, palette, 0, present, ctx);
}

bool aw_display_compact_present_scrolled(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                                         unsigned shift, aw_display_rect_fn present, void *ctx) {
    return aw_display_compact_present_tracked(d, pixels, palette, shift, NULL, present, ctx);
}

bool aw_display_compact_present_tracked(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                                         unsigned shift, const uint32_t *ids, aw_display_rect_fn present, void *ctx) {
    if (!d || shift >= AW_VIDEO_HEIGHT) return false;
    uint32_t dirty, known = 0;
    /* A ten-row output strip can cross up to three eight-row VM bands.
     * Every band must still identify the previous bytes at this origin. */
    if (ids && !shift && d->valid) {
        for (unsigned b = 0; b < AW_VIDEO_HEIGHT / COMPACT_ROWS; ++b) {
            const unsigned first = b * COMPACT_ROWS / AW_VIDEO_BAND_ROWS;
            const unsigned last = ((b + 1) * COMPACT_ROWS - 1) / AW_VIDEO_BAND_ROWS;
            unsigned i = first;
            while (i <= last && ids[i] && ids[i] == d->scroll_ids[i]) ++i;
            if (i > last) known |= 1u << b;
        }
    }
    if (!prepare(d, pixels, palette, present, NULL, ctx, false, shift, known, &dirty)) return false;
    if (dirty || shift) {
        /* Some frames do not fit in the borrowed framebuffer. Keep those
         * exactly in PSRAM and try the compact form again on the next frame. */
        if (d->capacity == AW_VIDEO_PAGE_BYTES) {
            memcpy(d->previous, pixels, AW_VIDEO_PAGE_BYTES);
        } else d->external = !compress(d, pixels);
        if (d->external)
            for (unsigned offset = 0; offset < AW_VIDEO_PAGE_BYTES;) {
                unsigned n = AW_VIDEO_PAGE_BYTES - offset;
                if (n > AW_ASSET_MAX_TRANSFER)
                    n = AW_ASSET_MAX_TRANSFER;
                if (!aw_assets_write(d->assets, d->external_base + offset, pixels + offset, n)) {
                    d->valid = false;
                    return false;
                }
                offset += n;
                aw_assets_progress(d->assets);
            }
    }
    memcpy(d->palette, palette, sizeof(d->palette));
    if (ids) memcpy(d->scroll_ids, ids, sizeof(d->scroll_ids));
    else memset(d->scroll_ids, 0, sizeof(d->scroll_ids));
    d->valid = true;
    return true;
}

bool aw_display_bands_prepare(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette,
                              aw_display_rect_fn present, aw_display_wait_fn wait, void *ctx,
                              uint32_t known, uint32_t *dirty) {
    return prepare(d, pixels, palette, present, wait, ctx, true, 0, known, dirty);
}

bool aw_display_band_store(aw_display_compact *d, unsigned band, const uint8_t *source) {
    uint8_t *packed = band_buffer(d);
    /* A 40-row storm strip can extend into the compression buffer. The
     * caller consumes that last band first. Save it verbatim in its slot. */
    const uintptr_t src = (uintptr_t)source, dst = (uintptr_t)packed;
    const bool overlaps = src < dst + BAND_BYTES && dst < src + BAND_BYTES;
    unsigned size = overlaps ? 0 : pack_band(source, packed, BAND_BYTES - 1);
    if (size) source = packed;
    else size = BAND_BYTES;
    if (!aw_assets_write_direct(d->assets, d->external_base + band * BAND_BYTES, source, size)) return false;
    d->band_sizes[band] = (uint16_t)size;
    return true;
}

bool aw_display_bands_write_one(aw_display_compact *d, const uint8_t *pixels, uint32_t *dirty) {
    if (!*dirty) return true;
    /* The mask has only 25 bands. This loop avoids linking the ARMv6-M
     * ctz helper into the tightly sized APP. */
    unsigned band = 0;
    for (uint32_t bits = *dirty; !(bits & 1u); bits >>= 1) ++band;
    if (!aw_display_band_store(d, band, pixels + band * BAND_BYTES)) {
        d->valid = false;
        return false;
    }
    *dirty &= *dirty - 1;
    return true;
}
