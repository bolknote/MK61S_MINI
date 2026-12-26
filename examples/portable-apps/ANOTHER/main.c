#include "mk61_app.h"
#include "audio.h"
#include "display.h"
#include "display_compact.h"
#include "display_pages.h"
#include "display_plan.h"
#include "display_storm.h"
#include "pacing.h"
#include "prepared.h"
#include "text.h"
#include <stddef.h>
#include <string.h>

#define EXTERNAL_BYTES (2u * 1024u * 1024u)
#if AW_PLAN_BYTES
const aw_display_plan *aw_plan_ref;
#endif
static const char storm_cache[] = "AWSTORM.BIN";
static const mk61_app_services *services;
/* Keep only the address and release handle between buffer service calls. */
typedef struct { uint8_t *data; uint32_t handle; } direct_buffer;
static direct_buffer screen, previous_frame, background_cache, background_tail;
static aw_assets *assets;
static aw_video *video;
static aw_display_compact *compact_display;
static aw_display_pages *pages_display;
static aw_display_storm *storm;
static aw_vm *vm;
static aw_audio *audio;
static aw_input input;
static int16_t *pending;
static unsigned pending_at, pending_count;
static uint32_t next_keys, next_audio, last_frame;
static bool audio_open, first_strip, pump_failed, compact_ready, pages_ready;
static bool scroll_ready, scroll_disabled, pages_available;
static unsigned scroll_offset;
static int16_t previous_shake;
static void pump(void *ctx);

enum { EXIT_BLACK = 2450, EXIT_COLOR, EXIT_SMALL, EXIT_WINDOWS, EXIT_LAST = 2460,
       EXIT_STRIP = 20,
       EXIT_ROWS = EXIT_STRIP * 4, EXIT_BYTES = 44 * 53 / 2 };
enum exit_job { EXIT_IDLE, EXIT_SHOW_BLACK, EXIT_SEND_WINDOW };
enum { EXIT_FILE = AW_STORM_PALETTE_BYTES + 2 * EXIT_ROWS * AW_VIDEO_STRIDE };
struct exit_state {
    uint32_t deadline, strip_hash;
    uint16_t palette[16], frame;
    uint8_t white_page, first_row, staged_rows, bound_page;
    uint8_t clip_after, predicted_fill;
    enum exit_job pending;
    bool extra_moves, enabled, clipping, capture, saved, failed;
};
struct app_state {
    struct exit_state storm_exit;
    mk61_service_buffer external;
    aw_storm_output storm_lcd;
    uint8_t previous[32];
};
static struct app_state *app;
static const char exit_cache[] = "AWEXIT.BIN";
/* After the storm decoder retires, only its counters, flags and tail remain
 * live. Its prefix can hold the visible window until the LCD accepts it. */
_Static_assert(EXIT_BYTES <= offsetof(aw_display_storm, at), "retired storm cache too small");

static unsigned try_rect(void *ctx, unsigned x, unsigned y, unsigned width, unsigned height,
                         const uint8_t *pixels, const uint16_t *palette, bool clear);

static uint32_t panel_call(unsigned op, unsigned bytes, void *request);

/* Share the stop check across the VM, LCD and audio wait loops. */
static bool running(void) {
    return !input.quit && !pump_failed;
}

static bool flush_exit_job(bool block) {
    while (app->storm_exit.pending) {
        if (!running()) return false;
        if ((int32_t)(mk61_api->millis_ms() - app->storm_exit.deadline) >= 0) {
            unsigned result;
            if (app->storm_exit.pending == EXIT_SHOW_BLACK) {
                uint32_t page = app->storm_exit.white_page ^ 1u;
                result = panel_call(MK61_COLOR_PAGE_SHOW, sizeof(page), &page);
                if (result == 1) pages_display->visible = page;
            } else {
                result = try_rect(NULL, 170, 147, 44, 53, (const uint8_t *)storm, app->storm_exit.palette, false);
            }
            if (result != 2) {
                app->storm_exit.pending = EXIT_IDLE;
                app->storm_exit.failed = result != 1;
                return result == 1;
            }
        }
        if (!block) break;
        pump(NULL);
    }
    return true;
}

/* Keep the service number and the unused argument out of each Thumb call site. */
static uint32_t panel_call(unsigned op, unsigned bytes, void *request) {
    return services->call(MK61_SERVICE_COLOR_DISPLAY, op, 0, bytes, request);
}
static uint32_t audio_call(unsigned op, mk61_service_audio *request) {
    return services->call(MK61_SERVICE_AUDIO_STREAM, op, 0, request ? sizeof(*request) : 0, request);
}

static void release_direct(direct_buffer *buffer) {
    if (buffer->handle) mk61_app_buffer_release(services, buffer->handle);
    *buffer = (direct_buffer){0};
}
static bool acquire_direct(direct_buffer *buffer, unsigned bytes) {
    mk61_service_buffer r;
    if (mk61_app_buffer_acquire(services, bytes, MK61_BUFFER_DIRECT, &r) && r.data) {
        *buffer = (direct_buffer){r.data, r.handle};
        return true;
    }
    if (r.handle) mk61_app_buffer_release(services, r.handle);
    return false;
}
static bool acquire_frames(bool *paired) {
    if (acquire_direct(&screen, 2 * AW_VIDEO_PAGE_BYTES)) {
        *paired = true; previous_frame.data = screen.data + AW_VIDEO_PAGE_BYTES; return true;
    }
    if (!acquire_direct(&screen, AW_VIDEO_PAGE_BYTES)) return false;
    (void)acquire_direct(&previous_frame, AW_VIDEO_PAGE_BYTES);
    return true;
}
static void drop_background(void) {
    video->background = video->background_tail = NULL;
    video->background_valid = video->background_attempted = false;
    release_direct(&background_tail);
    release_direct(&background_cache);
}
static bool file_read(const char *path, uint32_t offset, void *out, uint32_t size) {
    mk61_service_file_bytes r = {path, out, offset, size};
    return services->call(MK61_SERVICE_FILE_BYTES, MK61_FILE_BYTES_READ, 0, sizeof(r), &r) != 0;
}
static uint32_t file_size(const char *path) {
    mk61_service_file_info info;
    mk61_service_file_bytes request = {path, &info, 0, sizeof(info)};
    return services->call(MK61_SERVICE_FILE_BYTES, MK61_FILE_BYTES_STAT, 0, sizeof(request), &request) &&
        !info.directory ? info.size : 0;
}
static bool acquire_external(void) {
    static const uint32_t reserve[] = {
        0,
        AW_VIDEO_PAGE_BYTES,
        AW_VIDEO_PAGE_BYTES + AW_STORM_IDLE_RETURN_RESERVE,
        AW_VIDEO_PAGE_BYTES + AW_STORM_IDLE_RETURN_RESERVE + AW_STORM_TAIL_RESERVE,
        (1 + AW_STORM_SCENES) * AW_VIDEO_PAGE_BYTES + AW_STORM_IDLE_RETURN_RESERVE + AW_STORM_TAIL_RESERVE,
    };
    char magic[4];
    unsigned tier = 0;
    if (file_read(storm_cache, 0, magic, sizeof(magic)) && !memcmp(magic, "AWS", 3) &&
        magic[3] >= '3' && magic[3] <= '6') tier = (unsigned)(magic[3] - '2');
    for (;;) {
        if (mk61_app_buffer_acquire(services, EXTERNAL_BYTES + reserve[tier], MK61_BUFFER_EXTERNAL, &app->external))
            return true;
        if (!tier) return false;
        --tier;
    }
}
static bool bank_read(void *ctx, uint8_t bank, uint32_t offset, void *out, uint32_t size) {
    (void)ctx; static const char hex[] = "0123456789ABCDEF";
    char path[] = "BANK00"; path[4] = hex[bank >> 4]; path[5] = hex[bank & 15];
    if (audio_open) pump(NULL);
    const bool ok = file_read(path, offset, out, size);
    if (audio_open) pump(NULL); else mk61_api->service();
    return ok && !pump_failed;
}
static bool prepared_read(void *ctx, uint32_t offset, void *out, uint32_t size) {
    (void)ctx;
    return file_read("AWCACHE.BIN", offset, out, size);
}
static bool store_io(unsigned op, uint32_t offset, void *data, uint32_t size) {
    mk61_service_buffer r = mk61_app_buffer_request();
    r.handle = app->external.handle; r.offset = offset; r.data = data; r.size = size;
    return services->call(MK61_SERVICE_BUFFER, op, 0, sizeof(r), &r) != 0;
}
static bool store_read(void *ctx, uint32_t offset, void *out, uint32_t size) {
    (void)ctx;
    return store_io(MK61_BUFFER_READ, offset, out, size);
}
static bool store_write(void *ctx, uint32_t offset, const void *in, uint32_t size) {
    (void)ctx;
    return store_io(MK61_BUFFER_WRITE, offset, (void *)in, size);
}
static bool pressed(const uint8_t *map, unsigned key) { return (map[key / 8] & (1u << (key & 7))) != 0; }
static bool letter(const uint8_t *map, unsigned c) { return pressed(map, c) || pressed(map, c - 32); }
static void poll_keys(void) {
    uint8_t keys[32];
    const uint32_t now = mk61_api->millis_ms();
    if ((int32_t)(now - next_keys) < 0) return;
    next_keys = now + 20;
    if (!services->call(MK61_SERVICE_KEYBOARD, MK61_SERVICE_KEY_BITMAP, sizeof(keys), 0, keys)) {
        pump_failed = true; return;
    }
    input.directions = 0;
    if (pressed(keys, 0xB4)) input.directions |= AW_INPUT_LEFT;
    if (pressed(keys, 0xB7)) input.directions |= AW_INPUT_RIGHT;
    if (pressed(keys, 0xB5)) input.directions |= AW_INPUT_UP;
    if (pressed(keys, 0xB6)) input.directions |= AW_INPUT_DOWN;
    input.button = pressed(keys, ' ') || pressed(keys, '\r') || pressed(keys, '\n');
    if ((pressed(keys, 0x1B) || pressed(keys, 0xB1) || pressed(keys, 0x90)) &&
        !(pressed(app->previous, 0x1B) || pressed(app->previous, 0xB1) || pressed(app->previous, 0x90))) input.quit = true;
    for (unsigned c = 'a'; c <= 'z'; ++c) if (letter(keys, c) && !letter(app->previous, c)) {
        if (c == 'c' && vm->part != AW_VM_LAST_PART) input.code = true;
        else input.last_char = (uint8_t)c;
        break;
    }
    if ((pressed(keys, 8) || pressed(keys, 127)) && !(pressed(app->previous, 8) || pressed(app->previous, 127))) input.last_char = 8;
    memcpy(app->previous, keys, sizeof(keys));
}
static void audio_pump(void) {
    if (!audio_open || pump_failed) return;
    const uint32_t now = mk61_api->millis_ms();
    if ((int32_t)(now - next_audio) < 0) return;
    next_audio = now + 2;
    mk61_service_audio r = {0};
    if (!audio_call(MK61_AUDIO_STATUS, &r)) { pump_failed = true; return; }
    for (unsigned blocks = 0; blocks < 9 && r.queued < 1000; ++blocks) {
        if (pending_at == pending_count) {
            if (!aw_audio_render(audio, pending, AW_AUDIO_BLOCK)) { pump_failed = true; return; }
            pending_at = 0; pending_count = AW_AUDIO_BLOCK;
        }
        r.samples = pending + pending_at; r.count = pending_count - pending_at;
        if (!audio_call(MK61_AUDIO_WRITE, &r)) { pump_failed = true; return; }
        pending_at += r.count;
        if (pending_at != pending_count) return;
    }
}
static void pump(void *ctx) {
    (void)ctx; mk61_api->service(); audio_pump(); poll_keys();
    if (app->storm_exit.pending) (void)flush_exit_job(false);
    if (pages_ready && storm->ready && (storm->pending < AW_STORM_FRAMES || storm->prelude.uploading ||
                                       storm->prelude.idle_return.active ||
                                       (storm->tail.active && (storm->tail.latch_pending || storm->tail.visible_pending ||
                                        storm->tail.black_rows < storm->tail.row_limit))) &&
        vm->part == AW_STORM_PART && running())
        aw_storm_pump(storm, pages_display, &app->storm_lcd, NULL);
}
static bool storm_read(void *ctx, uint32_t offset, void *out, uint32_t size) {
    (void)ctx;
    const bool ok = file_read(storm_cache, offset, out, size);
    pump(NULL);
    return ok && running();
}
enum {
    BITMAP_BYTES = 12800, PACKED_BYTES = 4096,
    BAND_BYTES = AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE, STAGED_BANDS = BITMAP_BYTES / BAND_BYTES
};
_Static_assert(15 + STAGED_BANDS <= AW_VIDEO_BANDS, "staged scenery must fit the last page");
static uint32_t scenery_token;
static unsigned staged_bands;
static unsigned scratch_call(unsigned op, unsigned offset, unsigned bytes, uint8_t *data) {
    mk61_service_color_scratch request = {scenery_token, offset, bytes, data};
    return panel_call(op, sizeof(request), &request);
}
static void release_scenery(void) {
    if (scenery_token) (void)scratch_call(MK61_COLOR_SCRATCH_RELEASE, 0, 0, NULL);
    scenery_token = staged_bands = 0;
}

/* During pool gameplay the two LCD page descriptors, storm decoder and
 * text tables are dormant. Save their shared tail in the unused page-3
 * compression slot. Restore it before *any* text or part change, including
 * an interrupted intro. The live band identities are outside this region. */
static uint32_t workspace_store(void) {
    return compact_display->external_base + AW_VIDEO_PAGE_BYTES;
}
static bool restore_workspace(void) {
    aw_display_compact *d = compact_display;
    release_scenery();
    vm->packed = NULL;
    d->valid = false;
    d->capacity = d->scratch_bytes = (uint8_t *)pages_display - d->previous;
    if (!aw_assets_read_direct(assets, workspace_store(), pages_display, BITMAP_BYTES - d->capacity)) return false;
    vm->restore_workspace = NULL;
    return true;
}
static bool borrow_workspace(void) {
    aw_display_compact *d = compact_display;
    if (!pages_available || video->page3_packed_capacity || d->previous + d->capacity != (uint8_t *)pages_display ||
        d->capacity < BITMAP_BYTES - AW_VIDEO_PAGE3_PACKED_BYTES) return true;
    if (!aw_assets_write_direct(assets, workspace_store(), pages_display, BITMAP_BYTES - d->capacity)) return false;
    vm->restore_workspace = restore_workspace;
    d->capacity = d->scratch_bytes = BITMAP_BYTES;
    return true;
}

/* Ten dense bands can be copied directly from the shell's revocable
 * scratch. Keep the whole packed stream even when the loan succeeds. */
static unsigned first_band(void) { return vm->backdrop_scene == 1 ? 12 : 15; }
static bool unpack_scenery(uint8_t *pixels) {
    const unsigned first = first_band();
    const unsigned ready = staged_bands && scratch_call(MK61_COLOR_SCRATCH_READ, 0,
        staged_bands * BAND_BYTES, pixels + first * BAND_BYTES) ? staged_bands : 0;
    return aw_unpack_scenery(vm->packed, vm->packed_bytes, pixels, first, ready);
}
static void pack_scenery(void) {
    aw_display_compact *d = compact_display;
    if (!vm->packed) {
        if (!d->external && d->offsets[AW_VIDEO_HEIGHT] > BITMAP_BYTES - PACKED_BYTES) return;
        vm->packed = d->previous + BITMAP_BYTES - PACKED_BYTES;
        vm->unpack = unpack_scenery;
        vm->packed_bands = vm->packed_bytes = 0;
        staged_bands = 0;
    }
    uint8_t raw[BAND_BYTES];
    for (unsigned i = 0; i < 2 && vm->packed_bands < AW_VIDEO_BANDS; ++i) {
        const unsigned band = vm->packed_bands;
        if (!aw_assets_read_direct(assets, vm->backdrop + band * BAND_BYTES, raw, sizeof(raw))) {
            pump_failed = true;
            return;
        }
        const unsigned n = aw_pack_scenery_band(raw, vm->packed + vm->packed_bytes, PACKED_BYTES - vm->packed_bytes);
        if (!n) { vm->packed_bands = UINT8_MAX; return; }
        if (band == first_band() && !scenery_token)
            scenery_token = scratch_call(MK61_COLOR_SCRATCH_BEGIN, 0, STAGED_BANDS * BAND_BYTES, NULL);
        if (scenery_token && staged_bands < STAGED_BANDS && band == first_band() + staged_bands) {
            if (scratch_call(MK61_COLOR_SCRATCH_WRITE, staged_bands * BAND_BYTES, BAND_BYTES, raw)) ++staged_bands;
            else release_scenery();
        }
        vm->packed_bytes += n;
        ++vm->packed_bands;
    }
}
static bool wait_for_frame_lead(void *ctx, unsigned lead_ms) {
    (void)ctx;
    const uint32_t deadline = last_frame - lead_ms;
    /* During gameplay the second LCD page is idle. Rasterize one strip of
     * its next backdrop into the unused tail of the previous-frame buffer. */
    aw_display_compact *d = compact_display;
    if (scroll_ready && pages_available && vm->part == AW_POOL_PART && d->valid &&
        (int32_t)(deadline - mk61_api->millis_ms()) >= 18) {
        const unsigned strip_bytes = AW_BACKDROP_ROWS * AW_VIDEO_STRIDE;
        if (!vm->backdrop && d->capacity >= strip_bytes &&
            (d->external || d->offsets[AW_VIDEO_HEIGHT] <= d->capacity - strip_bytes))
            aw_vm_prepare_backdrop(vm, workspace_store() + AW_VIDEO_PAGE3_PACKED_BYTES,
                                   d->previous + d->capacity - strip_bytes);
        else if (vm->restore_workspace && vm->backdrop_scene && vm->backdrop_rows == AW_VIDEO_HEIGHT)
            pack_scenery();
        else if (vm->backdrop == UINT32_MAX) release_scenery();
    }
    /* A scene change can evict both live VM pages. Publish two dirty
     * bands at a time in idle slots before the storm's own DMA schedule. */
    const bool writeback = scroll_ready || (pages_ready && vm->part == AW_STORM_PART &&
                                            storm->ready && storm->at + AW_STORM_IDLE_LEAD <= storm->first);
    while ((int32_t)(mk61_api->millis_ms() - deadline) < 0 && running()) {
        pump(NULL);
        if (writeback && (int32_t)(deadline - mk61_api->millis_ms()) >= 3 &&
            !aw_video_write_one(video)) return false;
        /* Leave room for a storage operation and the audio/input pump. */
        if (running() && (int32_t)(deadline - mk61_api->millis_ms()) >= 12 &&
            !aw_assets_prefetch_step(assets)) pump_failed = true;
    }
    return running();
}
/* The last hidden storm page is ready before its scheduled flip. Preserve
 * its VM page during that wait, before the next copy evicts it from SRAM. */
static bool wait_for_storm_125(void *ctx, unsigned lead_ms) {
    if (storm->tail.active && lead_ms) {
        lead_ms += 5;
    } else if (!lead_ms && !storm->tail.active && pages_display->selected != pages_display->visible &&
               storm->at == storm->first + AW_STORM_WARM_FRAMES + AW_STORM_FRAMES &&
               !aw_video_write_displayed(video, 11)) {
        return false;
    }
    return wait_for_frame_lead(ctx, lead_ms);
}
static bool wait_for_frame(void *ctx) { return wait_for_frame_lead(ctx, 0); }
static bool wait_before_storm(void *ctx) { return wait_for_frame_lead(ctx, AW_STORM_ANCHOR_LEAD_MS); }
static bool frame_wait(void *ctx, unsigned slices) {
    last_frame = aw_frame_deadline(last_frame, mk61_api->millis_ms(), slices);
    /* Two-page output can prepare the image before its display deadline. */
    return pages_ready || scroll_ready ? running() : wait_for_frame(ctx);
}
static unsigned try_rect(void *ctx, unsigned x, unsigned y, unsigned width, unsigned height,
                         const uint8_t *pixels, const uint16_t *palette, bool clear) {
    (void)ctx;
    mk61_service_color_frame frame = {0};
    frame.x = (uint16_t)x; frame.y = (uint16_t)(60 + y);
    frame.width = (uint16_t)width; frame.height = (uint16_t)height; frame.background = 0;
    frame.pixels = pixels; frame.pixel_bytes = width * height / 2;
    frame.format = MK61_COLOR_INDEX4 | (clear ? 0 : MK61_COLOR_PRESERVE_OUTSIDE);
    memcpy(frame.palette, palette, sizeof(frame.palette));
    const unsigned result = panel_call(MK61_COLOR_PRESENT, sizeof(frame), &frame);
    if (result == 1 && pages_ready && storm->tail.writeback_batches &&
        !aw_video_write_displayed(video, storm->tail.writeback_batches)) return 0;
    return result;
}
/* The next background copy evicts the displayed VM page on
 * steps 2352-2378. While a transfer is in flight, finish the LCD snapshot first,
 * then publish at most two changed VM bands per remaining busy poll. */
static bool drain_display(void) {
    if (pages_display->pending_bands) return aw_display_pages_write_one(pages_display);
    const unsigned n = app->storm_exit.frame;
    const bool burst = n >= 2352 && n <= 2378;
    return !burst || vm->part != AW_STORM_PART || aw_video_write_displayed(video, 1);
}
static bool present_rect(void *ctx, unsigned x, unsigned y, unsigned width, unsigned height,
                         const uint8_t *pixels, const uint16_t *palette, bool clear) {
    for (;;) {
        const unsigned result = try_rect(ctx, x, y, width, height, pixels, palette, clear);
        if (result == 1) break;
        if (result != 2 || !running()) return false;
        if (pages_ready) {
            /* A cached rectangle can occupy the encoder's scratch band
             * until the panel accepts the retry. */
            bool safe = true;
            if (pages_display->pending_bands) {
                const aw_display_compact *slot = pages_display->slot[pages_display->selected];
                safe = pixels != slot->scratch ||
                       width * height / 2 + AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE <= slot->scratch_bytes;
            }
            if (safe && !drain_display()) return false;
        }
        if (scroll_ready && !aw_video_write_one(video)) return false;
        pump(NULL);
    }
    pump(NULL);
    return running();
}
static unsigned scroll_control(unsigned operation, unsigned bytes, void *request) {
    for (;;) {
        const unsigned result = panel_call(operation, bytes, request);
        if (result != 2 || !running()) return result == 2 ? 0 : result;
        if ((operation == MK61_COLOR_PAGE_SHOW ||
             (operation == MK61_COLOR_PAGE_SELECT && !pages_display->pending_bands)) && !drain_display()) return 0;
        pump(NULL);
    }
}
static bool page_control(unsigned operation, unsigned page) {
    uint32_t value = page;
    return scroll_control(operation, sizeof(value), &value) == 1;
}
static bool page_select(void *ctx, unsigned page) { (void)ctx; return page_control(MK61_COLOR_PAGE_SELECT, page); }
static unsigned try_select(void *ctx, unsigned page) {
    (void)ctx;
    const uint32_t value = page;
    return panel_call(MK61_COLOR_PAGE_SELECT, sizeof(value), (void *)&value);
}
static bool page_show(void *ctx, unsigned page) { (void)ctx; return page_control(MK61_COLOR_PAGE_SHOW, page); }
static uint32_t display_deadline(void *ctx) { (void)ctx; return last_frame; }
static unsigned page_latch_at(void *ctx, unsigned page, uint32_t deadline, bool block) {
    uint32_t value = page;
    do {
        if ((int32_t)(mk61_api->millis_ms() - deadline) >= 0) {
            const unsigned result = panel_call(MK61_COLOR_PAGE_SHOW, sizeof(value), &value);
            if (result != 2) return result;
        }
        if (!block) return 2;
        if (!running()) return 0;
        pump(ctx);
    } while (true);
}
static bool page_rect(void *ctx, unsigned x, unsigned y, unsigned width, unsigned height,
                      const uint8_t *pixels, const uint16_t *palette, bool clear) {
    /* A moved page can already have an exact suffix in GRAM. */
    if (app->storm_exit.clip_after) {
        if (y >= app->storm_exit.clip_after) return true;
        if (y + height > app->storm_exit.clip_after) height = app->storm_exit.clip_after - y;
    }
    (void)clear;
    if (app->storm_exit.clipping) {
        if (x || width != AW_VIDEO_WIDTH || pages_display->selected != app->storm_exit.white_page) return false;
        const unsigned start = app->storm_exit.first_row ? 0 : EXIT_ROWS;
        const unsigned end = start + AW_VIDEO_HEIGHT - EXIT_ROWS;
        const unsigned top = y > start ? y : start;
        const unsigned bottom = y + height < end ? y + height : end;
        if (bottom <= top) return true;
        pixels += (top - y) * AW_VIDEO_STRIDE;
        y = top;
        height = bottom - top;
    }
    if (app->storm_exit.capture) {
        if (!app->storm_exit.saved && x == 170 && y == 147 && width == 44 && height == 53 &&
            pages_display->selected == pages_display->visible) {
            memcpy(storm, pixels, EXIT_BYTES);
            memcpy(app->storm_exit.palette, palette, sizeof(app->storm_exit.palette));
            app->storm_exit.deadline = last_frame - 4;
            app->storm_exit.pending = EXIT_SEND_WINDOW;
            app->storm_exit.saved = true;
            return true;
        }
        app->storm_exit.capture = app->storm_exit.saved = false;
        if (!flush_exit_job(true) || !wait_for_frame(ctx)) return false;
    }
    return present_rect(ctx, x, y, width, height, pixels, palette, false);
}
static bool end_pages(void) {
    return scroll_control(MK61_COLOR_PAGES_END, 0, NULL) == 1;
}
static bool begin_pages(uint32_t base) {
    if (!aw_display_pages_init(pages_display, compact_display, base)) return false;
    mk61_service_color_pages config = {60, AW_VIDEO_HEIGHT};
    return scroll_control(MK61_COLOR_PAGES_BEGIN_V2, sizeof(config), &config) == 1;
}
static bool restore_pages(void) {
    if (vm->restore_workspace && !restore_workspace()) return false;
    vm->backdrop = 0; vm->backdrop_rows = 0;
    compact_display->valid = false;
    return pages_available && begin_pages(pages_display->second.external_base);
}
static uint32_t set_panel_clock(void) {
    uint32_t spi_hz = 24000000;
    return panel_call(MK61_COLOR_SPI_HZ, sizeof(spi_hz), &spi_hz);
}
static bool end_scroll(void) {
    if (scroll_control(MK61_COLOR_END, 0, NULL) != 1) return false;
    (void)set_panel_clock();
    scroll_ready = false;
    compact_display->valid = false;
    return true;
}
static unsigned spare_command(unsigned operation) {
    uint32_t page = app->storm_exit.white_page;
    return scroll_control(operation, sizeof(page), &page);
}
static uint32_t strip_hash(uint32_t hash, const uint8_t *pixels, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) hash = aw_storm_hash_byte(hash, pixels[i]);
    return hash;
}
/* Only unscanned GRAM is modified before REBASE. Always restore the normal
 * write selection, including after a truncated or unreadable cache file. */
static bool stage_exit_strip(unsigned base) {
    struct exit_state *e = &app->storm_exit;
    const unsigned size = EXIT_STRIP * AW_VIDEO_STRIDE;
    /* The original single-move driver predates COLOR_SCRATCH.
     * Reserve its only move for 2451. On later drivers a successful
     * scratch probe is a hint only. Check SPARE and REBASE every time. */
    if (e->frame == 2300) {
        scenery_token = scratch_call(MK61_COLOR_SCRATCH_BEGIN, 0, sizeof(e->palette), NULL);
        if (!scenery_token) {
            e->extra_moves = false;
            return true;
        }
        release_scenery();
    }
    if (!e->staged_rows) {
        e->white_page = pages_display->visible;
        if (e->white_page > 1 || (!base && pages_display->solid[e->white_page] != 1) ||
            !file_read(exit_cache, base, e->palette, sizeof(e->palette))) {
            e->enabled = false;
            return true;
        }
        e->strip_hash = AW_STORM_HASH_INIT;
    }
    const unsigned side = spare_command(MK61_COLOR_PAGE_SPARE);
    if (side != 3 && side != 4) {
        e->enabled = false;
        return true;
    }
    const unsigned first_row = side == 3 ? 0 : AW_VIDEO_HEIGHT - EXIT_ROWS;
    if (e->staged_rows && e->first_row != first_row) {
        e->enabled = false;
        return page_select(NULL, pages_display->selected);
    }
    e->first_row = first_row;
    aw_display_compact *slot = pages_display->slot[e->white_page];
    const unsigned offset = (side == 3 ? 0 : EXIT_ROWS) + e->staged_rows;
    if (!file_read(exit_cache, base + sizeof(e->palette) + offset * AW_VIDEO_STRIDE, slot->scratch, size)) {
        e->enabled = false;
    } else {
        e->strip_hash = strip_hash(e->strip_hash, slot->scratch, size);
        if (!present_rect(NULL, 0, e->first_row + e->staged_rows, AW_VIDEO_WIDTH, EXIT_STRIP,
                          slot->scratch, e->palette, false)) return false;
        e->staged_rows += EXIT_STRIP;
    }
    return page_select(NULL, pages_display->selected);
}
static bool wait_for_exit(void *ctx) {
    const aw_display_compact *slot = pages_display->slot[pages_display->visible];
    return app->storm_exit.capture || wait_for_frame_lead(ctx, slot->lead_ms);
}
static bool present_pages(void *ctx, const uint8_t *pixels, const uint16_t *palette,
                          const uint32_t *identities, unsigned lead_ms) {
    aw_display_wait_fn wait = lead_ms ? wait_before_storm : wait_for_frame;
    /* One service call is already the last visible submission. Starting
     * it early moves the marker instead of hiding any earlier transfers. */
    const unsigned page = pages_display->visible;
    if (app->storm_exit.capture || (page < 2 && pages_display->slot[page]->windows &&
                               pages_display->slot[page]->window_count > 1))
        wait = wait_for_exit;
    if (!aw_display_pages_present(pages_display, pixels, palette, identities,
                                  page_select, page_show, page_rect, wait, ctx)) return false;
    /* Fence the last visible write before the next scheduled flash. */
    return !lead_ms || page_select(ctx, pages_display->visible);
}
/* Compare only the 80 speculative rows with the live frame. The other
 * 120 always come from the VM. Never restart a failed reservation. */
static void bind_staged_rows(const uint8_t *pixels, const uint16_t *palette, bool lab) {
    aw_display_pages *p = pages_display;
    const unsigned page = p->visible;
    if (app->storm_exit.staged_rows == EXIT_ROWS && page < 2 && page != app->storm_exit.white_page &&
        !memcmp(app->storm_exit.palette, palette, sizeof(app->storm_exit.palette)) &&
        app->storm_exit.strip_hash == strip_hash(AW_STORM_HASH_INIT,
            pixels + app->storm_exit.first_row * AW_VIDEO_STRIDE, EXIT_ROWS * AW_VIDEO_STRIDE) &&
        spare_command(MK61_COLOR_PAGE_REBASE) == 1) {
        p->slot[app->storm_exit.white_page]->valid = false;
        app->storm_exit.clipping = true;
        app->storm_exit.staged_rows = 0;
    } else if (lab) app->storm_exit.enabled = false;
}
static bool present_exit(void *ctx, const uint8_t *pixels, const uint16_t *palette, const uint32_t *ids) {
    aw_display_pages *p = pages_display;
    const unsigned n = app->storm_exit.frame, page = p->visible;
    if (page >= 2) return present_pages(ctx, pixels, palette, ids, 0);
    aw_display_compact *slot = p->slot[page];
    if (n == EXIT_BLACK && page == app->storm_exit.white_page && slot->valid && p->solid[page] == 1 &&
        p->slot[page ^ 1u]->valid && p->solid[page ^ 1u] == 0 &&
        aw_storm_frame_hash(pixels, palette) == storm->tail.black_hash) {
        if (!page_select(ctx, page ^ 1u)) return false;
        p->selected = page ^ 1u;
        app->storm_exit.deadline = last_frame;
        app->storm_exit.pending = EXIT_SHOW_BLACK;
        return flush_exit_job(false);
    }
    if (n == EXIT_COLOR && memcmp(slot->palette, palette, sizeof(slot->palette)) &&
        aw_storm_frame_hash(pixels, palette) == 0xa4f69ce7u)
        bind_staged_rows(pixels, palette, false);
    if (n == EXIT_SMALL && !storm->ready && ids && p->selected == page && slot->valid &&
        !memcmp(slot->palette, palette, sizeof(slot->palette)) &&
        aw_storm_frame_hash(pixels, palette) == 0xb1ba4957u) {
        app->storm_exit.bound_page = 2;
        app->storm_exit.capture = true;
    }
    /* Two-page presentation does not use the scroll comparator. Keep the
     * exit snapshot in the second slot's otherwise idle identity array. */
    /* Each window covers a union of changes against the preceding
     * frame. X is in pairs of indexed pixels. Only chain patches while
     * the previous image, palette and LCD page are still accounted for. */
    const unsigned step = n - EXIT_WINDOWS;
    if (step <= EXIT_LAST - EXIT_WINDOWS && ids && app->storm_exit.saved &&
        page == app->storm_exit.bound_page && p->selected == page && slot->valid &&
        !p->pending_bands && !p->pending_pixels &&
        !memcmp(p->identities[page], p->second.scroll_ids, sizeof(p->second.scroll_ids)) &&
        !memcmp(slot->palette, app->storm_exit.palette, sizeof(slot->palette)) &&
        !memcmp(palette, app->storm_exit.palette, sizeof(slot->palette)) &&
        aw_storm_frame_hash(pixels, palette) == aw_plan.exit_hashes[step]) {
        slot->windows = aw_plan.exit_windows + aw_plan.ranges[step][0];
        slot->window_count = aw_plan.ranges[step][1];
        slot->defer_snapshot = n < EXIT_LAST;
        slot->lead_ms = aw_plan.ranges[step][2];
    } else if (step <= EXIT_LAST - EXIT_WINDOWS) app->storm_exit.saved = false;
    const bool ok = present_pages(ctx, pixels, palette, ids, 0);
    slot->windows = NULL;
    slot->defer_snapshot = false;
    app->storm_exit.clipping = app->storm_exit.capture = false;
    /* Save the submitted identities. Validate them against the live
     * binding at the next presentation, after all pending work. */
    if (ok && app->storm_exit.saved && p->visible == page) {
        app->storm_exit.bound_page = page;
        memcpy(p->second.scroll_ids, ids, sizeof(p->second.scroll_ids));
    } else app->storm_exit.saved = false;
    return ok;
}
/* After the storm and its final delayed window have retired, reuse the last
 * 80 rows of their PSRAM reservation. These are live VM indices, not a
 * prerecorded frame. The target still goes through the normal band diff. */
enum { FLASH_FIRST = 2472, FLASH_LAST = 2565, SEED_BYTES = EXIT_ROWS * AW_VIDEO_STRIDE };
static struct {
    bool enabled, moving;
    uint8_t page, first, rows, bands;
} flash;

static bool future_palette(unsigned index, uint16_t *palette) {
    const aw_asset_entry *a = &assets->entries[vm->palette_id];
    return aw_video_read_palette(video, a->store_offset, a->size, index, palette);
}
static bool send_rows(const uint8_t *pixels, unsigned y, unsigned rows, const uint16_t *palette) {
    return present_rect(NULL, 0, y, AW_VIDEO_WIDTH, rows, pixels + y * AW_VIDEO_STRIDE, palette, false);
}

/* While the current page is still visible its ordinary snapshot must stay
 * intact. Store a separate copy of each speculative strip for frame 2483. */
static bool seed_spare(unsigned page, const uint8_t *pixels, unsigned rows) {
    unsigned side = scroll_control(MK61_COLOR_PAGE_SPARE, sizeof(page), &page);
    if (!side) return !flash.rows; /* Older panels support zero or one move. */
    if (side != 3 && side != 4) return false;
    const unsigned first = side == 3 ? 0 : AW_VIDEO_HEIGHT - EXIT_ROWS;
    const bool snapshot = rows == EXIT_ROWS;
    if (!flash.rows) {
        flash.page = page;
        flash.first = first;
        const unsigned n = app->storm_exit.frame;
        if (!future_palette(n == 2483 || n == 2521 || n == 2561 ? 23 : 26, app->storm_exit.palette)) return false;
    }
    const unsigned y = first + flash.rows;
    if (page != flash.page || first != flash.first || flash.rows + rows > EXIT_ROWS ||
        !send_rows(pixels, y, rows, app->storm_exit.palette)) return false;
    /* A single submission uses the visible page itself as its snapshot. */
    if (!snapshot) {
        for (unsigned r = 0; r < rows; r += 16) {
            if (!store_write(NULL, app->external.size - SEED_BYTES + (flash.rows + r) * AW_VIDEO_STRIDE,
                             pixels + (y + r) * AW_VIDEO_STRIDE, 16 * AW_VIDEO_STRIDE)) return false;
        }
        if (!page_select(NULL, page)) return false;
    }
    flash.rows += rows;
    return true;
}

static bool bind_spare(void) {
    aw_display_compact *slot = pages_display->slot[flash.page];
    const unsigned size = AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE;
    /* aw_display_band_store packs into the far end of shared scratch. */
    for (unsigned i = 0; i < EXIT_ROWS / AW_VIDEO_BAND_ROWS; ++i) {
        const unsigned n = flash.first / AW_VIDEO_BAND_ROWS + i;
        if (!store_read(NULL, app->external.size - SEED_BYTES + i * size, slot->scratch, size) ||
            !aw_display_band_store(slot, n, slot->scratch)) return false;
        pages_display->identities[flash.page][n] = 0;
        pump(NULL);
    }
    return true;
}

/* Fill the inactive page in three slices, keeping the visible writeback
 * bound to the old slot until the renderer has finished that frame. */
static bool seed_hidden(unsigned page, const uint8_t *pixels, unsigned slice) {
    if (page > 1 || pages_display->selected != page) return true;
    const unsigned hidden = page ^ 1u;
    aw_display_compact *slot = pages_display->slot[hidden];
    const uint32_t *ids = aw_video_band_identities(video);
    if (!ids) return true;
    if (!slice) {
        flash.bands = 0;
        slot->valid = false;
        pages_display->solid[hidden] = -1;
        if (!future_palette(24, slot->palette)) return false;
    }
    if (slot->valid || flash.bands != slice * 8) return true;
    const unsigned end = slice == 2 ? AW_VIDEO_BANDS : flash.bands + 8u;
    if (!page_select(NULL, hidden) ||
        !send_rows(pixels, flash.bands * AW_VIDEO_BAND_ROWS,
                   (end - flash.bands) * AW_VIDEO_BAND_ROWS, slot->palette)) return false;
    for (; flash.bands < end; ++flash.bands) {
        unsigned i = flash.bands;
        if (!aw_display_band_store(slot, i, pixels + i * AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE)) return false;
        pages_display->identities[hidden][i] = ids[i];
        pump(NULL);
    }
    slot->valid = end == AW_VIDEO_BANDS;
    return page_select(NULL, page);
}

static bool wait_for_flash(void *ctx) {
    aw_display_pages *p = pages_display;
    const unsigned n = app->storm_exit.frame, page = p->visible;
    if (page != p->selected || !p->pending_pixels) return wait_for_frame(ctx);
    const aw_display_compact *slot = p->slot[page];
    if (n >= 2475 && n <= 2478 && !seed_spare(page, p->pending_pixels, n == 2478 ? 32 : 16)) return false;
    if (n >= 2479 && n <= 2481 && !seed_hidden(page, p->pending_pixels, n - 2479)) return false;
    /* The interleaved page already has palette 24 for the later flashes.
     * Predict all 80 free rows from the last frame before the switch.
     * Returning the selector is essential for the pending visible update. */
    if (n == 2519 || n == 2558 || n == 2561) {
        if (!seed_spare(page, p->pending_pixels, EXIT_ROWS) ||
            (flash.rows && !page_select(ctx, page))) return false;
    }
    if (slot->pack_ahead) {
        while (p->pending_bands) {
            if (!aw_display_pages_write_one(p)) return false;
            pump(NULL);
            if (!running()) return false;
        }
    }
    return wait_for_frame_lead(ctx, slot->lead_ms);
}

static unsigned head_rows(void) { return flash.first ? 72 : 64; }
static unsigned head_start(void) { return flash.first ? 0 : EXIT_ROWS; }

/* At SHOW the just-displayed pixels are still bound to their own slot.
 * REBASE selects the old page, so the first transfer can overlap the VM
 * without a SELECT or a change to the pending writeback destination. */
static bool show_flash(void *ctx, unsigned page) {
    aw_display_pages *p = pages_display;
    unsigned target = flash.page;
    if (!page_show(ctx, page) || !p->pending_pixels) return false;
    if (flash.moving) {
        flash.moving = false;
        flash.rows = 0;
        if (app->storm_exit.frame != 2483 && app->storm_exit.frame != 2521) return true;
        return seed_spare(page, p->pending_pixels, EXIT_ROWS);
    }
    if (flash.rows != EXIT_ROWS || app->storm_exit.frame < 2482) return true;
    if (page == target || scroll_control(MK61_COLOR_PAGE_REBASE, sizeof(target), &target) != 1) return false;
    flash.moving = true;
    return send_rows(p->pending_pixels, head_start(), head_rows(), app->storm_exit.palette);
}

static bool finish_move(const uint8_t *pixels, const uint16_t *palette) {
    aw_display_pages *p = pages_display;
    const unsigned page = flash.page, y = head_start(), rows = head_rows();
    aw_display_compact *slot = p->slot[page], *source = p->slot[p->visible];
    if (page == p->visible || !source->valid || !slot->valid ||
        memcmp(app->storm_exit.palette, palette, sizeof(slot->palette)) ||
        !memcmp(source->palette, palette, sizeof(slot->palette))) return false;
    p->selected = page;
    if (!send_rows(pixels, y + rows, AW_VIDEO_HEIGHT - EXIT_ROWS - rows, palette)) return false;
    /* An exact prediction can require a snapshot write even when it needs
     * no LCD corrections. Only nonzero, equal identities prove a match. */
    if (!flash.first) app->storm_exit.clip_after = y + rows;
    slot->source = source;
    for (unsigned i = y / AW_VIDEO_BAND_ROWS; i < (y + rows) / AW_VIDEO_BAND_ROWS; ++i) {
        uint32_t id = p->identities[p->visible][i];
        if (!id || id != p->identities[page][i]) {
            slot->refresh |= 1u << i;
            p->identities[page][i] = id;
        }
    }
    memcpy(slot->palette, palette, sizeof(slot->palette));
    return true;
}

static bool present_flash(void *ctx, const uint8_t *pixels, const uint16_t *palette, const uint32_t *ids) {
    aw_display_pages *p = pages_display;
    unsigned n = app->storm_exit.frame;
    if (!ids || p->visible > 1) return false;
    aw_display_compact *slot = p->slot[p->visible];
    /* Only retire a visible snapshot when its replacement will be drawn
     * on the other page. An unexpected VM branch needs a full repaint. */
    if (flash.rows == EXIT_ROWS && !flash.moving && n >= 2482 &&
        (p->visible != flash.page || !slot->valid || !memcmp(slot->palette, palette, sizeof(slot->palette))))
        return false;
    slot->paced = true;
    slot->pack_ahead = n >= 2473 && n <= 2477;
    slot->lead_ms = 0;
    if (n == 2482 && flash.rows == EXIT_ROWS && !bind_spare()) return false;
    if (flash.moving && !finish_move(pixels, palette)) return false;
    bool ok = aw_display_pages_present(p, pixels, palette, ids, page_select, show_flash,
                                       page_rect, wait_for_flash, ctx);
    app->storm_exit.clip_after = 0;
    slot->paced = false;
    return ok;
}

/* Only the fully loaded intro has this contiguous, immutable PSRAM
 * source. Pixel data is live, checked with the cache entry's palette. */
static uint32_t find_picture(const uint8_t *pixels, unsigned page) {
    if (!pages_ready || !storm->ready || !storm->has_early) return 0;
    const aw_storm_image *img = &storm->prelude.before_flash;
    if (page != 3) {
        /* The complete cache can stand in for the previous front page
         * when the next drawing operation evicts it. The live indices
         * must still match the immutable image in the last scene. */
        if (app->storm_exit.frame != 2372) return 0;
        img = &storm->early[AW_STORM_SCENES - 1];
    }
    if (aw_storm_frame_hash(pixels, img->palette) == img->hash)
        return img->offset;
    return 0;
}

/* After showing 2352 or 2415, reuse the old page and live indices
 * with a flat palette for the exact RGB565 suffix of the next flash.
 * On 2352 issue a single 80-row transfer. On 2415 there is enough
 * time for 40 additional rows before the asynchronous 80-row transfer. */
/* Nonzero binding tags distinguish both LCD slots for each flash. */
enum { FLASH_PREFIX = 80, FLASH_2354 = 1, FLASH_2416 = 3 };
static bool stage_flash_suffix(void *ctx, const uint8_t *pixels, unsigned n) {
    const unsigned target = pages_display->visible ^ 1u;
    const uint16_t color = n == 2352 ? 0xfffd : 0xffff;
    uint16_t solid[16];
    for (unsigned i = 0; i < 16; ++i) solid[i] = color;
    pages_display->slot[target]->valid = false;
    pages_display->selected = target;
    if (!page_select(ctx, target) || (n == 2415 && !send_rows(pixels, FLASH_PREFIX, 40, solid)) ||
        !send_rows(pixels, FLASH_PREFIX + 40, AW_VIDEO_HEIGHT - FLASH_PREFIX - 40, solid)) return false;
    app->storm_exit.predicted_fill = target + (n == 2352 ? FLASH_2354 : FLASH_2416);
    return true;
}

static bool present(void *ctx, const uint8_t *pixels, const uint16_t *palette) {
    const bool intro = vm->part == AW_STORM_PART;
    if (app->storm_exit.pending) (void)flush_exit_job(true);
    if (!running()) return false;
    /* The next copy takes the background once, then alternates the
     * two display pages. Avoid evicting and immediately reloading one. */
    video->keep_front = intro && app->storm_exit.frame == 1326;
    if (!intro && app->storm_exit.frame) {
        if (flash.moving) app->storm_exit.failed = true;
        app->storm_exit.enabled = flash.enabled = false;
    }
    /* Other parts can overwrite either LCD page while the intro is paused. */
    if (!intro && storm && !vm->restore_workspace && storm->at) storm->ready = false;
    const bool gameplay = vm->part >= AW_VM_FIRST_PART + 2;
    if (scroll_ready && !gameplay) {
        if (!end_scroll()) return false;
        pages_ready = restore_pages();
    }
    if (gameplay && compact_ready && !scroll_ready && !scroll_disabled) {
        if (pages_ready && !end_pages()) return false;
        pages_ready = false;
        compact_display->valid = false;
        scroll_ready = true; scroll_offset = 0; previous_shake = 0;
    }
    if (scroll_ready) {
        const int shake = video->page_scroll[video->front_page];
        unsigned shift = previous_shake + AW_VIDEO_HEIGHT - shake;
        if (shift >= AW_VIDEO_HEIGHT) shift -= AW_VIDEO_HEIGHT;
        const unsigned offset = (scroll_offset + shift) % AW_VIDEO_HEIGHT;
        mk61_service_color_scroll request = {60, AW_VIDEO_HEIGHT, scroll_offset, offset};
        const unsigned result = scroll_control(MK61_COLOR_SCROLL_BEGIN, sizeof(request), &request);
        if (result == 1 || result == 3) {
            /* A restart can enter the pool again with scroll still active.
             * Acquire the tail only after the driver accepted the scroll. */
            if (vm->part == AW_POOL_PART && !vm->restore_workspace && !vm->backdrop_scene &&
                !borrow_workspace()) return false;
            if (result == 3) compact_display->valid = false;
            if (vm->restore_workspace)
                compact_display->capacity = compact_display->scratch_bytes = BITMAP_BYTES - (vm->packed ? PACKED_BYTES : 0);
            if (!aw_display_compact_present_tracked(compact_display, pixels, palette, shift,
                                                   aw_video_band_identities(video), present_rect, NULL) ||
                !wait_for_frame(NULL) || scroll_control(MK61_COLOR_SCROLL_END, 0, NULL) != 1) return false;
            previous_shake = (int16_t)shake;
            scroll_offset = offset;
            return running();
        }
        if (!end_scroll()) return false;
        scroll_disabled = true;
        pages_ready = restore_pages();
    }
    if (pages_ready) {
        const uint32_t *identities = aw_video_band_identities(video);
        if (flash.enabled && app->storm_exit.frame == FLASH_FIRST &&
            (storm->ready || aw_storm_frame_hash(pixels, palette) != 0xaee3d52fu)) flash.enabled = false;
        bool shown = false;
        if (!app->storm_exit.failed) {
            if (storm->ready && intro) {
                const unsigned n = storm->at;
                const unsigned hidden = pages_display->visible ^ 1u;
                /* The palette, indices and hidden page must all match.
                 * An intervening draw either changes the front page or
                 * makes the previous invalid slot valid again. */
                if ((n == 2354 || n == 2416) && hidden < 2 &&
                    app->storm_exit.predicted_fill == hidden + (n == 2354 ? FLASH_2354 : FLASH_2416) &&
                    !pages_display->slot[hidden]->valid &&
                    aw_storm_frame_hash(pixels, palette) == (n == 2354 ? 0x78d74069u : 0xb918221du))
                    app->storm_exit.clip_after = n == 2354 ? FLASH_PREFIX + 40 : FLASH_PREFIX;
                /* Pair the shifts so the storm starts in its original GRAM
                 * layout. Save the old spare on 2302. During 2303 load the
                 * background in the same slot the next VM COPY will use.
                 * The VM runs long on 2371. Leave that step free of SD
                 * reads and writes to the panel's unscanned rows. */
                if (storm->has_early && app->storm_exit.extra_moves && app->storm_exit.enabled) {
                    if (n == 2302 && !aw_video_write_displayed(video, AW_VIDEO_BANDS)) return false;
                    if (n == 2303 && !aw_video_prefetch_background(video)) return false;
                    if (((n >= 2300 && n <= 2303) || (n >= 2367 && n <= 2370)) &&
                        !stage_exit_strip(n < 2367 ? EXIT_FILE : 2 * EXIT_FILE)) return false;
                    if (n == 2304 || n == 2372) bind_staged_rows(pixels, palette, true);
                }
                shown = aw_storm_present_intro(storm, pages_display, pixels, palette, identities,
                                               &app->storm_lcd, present_pages, ctx);
                app->storm_exit.clipping = false;
                app->storm_exit.clip_after = 0;
                if (shown && (n == 2352 || n == 2415) && storm->has_early && pages_display->visible < 2)
                    shown = stage_flash_suffix(ctx, pixels, n);
            } else if (app->storm_exit.enabled && intro && app->storm_exit.frame >= EXIT_BLACK)
                shown = present_exit(ctx, pixels, palette, identities);
            else if (flash.enabled && intro && app->storm_exit.frame >= FLASH_FIRST)
                shown = present_flash(ctx, pixels, palette, identities);
            else
                shown = present_pages(ctx, pixels, palette, identities, 0);
        }
        if ((app->storm_exit.enabled || flash.enabled) && intro) {
            if (shown && app->storm_exit.enabled && app->storm_exit.frame >= 2443 && app->storm_exit.frame <= 2446)
                shown = stage_exit_strip(0);
            if (++app->storm_exit.frame > EXIT_LAST) app->storm_exit.enabled = false;
            /* An incomplete/invalid AWEXIT strip still owns the panel's
             * reservation. Never append a different prediction to it. */
            if (app->storm_exit.frame > EXIT_COLOR && app->storm_exit.staged_rows) flash.enabled = false;
            if (app->storm_exit.frame > FLASH_LAST) flash.enabled = false;
        }
        if (app->storm_exit.failed) shown = false;
        if (shown) return running();
        app->storm_exit.pending = EXIT_IDLE;
        app->storm_exit.enabled = app->storm_exit.failed = flash.enabled = false;
        if (assets->fault || !wait_for_frame(ctx) || !end_pages()) return false;
        /* An optional display transaction failed: restore a complete ordinary
         * frame, with no assumptions about either partially written page. */
        pages_ready = false; compact_display->valid = false;
        aw_video_track_bands(video, NULL);
    }
    if (!running()) return false;
    if (compact_ready || previous_frame.data) {
        if (compact_ready && !wait_for_frame(ctx)) return false;
        return aw_display_compact_present(compact_display, pixels, palette, present_rect, NULL) &&
            running();
    }
    for (unsigned y = 0; y < 200;) {
        const unsigned rows = 200 - y < 80 ? 200 - y : 80;
        if (!present_rect(NULL, 0, y, 320, rows, pixels + y * 160, palette, first_strip)) return false;
        first_strip = false; y += rows;
    }
    return true;
}
static void sound(void *ctx, unsigned id, unsigned freq, unsigned volume, unsigned channel) {
    (void)ctx; aw_audio_sound(audio, id, freq, volume, channel);
}
static void music(void *ctx, unsigned id, unsigned delay, unsigned pos) {
    (void)ctx; aw_audio_music(audio, id, delay, pos);
}
static void stop_audio(void *ctx) { (void)ctx; aw_audio_stop(audio); }
static void message(const char *line1, const char *line2) {
    mk61_api->display_clear();
    mk61_api->display_write_m8(0, 0, line1, (uint32_t)strlen(line1));
    if (line2) mk61_api->display_write_m8(0, 1, line2, (uint32_t)strlen(line2));
    (void)mk61_api->key_wait();
}

int main(void) {
    /* The firmware reserves a separate stack. Keeping long-lived state there
     * leaves a larger contiguous heap block for the video-page cache. */
    struct app_state state = {0}; app = &state;
    memset(&flash, 0, sizeof(flash));
    aw_assets asset_state; assets = &asset_state;
    aw_video video_state; video = &video_state;
    aw_audio audio_state; audio = &audio_state;
    aw_vm vm_state = {0}; vm = &vm_state; pages_ready = false;
    scroll_ready = scroll_disabled = pages_available = false;
    aw_asset_entry entries[AW_ASSET_LIMIT];
    aw_display_compact compact_state; compact_display = &compact_state;
    aw_video_bands band_state;
    struct page_workspace {
        aw_display_pages pages;
        aw_display_storm decoder;
    } *page_state = NULL;
    pages_display = NULL; storm = NULL;
    int16_t pending_samples[AW_AUDIO_BLOCK]; pending = pending_samples;
    const char *error = NULL; bool graphics = false, paired_frames = false;
    bool audio_prepared = false, arena_reserved = false; uint32_t compute = 0;
#ifdef AW_TEXT_HASH
    direct_buffer text_storage = {0};
#endif
    services = mk61_app_get_services(mk61_api, MK61_SERVICE_CAP_BUFFERS | MK61_SERVICE_CAP_EXTERNAL_BUFFERS |
        MK61_SERVICE_CAP_COLOR_DISPLAY | MK61_SERVICE_CAP_TEXT_COLORS | MK61_SERVICE_CAP_FILE_BYTES | MK61_SERVICE_CAP_AUDIO_STREAM);
    if (!services) { message("Update PicoCalc", "firmware / PSRAM"); return 0; }
    if (!acquire_external()) {
        error = "Memory full"; goto done;
    }
    /* Reserve required PCM first, then place both video pages and the
     * optional cache in one APP-owned arena if it fits. Older firmware and
     * fragmented heaps retain the existing individual-allocation fallback. */
    mk61_service_audio request = {0}; request.rate = AW_AUDIO_RATE; request.volume = 100;
    audio_prepared = audio_call(MK61_AUDIO_PREPARE, &request) != 0;
    if (audio_prepared)
        arena_reserved = mk61_app_buffer_reserve(services, 2 * AW_VIDEO_PAGE_BYTES + 6144) != 0;
    if (!acquire_frames(&paired_frames)) {
        /* A premature PCM reservation must not prevent the mandatory page.
         * Retry the original allocation order before reporting failure. */
        if (arena_reserved) { (void)mk61_app_buffer_unreserve(services); arena_reserved = false; }
        if (audio_prepared) {
            (void)audio_call(MK61_AUDIO_CLOSE, NULL);
            audio_prepared = false;
        }
        if (!acquire_frames(&paired_frames)) { error = "Memory full"; goto done; }
    }
    const uint32_t list_bytes = file_size("MEMLIST.BIN");
    if (!list_bytes || list_bytes > 4096 || !file_read("MEMLIST.BIN", 0, screen.data, list_bytes)) {
        error = "Missing MEMLIST.BIN"; goto done;
    }
    if (!aw_assets_init(assets, entries, screen.data, list_bytes, app->external.size, NULL, bank_read, store_read, store_write)) {
        error = "Bad game data"; goto done;
    }
    mk61_api->display_clear();
    mk61_api->display_write_m8(0, 0, "Loading sounds...", 17);
    mk61_api->service();
    if (!mk61_api->graphics_begin()) { error = "Display error"; goto done; }
    graphics = true;
    assets->progress = pump;
    next_keys = next_audio = mk61_api->millis_ms();
    aw_prepared_cache prepared = {0};
    const uint32_t prepared_bytes = file_size("AWCACHE.BIN");
    const bool has_prepared = prepared_bytes &&
        aw_prepared_open(&prepared, screen.data, list_bytes, assets->count, prepared_bytes,
                         screen.data + 4096, AW_VIDEO_PAGE_BYTES - 4096, NULL, prepared_read);
    for (unsigned id = 0; id < assets->count && running(); ++id) {
        const aw_asset_entry *e = &assets->entries[id];
        if (e->type || !e->bank || !e->size || !e->packed_size) continue;
        if ((!has_prepared || !aw_prepared_load(&prepared, assets, id)) &&
            !aw_assets_load(assets, id) && assets->fault) {
            error = "Load failed"; goto done;
        }
    }
    if (input.quit) goto done;
    if (pump_failed) { error = "Input error"; goto done; }
    const uint32_t actual_spi_hz = set_panel_clock();
    app->storm_lcd = (aw_storm_output){page_select, page_show, page_rect, wait_for_frame_lead,
                                 try_select, try_rect, actual_spi_hz, display_deadline, page_latch_at};
    compute = mk61_app_compute_begin(services);
    if (!aw_video_init(video, assets, assets->used, screen.data, present, NULL)) { error = "Video error"; goto done; }
    /* The native monochrome framebuffer is borrowed until graphics_end.
     * Store the previous color frame there losslessly, freeing the second
     * direct buffer to cache a game page. Once the old frame is compared,
     * the same borrowed framebuffer is scratch for the color rectangles. */
    mk61_service_framebuffer borrowed = {0};
    const bool framebuffer =
        services->call(MK61_SERVICE_DISPLAY, MK61_SERVICE_DISPLAY_FRAMEBUFFER, sizeof(borrowed), 0, &borrowed) &&
        borrowed.pixels && borrowed.bytes >= BITMAP_BYTES && borrowed.width == 320 && borrowed.height == 320;
#ifdef AW_TEXT_HASH
    /* A full APP plus the mandatory PCM buffer and 64,000 bytes of video
     * leave no heap for these tables. Read them once before entering the VM. */
    enum { bitmap_bytes = (BITMAP_BYTES - AW_TEXT_BYTES + AW_PLAN_BYTES) & ~7u };
    _Static_assert(bitmap_bytes >= AW_PLAN_BYTES, "text resource exceeds borrowed raster");
    uint8_t *tables = NULL;
    if (framebuffer) tables = borrowed.pixels + bitmap_bytes - AW_PLAN_BYTES;
    else if (acquire_direct(&text_storage, AW_TEXT_BYTES)) tables = text_storage.data;
    else if (previous_frame.data) {
        tables = previous_frame.data;
        previous_frame.data = NULL;
    }
    if (!tables) { error = "Memory full"; goto done; }
    if (file_size("AWTEXT.BIN") != AW_TEXT_BYTES || !file_read("AWTEXT.BIN", 0, tables, AW_TEXT_BYTES) ||
        strip_hash(AW_STORM_HASH_INIT, tables, AW_TEXT_BYTES) != AW_TEXT_HASH) {
        error = "Check AWTEXT.BIN"; goto done;
    }
#if AW_PLAN_BYTES
    /* Retain the immutable schedule on the reserved stack. The prefix
     * of the SD read can be reclaimed now, before placing page metadata. */
    aw_display_plan schedule;
    memcpy(&schedule, tables, sizeof(schedule));
    aw_plan_ref = &schedule;
    tables += sizeof(schedule);
#endif
    aw_font = tables;
#else
    enum { bitmap_bytes = BITMAP_BYTES };
#endif
    if (previous_frame.data && assets->used <= assets->capacity &&
        5 * AW_VIDEO_PAGE_BYTES <= assets->capacity - assets->used && framebuffer &&
        aw_video_use_spare(video, previous_frame.data)) {
        /* The native bitmap stays borrowed until graphics_end. Keep the two-page
         * metadata at its aligned end and leave the prefix to the renderer. */
        const uintptr_t end = (uintptr_t)(borrowed.pixels + bitmap_bytes);
        const uintptr_t start = (end - sizeof(*page_state)) & ~(uintptr_t)(_Alignof(struct page_workspace) - 1);
        const unsigned scratch = (unsigned)(start - (uintptr_t)borrowed.pixels);
        _Static_assert(sizeof(*page_state) + _Alignof(struct page_workspace) + AW_STORM_BLOCK <= bitmap_bytes,
                       "each storm rectangle must fit before the page metadata");
        page_state = (struct page_workspace *)start;
        pages_display = &page_state->pages;
        storm = &page_state->decoder;
        memset(storm, 0, sizeof(*storm));
        compact_ready = aw_display_compact_init(compact_display, assets, assets->used + 4 * AW_VIDEO_PAGE_BYTES,
                                                borrowed.pixels, scratch, borrowed.pixels, scratch);
    }
    /* A direct previous frame needs no row encoding. Reuse the rectangle
     * comparison and submission path also on hosts without a framebuffer. */
    if (!compact_ready && previous_frame.data)
        *compact_display = (aw_display_compact){.previous = previous_frame.data, .scratch = previous_frame.data,
                                               .capacity = AW_VIDEO_PAGE_BYTES, .scratch_bytes = BITMAP_BYTES};
    if (compact_ready && 5 * AW_VIDEO_PAGE_BYTES + AW_VIDEO_PAGE3_PACKED_BYTES <= assets->capacity - assets->used)
        (void)aw_video_use_packed_page3(video, assets->used + 5 * AW_VIDEO_PAGE_BYTES, AW_VIDEO_PAGE3_PACKED_BYTES);
    aw_vm_host host = {NULL, frame_wait, pump, sound, music, stop_audio};
    if (!aw_vm_init(vm, assets, video, host, (uint16_t)mk61_api->millis_ms())) { error = "VM init error"; goto done; }
    aw_audio_init(audio, assets, vm);
    if (!aw_vm_set_part(vm, AW_VM_FIRST_PART)) { error = "Load failed"; goto done; }
    if (!audio_call(MK61_AUDIO_OPEN, &request)) {
        error = "Audio error"; goto done;
    }
    audio_open = true;
    if (compact_ready) {
        if (acquire_direct(&background_cache, 6144)) {
            if (!aw_video_use_background(video, background_cache.data, 6144)) drop_background();
        } else if (paired_frames && acquire_direct(&background_cache, 4096)) {
            if (!acquire_direct(&background_tail, 2048) ||
                !aw_video_use_background_split(video, background_cache.data, 4096, background_tail.data, 2048))
                drop_background();
        }
    }
    if (compact_ready && 6 * AW_VIDEO_PAGE_BYTES + AW_VIDEO_PAGE3_PACKED_BYTES <= assets->capacity - assets->used) {
        const uint32_t second = assets->used + 5 * AW_VIDEO_PAGE_BYTES + AW_VIDEO_PAGE3_PACKED_BYTES;
        if (begin_pages(second)) {
            aw_video_track_bands(video, &band_state);
            pages_ready = pages_available = true;
        }
        if (pages_ready) {
            const uint32_t storm_bytes = file_size(storm_cache);
            /* The VM has not drawn yet. The unused direct spare can hold both
             * halves of the storm decoder without touching the live metadata. */
            if (storm_bytes && !video->spare_valid) {
                aw_storm_load(storm, assets, second + AW_VIDEO_PAGE_BYTES, video->spare,
                              storm_bytes, storm_read, NULL);
                if (storm->has_early) video->find_picture = find_picture;
                const uint32_t cpu_hz = mk61_app_compute_hz(services);
                aw_storm_configure_timing(&storm->tail, cpu_hz, actual_spi_hz);
                if (storm->tail.available && cpu_hz == 125000000u && actual_spi_hz == 24000000u) {
                    /* Defer eight hidden black rows until after the white
                     * flash so the three color updates can take the SPI bus. */
                    storm->tail.black_before_rows[0] = 24;
                    storm->tail.black_before_rows[1] = 48;
                    storm->tail.black_before_rows[2] = 80;
                    app->storm_lcd.wait = wait_for_storm_125;
                    unsigned exit_bytes = file_size(exit_cache);
                    app->storm_exit.extra_moves = exit_bytes == EXIT_FILE * 3;
                    app->storm_exit.enabled = exit_bytes == EXIT_FILE || app->storm_exit.extra_moves;
                    flash.enabled = app->external.size - (second + AW_VIDEO_PAGE_BYTES) >= SEED_BYTES;
                }
            }
        }
    }
    first_strip = true; last_frame = mk61_api->millis_ms();
    next_keys = next_audio = last_frame;
    (void)services->call(MK61_SERVICE_KEYBOARD, MK61_SERVICE_KEY_BITMAP, sizeof(app->previous), 0, app->previous);
    while (running()) {
        pump(NULL);
        if (!aw_vm_frame(vm, &input)) {
            if (!input.quit) error = "VM runtime error";
            break;
        }
    }
    if (pump_failed && !input.quit) error = "Audio or input error";
done:
    release_scenery();
    if (audio_open || audio_prepared) audio_call(MK61_AUDIO_CLOSE, NULL);
    if (compute) (void)mk61_app_compute_end(services, compute);
    if (graphics) {
        panel_call(MK61_COLOR_END, 0, NULL);
        // Discard the progress text before ending graphics restores the console.
        mk61_api->display_clear();
        mk61_api->graphics_end();
    }
    drop_background();
#ifdef AW_TEXT_HASH
    release_direct(&text_storage);
#endif
    release_direct(&previous_frame);
    release_direct(&screen);
    if (arena_reserved) (void)mk61_app_buffer_unreserve(services);
    if (app->external.handle) mk61_app_buffer_release(services, app->external.handle);
    if (error) message(error, "Press any key");
    return 0;
}
