/* Diagnostic for the two extra operations provided by the GRAM test firmware. */
enum { GRAM_SPARE = MK61_COLOR_PAGES_BEGIN_V2 + 1, GRAM_REBASE };
static uint32_t gram_white, gram_early_y, gram_late_y, gram_written;
static uint16_t gram_palette[16];

static unsigned gram_command(unsigned command) {
    for (;;) {
        unsigned result = services->call(MK61_SERVICE_COLOR_DISPLAY, command, 0,
                                         sizeof(gram_white), &gram_white);
        if (result != 2 || input.quit || pump_failed) return result;
        pump(NULL);
    }
}

static bool gram_stage(unsigned n) {
    if (n == 2443) {
        gram_white = pages_display->visible;
        if (gram_white >= 2 || pages_display->solid[gram_white] != 1 ||
            file_size("AWG2451.BIN") != 25632 ||
            !file_read("AWG2451.BIN", 0, gram_palette, sizeof(gram_palette)) ||
            memcmp(gram_palette, expected_palette, sizeof(gram_palette))) return false;
    }
    const unsigned side = gram_command(GRAM_SPARE);
    if (side != 3 && side != 4) return false;
    gram_early_y = side == 3 ? 0u : 120u;
    gram_late_y = side == 3 ? 80u : 0u;
    aw_display_compact *slot = pages_display->slot[gram_white];
    const unsigned part = (side == 3 ? 0u : 4u) + n - 2443u;
    const unsigned size = 20u * AW_VIDEO_STRIDE;
    if (slot->scratch_bytes < size || !file_read("AWG2451.BIN", 32 + part * size, slot->scratch, size))
        return false;
    uint32_t hash = AW_STORM_HASH_INIT;
    for (unsigned i = 0; i < size; ++i) hash = aw_storm_hash_byte(hash, slot->scratch[i]);
    if (hash != expected_strips[part] ||
        !present_rect(NULL, 0, gram_early_y + gram_written, AW_VIDEO_WIDTH, 20, slot->scratch, gram_palette, false) ||
        !page_select(NULL, pages_display->selected)) return false;
    gram_written += 20;
    return true;
}
