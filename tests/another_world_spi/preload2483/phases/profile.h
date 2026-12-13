/* Each interval starts at the preceding SHOW edge. Retired intro data is
 * available from 2482 onwards. Never print on the measured path. */
enum phase_tag {
    EDGE = 1, RELEASE, VM_WAIT, READY, REBASED, SELECT_BEGIN, SELECT_END,
    REQUEST, ACCEPT, TIMER_BEGIN, TIMER_END, SHOW_BEGIN, SHOWN
};
typedef struct {
    uint32_t tag, time, arg, selected, reads, writes, pumps, bands, copies, polygons;
} phase_event;
static bool tracing;
static unsigned event_count;
static phase_event totals;
enum { RETIRED_POINTS = offsetof(aw_display_storm, at) / sizeof(phase_event), EXTRA_POINTS = 16 };
static phase_event extra[EXTRA_POINTS];

static void *event_at(unsigned i) {
    if (i < RETIRED_POINTS) return (uint8_t *)storm + i * sizeof(phase_event);
    return &extra[i - RETIRED_POINTS];
}

static void point(unsigned tag, uint32_t arg) {
    if (!tracing) return;
    if (event_count >= RETIRED_POINTS + EXTRA_POINTS) {
        meter_error = true;
        return;
    }
    totals.time = exit_now();
    totals.selected = selected_ticks();
    totals.tag = tag;
    totals.arg = arg;
    memcpy(event_at(event_count++), &totals, sizeof(totals));
}

static void flip_event(uint32_t stamp) {
    if (scan_frame == 2482 || scan_frame == 2484) {
        if (storm->ready || storm_exit.pending) {
            meter_error = true;
            return;
        }
        tracing = true;
        point(EDGE, stamp);
    } else if (tracing) {
        point(SHOWN, stamp);
        tracing = false;
    }
}

static void report_events(void) {
    for (unsigned i = 0; i < event_count; ++i) {
        phase_event e;
        memcpy(&e, event_at(i), sizeof(e));
        report("OP %u %u %u %u %u %u %u %u %u %u\n", e.tag, e.time, e.arg, e.selected,
               e.reads, e.writes, e.pumps, e.bands, e.copies, e.polygons);
    }
}

/* Inclusive counters. A band write or a VM operation can itself call the
 * PSRAM service. The host subtracts boundaries, never sums nested counters. */
uint32_t operation_start(void) { return tracing ? exit_now() : 0; }
void operation_end(unsigned which, uint32_t start) {
    if (!tracing) return;
    uint32_t elapsed = exit_now() - start;
    if (which == 0) totals.bands += elapsed;
    if (which == 1) totals.copies += elapsed;
    if (which == 2) totals.polygons += elapsed;
}
