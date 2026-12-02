/* Each early strip has a matching INDEX4 snapshot at the end of PSRAM.
 * The visible page keeps its own snapshot until 2482 is on screen. */
enum { seed_bytes = 80 * AW_VIDEO_STRIDE };
static unsigned seed_page, seed_first, seed_rows;
static uint16_t seed_palette[16];

static bool stage83(void *ctx) {
    unsigned page = pages_display->visible;
    unsigned side = scroll_control(MK61_COLOR_PAGE_SPARE, sizeof(page), &page);
    if (side != 3 && side != 4) return false;
    unsigned first = side == 3 ? 0 : 120;
    if (!seed_rows) {
        seed_page = page;
        seed_first = first;
        const aw_asset_entry *a = &assets->entries[vm->palette_id];
        if (!scan_palette(video, a->store_offset, a->size, 26, seed_palette)) return false;
    }
    if (page != seed_page || first != seed_first) return false;
    unsigned rows = scan_frame == 2478 ? 32 : 16;
    const uint8_t *src = (const uint8_t *)ctx + (first + seed_rows) * AW_VIDEO_STRIDE;
    if (!present_rect(NULL, 0, first + seed_rows, 320, rows, src, seed_palette, false)) return false;
    for (unsigned r = 0; r < rows; r += 16) {
        if (!store_write(NULL, external.size - seed_bytes + (seed_rows+r)*AW_VIDEO_STRIDE,
                         src+r*AW_VIDEO_STRIDE, 16*AW_VIDEO_STRIDE)) return false;
    }
    if (!page_select(NULL, page)) return false;
    seed_rows += rows;
    return wait_for_frame(NULL);
}

static bool finish83(const uint8_t *pixels, const uint16_t *palette) {
    if (seed_rows != 80 || seed_page == pages_display->visible || memcmp(palette, seed_palette, sizeof(seed_palette)))
        return false;
    if (scroll_control(MK61_COLOR_PAGE_REBASE, sizeof(seed_page), &seed_page) != 1) return false;
    unsigned y = seed_first ? 0 : 80;
    if (!present_rect(NULL, 0, y, 320, 80, pixels + y * AW_VIDEO_STRIDE, palette, false) ||
        !present_rect(NULL, 0, y+80, 320, 40, pixels + (y+80)*AW_VIDEO_STRIDE, palette, false)) return false;
    aw_display_compact *slot = pages_display->slot[seed_page];
    if (!slot->valid) return false;
    uint8_t band[AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE];
    for (unsigned i = 0; i < 10; ++i) {
        const unsigned n = seed_first / AW_VIDEO_BAND_ROWS + i;
        if (!store_read(NULL, external.size - seed_bytes + i*sizeof(band), band, sizeof(band)) ||
            !aw_display_band_store(slot, n, band)) return false;
        pages_display->identities[seed_page][n] = 0;
        pump(NULL);
    }
    memcpy(slot->palette, palette, sizeof(seed_palette));
    return true;
}
