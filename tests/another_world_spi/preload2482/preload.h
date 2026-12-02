/* Seed the inactive LCD page with live INDEX4 strips in the upcoming palette.
 * Its ordinary PSRAM snapshot describes exactly the pixels sent, including
 * strips taken from different frames. The usual renderer corrects the
 * remaining animation before presenting the page. */
static struct {
    uint16_t palette[16];
    unsigned page, bands, bytes, groups;
    bool abandoned;
} preload;

static bool preload_wait(void *ctx) {
    const unsigned visible = pages_display->visible;
    if (preload.abandoned || visible > 1 || visible != pages_display->selected)
        return wait_for_frame(NULL);
    const unsigned hidden = visible ^ 1u;
    aw_display_compact *slot = pages_display->slot[hidden];
    const uint8_t *pixels = ctx;
    const uint32_t *ids = aw_video_band_identities(video);
    if (scan_frame == 2479) {
        const aw_asset_entry *asset = &assets->entries[vm->palette_id];
        if (!scan_palette(video, asset->store_offset, asset->size, 24, preload.palette))
            return false;
        preload.page = hidden;
        slot->valid = false;
        pages_display->solid[hidden] = -1;
    }
    if (preload.page != hidden || !ids || (scan_frame > 2479 && !preload.bands)) {
        preload.abandoned = true;
        return wait_for_frame(NULL);
    }
    const unsigned end = scan_frame == 2481 ? AW_VIDEO_BANDS : (scan_frame - 2478) * 8;
    const unsigned y = preload.bands * AW_VIDEO_BAND_ROWS;
    const unsigned rows = (end - preload.bands) * AW_VIDEO_BAND_ROWS;
    if (!page_select(NULL, hidden)) return false;
    /* Keep pages_display->selected bound to the visible snapshot while its
     * pending writeback runs. Only the hardware write target changes here. */
    if (!present_rect(NULL, 0, y, AW_VIDEO_WIDTH, rows, pixels + y * AW_VIDEO_STRIDE,
                      preload.palette, false)) return false;
    for (unsigned band = preload.bands; band < end; ++band) {
        if (!aw_display_band_store(slot, band, pixels + band * AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE))
            return false;
        pages_display->identities[hidden][band] = ids[band];
        pump(NULL);
    }
    if (!page_select(NULL, visible)) return false;
    preload.bands = end;
    preload.bytes += rows * AW_VIDEO_WIDTH * 2;
    ++preload.groups;
    if (end == AW_VIDEO_BANDS) {
        memcpy(slot->palette, preload.palette, sizeof(slot->palette));
        slot->valid = true;
    }
    return wait_for_frame(NULL);
}
