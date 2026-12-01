/* Four known windows for the single verified 2452 → 2453 pair. The binding is
 * consumed at the very next present so it cannot survive a page reassignment. */
static aw_display_compact *windows_target;
static uint32_t windows_previous_hash;
static uint32_t windows_ids[AW_VIDEO_BANDS];
static uint16_t windows_palette[16];
static unsigned windows_used, windows_reads, windows_bytes, windows_rects;
static bool windows_tracking;
extern bool windows_snapshot(aw_display_compact *, const uint8_t *, const uint16_t *);

static void bind_windows(const uint16_t *palette, const uint32_t *ids) {
    unsigned page = pages_display->visible;
    if (page >= 2 || page != pages_display->selected || !q52_used ||
        pages_display->pending_pixels || pages_display->pending_bands) return;
    aw_display_compact *slot = pages_display->slot[page];
    uint32_t expected = 0xb1ba4957u;
#ifdef AW_TRACE_HOST
    expected ^= getenv("W53_BAD_OLD") != NULL;
#endif
    if (!slot->valid || windows_previous_hash != expected ||
        memcmp(slot->palette, palette, sizeof(windows_palette)) ||
        memcmp(pages_display->identities[page], ids, sizeof(windows_ids))) return;
    windows_target = slot;
    memcpy(windows_palette, palette, sizeof(windows_palette));
    memcpy(windows_ids, ids, sizeof(windows_ids));
}

bool windows_match(aw_display_compact *slot, const uint8_t *pixels, const uint16_t *palette) {
    unsigned page = pages_display->visible;
#ifdef AW_TRACE_HOST
    if (getenv("W53_CONTROL")) return false;
#endif
    return windows_tracking && slot == windows_target && slot->valid &&
        page < 2 && page == pages_display->selected && pages_display->slot[page] == slot &&
        !pages_display->pending_bands && pages_display->pending_pixels == pixels &&
        !memcmp(windows_ids, pages_display->identities[page], sizeof(windows_ids)) &&
        !memcmp(windows_palette, slot->palette, sizeof(windows_palette)) &&
        !memcmp(windows_palette, palette, sizeof(windows_palette)) &&
        aw_storm_frame_hash(pixels, palette) == 0xd732ab3fu;
}

void windows_read(unsigned bytes) {
    if (windows_tracking) { ++windows_reads; windows_bytes += bytes; }
}

void windows_applied(void) { ++windows_used; }
