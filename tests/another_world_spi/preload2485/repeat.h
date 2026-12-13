/* After showing 2483, its live INDEX4 pixels and the page's pending snapshot
 * already describe the same frame. Seed the opposite end with palette 23.
 * The panel copies an accepted strip before returning, so writeback of the
 * visible page and the next VM frame can run during this transfer. */
static bool stage85(unsigned page) {
    if (page != seed_page || !pages_display->pending_pixels) return SPARE_FAILURE;
    const aw_asset_entry *a = &assets->entries[vm->palette_id];
    if (!scan_palette(video, a->store_offset, a->size, 23, seed_palette)) return SPARE_FAILURE;
    unsigned side = scroll_control(MK61_COLOR_PAGE_SPARE, sizeof(page), &page);
    if (!side) return true;  /* A single-move driver can still time 2483. */
    if (side != (seed_first ? 3u : 4u)) return SPARE_FAILURE;
    seed_first = 120 - seed_first;
    const uint8_t *src = pages_display->pending_pixels + seed_first * AW_VIDEO_STRIDE;
    staged85 = present_rect(NULL, 0, seed_first, AW_VIDEO_WIDTH, 80, src, seed_palette, false);
    return staged85;
}
