/* The submitted bytes and VM deadline are identical in both modes.
 * ARM timer and PIO counters wrap independently, so store unsigned deltas. */
typedef struct {
    uint32_t submit[3], cs[3], pack, writeback, service, sound, keys;
    unsigned count;
} burst;
static burst bursts[3], *tracking;
static bool batch;
static bool burst_frame(void) {
    return scan_frame >= 2475 && scan_frame <= 2477;
}
static burst *current_burst(void) { return &bursts[scan_frame - 2475]; }

static unsigned advance_ms;
#ifdef AW_BURST_PACED
static bool early_snapshot;
#endif
bool visible_cost(unsigned bytes, unsigned count) {
    if (scan_frame < SAMPLE_FIRST || scan_frame > SAMPLE_LAST) return false;
#ifdef AW_BURST_PACED
    /* With PSRAM writeback outside the timed interval, three separate
     * transfers cost about 2 ms less. Include the two preceding updates
     * of the same shape to avoid a timing step at the first spare write. */
#ifdef AW_BURST_BALANCED
    // Both arms pack ahead. Only the 7,488-byte update crosses the
    // seven-millisecond boundary when the per-rectangle cost changes.
    early_snapshot = scan_frame >= 2473 && scan_frame <= 2477 && count == 3;
    const unsigned charge = batch ? 2550u : 2500u;
#else
    early_snapshot = batch && scan_frame >= 2473 && scan_frame <= 2477 && count == 3;
    const unsigned charge = 2500u;
#endif
    const unsigned lead = (bytes + (early_snapshot ? charge : 4000u) * count) / 2160u;
    advance_ms = lead > 9u ? 9u : lead;
    if (!early_snapshot) return false;
    if (burst_frame()) current_burst()->pack = exit_now();
#else
    const unsigned lead = (bytes + 4000u * count) / 2160u;
    advance_ms = lead > 9u ? 9u : lead;
    if (!batch || !burst_frame() || count != 3) return false;
    current_burst()->pack = exit_now();
#endif
    return true;
}

static void burst_report(void) {
    for (unsigned j = 0; j < 3; ++j) {
        burst *r = &bursts[j];
        unsigned n = 2475 + j;
        report("RECT %u %u %u %u %u %u %u %u\n", n, r->count,
               r->submit[0], r->submit[1], r->submit[2],
               r->cs[0], r->cs[1], r->cs[2]);
        report("WORK %u %u %u %u %u %u\n", n, r->pack, r->writeback, r->service, r->sound, r->keys);
    }
}
