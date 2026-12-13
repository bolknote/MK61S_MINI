/* REBASE is legal as soon as the other page has been shown. Start the
 * contiguous prefix from the live pixels in the next palette. Keep the
 * previous writeback bound to its own slot until pages_finish returns. */
static bool start_move(unsigned visible) {
    if (seed_rows != 80 || visible == seed_page || !pages_display->pending_pixels)
        return SPARE_FAILURE;
    if (scroll_control(MK61_COLOR_PAGE_REBASE, sizeof(seed_page), &seed_page) != 1)
        return SPARE_FAILURE;
    const unsigned y = seed_first ? 0 : 80;
    const uint8_t *src = pages_display->pending_pixels + y * AW_VIDEO_STRIDE;
    posting_ahead = true;
    bool ok = present_rect(NULL, 0, y, AW_VIDEO_WIDTH, head_rows(), src, seed_palette, false);
    posting_ahead = false;
    return ok;
}

/* Once the VM is done, compare the predicted rows against the actual
 * snapshot of the source page. If the two snapshots differed, the target
 * needs writeback even if the prediction turned out to be perfect. */
const aw_display_compact *head_source;
uint32_t head_refresh;
static bool finish_move(const uint8_t *pixels, const uint16_t *palette) {
    aw_display_pages *p = pages_display;
    if (seed_rows != 80 || seed_page == p->visible || memcmp(palette, seed_palette, sizeof(seed_palette)))
        return SPARE_FAILURE;
    const unsigned y = seed_first ? 0 : 80;
    const unsigned rows = candidate ? head_rows() : 80;
    if (!candidate) {
        if (scroll_control(MK61_COLOR_PAGE_REBASE, sizeof(seed_page), &seed_page) != 1)
            return SPARE_FAILURE;
        if (!present_rect(NULL, 0, y, AW_VIDEO_WIDTH, rows, pixels+y*AW_VIDEO_STRIDE, palette, false))
            return SPARE_FAILURE;
    }
    p->selected = seed_page;
    if (!present_rect(NULL, 0, y+rows, AW_VIDEO_WIDTH, 120-rows,
                      pixels+(y+rows)*AW_VIDEO_STRIDE, palette, false))
        return SPARE_FAILURE;
    if (candidate) {
        head_source = p->slot[p->visible];
        if (!head_source->valid || head_source->scratch != p->slot[seed_page]->scratch)
            return SPARE_FAILURE;
        for (unsigned i = y/AW_VIDEO_BAND_ROWS; i < (y+rows)/AW_VIDEO_BAND_ROWS; ++i) {
            uint32_t id = p->identities[p->visible][i];
            if (!id || id != p->identities[seed_page][i]) {
                head_refresh |= 1u << i;
                p->identities[seed_page][i] = id;
            }
        }
    }
    memcpy(p->slot[seed_page]->palette, palette, sizeof(seed_palette));
    return true;
}
