#include "cs_stamp.h"
#include <stdarg.h>

enum { FIRST_EXIT = 2449, LAST_EXIT = 2453 };
static struct {
    uint32_t stamp, last_submit;
    unsigned bytes, slices, kind;
} exits[LAST_EXIT - FIRST_EXIT + 1];
static unsigned intro_frame, pending_frame, mode, before_pcm;
static bool stamp_error;
static uint32_t exit_scheduled, exit_wait, exit_present, exit_first_rect, exit_final_rect;

static void log_exit(const char *format, ...) {
    char line[96];
    va_list args;
    va_start(args, format);
    int n = services->format(line, sizeof(line), format, args);
    va_end(args);
    if (n > 0 && (unsigned)n < sizeof(line))
        services->call(MK61_SERVICE_DEBUG_WRITE, (unsigned)n, 0, 0, line);
}
static unsigned pcm_underruns(void) {
    mk61_service_audio r = {0};
    return services->call(MK61_SERVICE_AUDIO_STREAM, MK61_AUDIO_STATUS, 0, sizeof(r), &r) ? r.underruns
                                                                                          : UINT32_MAX;
}
static bool measuring(void) { return intro_frame >= FIRST_EXIT && intro_frame <= LAST_EXIT; }
static unsigned latches;
#ifdef AW_TRACE_HOST
extern void aw_host_check_pixels(const uint8_t *, const uint16_t *, unsigned);
static uint8_t deferred_pixels[AW_VIDEO_PAGE_BYTES];
static uint16_t deferred_palette[16];
static bool pending_check;
static void exit_host_pixels(const uint8_t *pixels, const uint16_t *palette, unsigned frame) {
    if (frame == 2450 && !exits[1].kind) {
        memcpy(deferred_pixels, pixels, sizeof(deferred_pixels));
        memcpy(deferred_palette, palette, sizeof(deferred_palette));
        pending_check = true;
    } else
        aw_host_check_pixels(pixels, palette, frame);
}
#endif
static void note_latch(uint32_t begin) {
    if (!measuring())
        return;
    /* SHOWs are ordered even when VM frame 2451 initiates the deferred 2450
     * latch. A fourth SHOW is a different physical path and must be audited. */
    if (latches >= 3) {
        stamp_error = true;
        return;
    }
    unsigned i = latches++;
    const uint32_t t = cs_stamp();
    if ((int32_t)(t - begin) < -2 || (int32_t)(exit_now() - t) < -2)
        stamp_error = true;
    exits[i].kind = 1;
    exits[i].stamp = t;
    pending_frame = 0;
#ifdef AW_TRACE_HOST
    if (i == 1 && pending_check) {
        aw_host_check_pixels(deferred_pixels, deferred_palette, 2450);
        pending_check = false;
    }
#endif
}
static void note_rect(unsigned bytes, uint32_t begin) {
    if (!measuring())
        return;
    unsigned i = intro_frame - FIRST_EXIT;
    exits[i].bytes += bytes;
    if (intro_frame == 2451) {
        if (!exit_first_rect) exit_first_rect = begin;
        exit_final_rect = exit_now();
    }
    if (pages_display->visible != pages_display->selected)
        return;
    exits[i].last_submit = begin;
    pending_frame = intro_frame;
}
/* Harvest a visible rectangle before the next frame changes CS. A same-page
 * SELECT is a pure queue-status check (returns 2 while DMA is pending).
 * Preserve the caller's ordinary busy path without blocking the VM. */
static unsigned harvest(void) {
    if (!pending_frame || pending_frame == intro_frame)
        return 1;
    const unsigned i = pending_frame - FIRST_EXIT;
    const uint32_t page = pages_display->selected;
    unsigned result =
        services->call(MK61_SERVICE_COLOR_DISPLAY, MK61_COLOR_PAGE_SELECT, 0, sizeof(page), (void *)&page);
    if (result == 1) {
        const uint32_t t = cs_stamp();
        if ((int32_t)(t - exits[i].last_submit) < -2 || (int32_t)(exit_now() - t) < -2)
            stamp_error = true;
        exits[i].stamp = t;
        exits[i].kind = 2;
        pending_frame = 0;
    }
    return result;
}
static bool fast_wait(unsigned slices) {
    int16_t discarded[AW_AUDIO_BLOCK];
    for (unsigned left = slices * 500u; left;) {
        unsigned n = left < AW_AUDIO_BLOCK ? left : AW_AUDIO_BLOCK;
        if (!aw_audio_render(audio, discarded, n))
            return false;
        left -= n;
        mk61_api->service();
    }
    return !input.quit && !pump_failed;
}
static void print_exit(void) {
    log_exit("EXIT WORK %u %u %u %u %u\n", exit_scheduled, exit_wait, exit_present, exit_first_rect, exit_final_rect);
    for (unsigned i = 0; i < sizeof(exits) / sizeof(exits[0]); ++i)
        log_exit("EXIT F %u %u %u %u %u\n", FIRST_EXIT + i, exits[i].slices, exits[i].kind, exits[i].stamp,
                 exits[i].bytes);
    log_exit("EXIT END %u %u %u\n", before_pcm, pcm_underruns(), (unsigned)stamp_error);
}
void exit_unknown_text(void) { stamp_error = true; }
