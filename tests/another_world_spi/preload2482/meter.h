#include "cs_stamp.h"
#include <stdarg.h>

enum { SAMPLE_FIRST = 2478, SAMPLE_LAST = 2486, SAMPLE_COUNT = 2 + SAMPLE_LAST - SAMPLE_FIRST + 1 };
static unsigned scan_frame, measured_pending, panel_write_page = 2, panel_visible_page = 2;
static bool measuring_spare, candidate, meter_error;
static uint32_t last_submit, pcm_before, rebases, deferred_windows;
static struct {
    uint32_t stamp, visible_bytes, hidden_bytes;
    unsigned kind, slices;
} samples[SAMPLE_COUNT];

static void report(const char *format, ...) {
    char text[100];
    va_list args;
    va_start(args, format);
    int n = services->format(text, sizeof(text), format, args);
    va_end(args);
    if (n > 0 && (unsigned)n < sizeof(text))
        services->call(MK61_SERVICE_DEBUG_WRITE, (unsigned)n, 0, 0, text);
}
static unsigned pcm_misses(void) {
    mk61_service_audio r = {0};
    return services->call(MK61_SERVICE_AUDIO_STREAM, MK61_AUDIO_STATUS, 0, sizeof(r), &r) ?
        r.underruns : UINT32_MAX;
}
static int sample_index(unsigned frame) {
    if (frame == 2452 || frame == 2453) return (int)frame - 2452;
    if (frame >= SAMPLE_FIRST && frame <= SAMPLE_LAST) return (int)frame - SAMPLE_FIRST + 2;
    return -1;
}
static void record_edge(unsigned sample, uint32_t start, unsigned kind) {
    uint32_t t = cs_stamp();
    if ((int32_t)(t - start) < -2 || (int32_t)(exit_now() - t) < -2) meter_error = true;
    samples[sample].stamp = t;
    samples[sample].kind = kind;
}
/* A same-page SELECT is side-effect-free on the wire and reports busy until
 * DMA completes. Harvest before any later command can change the CS pin.
 * Never fence between consecutive visible rectangles of the same frame. */
static unsigned harvest_edge(void) {
    if (!measured_pending) return 1;
    uint32_t page = panel_write_page;
    const unsigned r = services->call(MK61_SERVICE_COLOR_DISPLAY, MK61_COLOR_PAGE_SELECT, 0, sizeof(page), &page);
    if (r == 1) {
        record_edge(measured_pending - 1, last_submit, 2);
        measured_pending = 0;
    }
    return r;
}
static unsigned measured_panel(unsigned op, unsigned arg, unsigned size, void *payload) {
    const unsigned owner = op == MK61_COLOR_PRESENT && storm_exit.pending == EXIT_SEND_WINDOW ? 2452 : scan_frame;
    const int index = sample_index(owner);
    const bool visible = op == MK61_COLOR_PRESENT && !measuring_spare && panel_write_page == panel_visible_page;
    if (measured_pending && (!visible || index != (int)measured_pending - 1)) {
        unsigned r = harvest_edge();
        if (r != 1) return r;
    }
    const uint32_t start = index >= 0 ? exit_now() : 0;
    const unsigned r = services->call(MK61_SERVICE_COLOR_DISPLAY, op, arg, size, payload);
    if (op == MK61_COLOR_PAGE_SPARE && (r == 3 || r == 4)) {
        measuring_spare = true;
        panel_write_page = *(const uint32_t *)payload;
    }
    if (r != 1) return r;
    if (op == MK61_COLOR_PAGE_SELECT || op == MK61_COLOR_PAGE_REBASE) {
        panel_write_page = *(const uint32_t *)payload;
        measuring_spare = false;
        if (op == MK61_COLOR_PAGE_REBASE) ++rebases;
    } else if (op == MK61_COLOR_PAGE_SHOW) {
        const unsigned page = *(const uint32_t *)payload;
        if (page != panel_visible_page && index >= 0) record_edge((unsigned)index, start, 1);
        panel_visible_page = page;
    } else if (op == MK61_COLOR_PRESENT && index >= 0) {
        if (storm_exit.pending == EXIT_SEND_WINDOW) ++deferred_windows;
        const mk61_service_color_frame *f = payload;
        const unsigned bytes = (unsigned)f->width * f->height * 2;
        if (visible) {
            samples[index].visible_bytes += bytes;
            measured_pending = (unsigned)index + 1;
            last_submit = start;
        } else {
            samples[index].hidden_bytes += bytes;
        }
    }
    return r;
}

static bool fast_wait(unsigned slices) {
    int16_t block[AW_AUDIO_BLOCK];
    for (unsigned left = slices * 500; left;) {
        const unsigned n = left < AW_AUDIO_BLOCK ? left : AW_AUDIO_BLOCK;
        if (!aw_audio_render(audio, block, n)) return false;
        left -= n;
        mk61_api->service();
    }
    return !input.quit && !pump_failed;
}
