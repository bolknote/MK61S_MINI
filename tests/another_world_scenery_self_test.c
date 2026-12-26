/* Replay the same pool route through the actual APP's idle work and scroll
 * renderer, with a deterministic clock and a revocable shell scratch buffer. */
#define main another_unused_main
#include "../examples/portable-apps/ANOTHER/main.c"
#undef main
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

const mk61_app_api *mk61_api;
uint32_t mk61_app_image_crc, mk61_app_current_kind;
enum mode { ORIGINAL, PACKED, STAGED, REVOKED, PARTIAL, BROKEN, EARLY };
static enum mode mode;
static unsigned frame, ticks, written, reads, packed_size[3], hit, read_at_cut, staged_at_cut;
static uint32_t raw_base;
static uint8_t store[EXTERNAL_BYTES], shell[BITMAP_BYTES];
static uint16_t gram[AW_VIDEO_WIDTH * AW_VIDEO_HEIGHT];
static uint32_t reference[1802];
static int16_t pcm[700000];
static unsigned samples;
static unsigned scan;
static const char *directory;

static uint32_t now(void) { return ticks; }
static void idle(void) { ++ticks; }
static bool read_bank(void *ctx, uint8_t bank, uint32_t at, void *out, uint32_t size) {
    (void)ctx;
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/BANK%02X", directory, bank) < (int)sizeof(path));
    FILE *f = fopen(path, "rb");
    assert(f && !fseek(f, at, SEEK_SET) && fread(out, 1, size, f) == size);
    fclose(f);
    return true;
}
static bool read_memory(void *ctx, uint32_t at, void *out, uint32_t size) {
    (void)ctx;
    assert(at <= sizeof(store) && size <= sizeof(store) - at);
    if (at >= raw_base && at < raw_base + AW_VIDEO_PAGE_BYTES) reads += size;
    memcpy(out, store + at, size);
    return true;
}
static bool write_memory(void *ctx, uint32_t at, const void *in, uint32_t size) {
    (void)ctx;
    assert(at <= sizeof(store) && size <= sizeof(store) - at);
    memcpy(store + at, in, size);
    return true;
}
static uint32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c, void *payload) {
    if (op == MK61_SERVICE_KEYBOARD) { memset(payload, 0, 32); return 1; }
    assert(op == MK61_SERVICE_COLOR_DISPLAY && b == 0);
    if (a == MK61_COLOR_SCROLL_BEGIN) {
        const mk61_service_color_scroll *r = payload;
        assert(r->previous == scan);
        scan = r->offset;
        return 1;
    }
    if (a == MK61_COLOR_SCROLL_END || a == MK61_COLOR_PAGES_END) return 1;
    if (a == MK61_COLOR_PRESENT) {
        const mk61_service_color_frame *f = payload;
        assert(f->y >= 60 && f->y + f->height <= 260 && f->x + f->width <= AW_VIDEO_WIDTH);
        for (unsigned y = 0; y < f->height; ++y) {
            unsigned row = (f->y - 60 + y + scan) % AW_VIDEO_HEIGHT;
            for (unsigned x = 0; x < f->width; ++x) {
                unsigned pair = f->pixels[y * (f->width / 2) + x / 2];
                gram[row * AW_VIDEO_WIDTH + f->x + x] = f->palette[(pair >> (x & 1 ? 0 : 4)) & 15];
            }
        }
        return 1;
    }
    const mk61_service_color_scratch *r = payload;
    assert(c == sizeof(*r) && r->offset <= sizeof(shell) && r->size <= sizeof(shell) - r->offset);
    switch (a) {
    case MK61_COLOR_SCRATCH_BEGIN:
        assert(!r->token && !r->data && r->size == sizeof(shell));
        return mode == STAGED || mode == REVOKED ? 27 : 0;
    case MK61_COLOR_SCRATCH_WRITE:
        assert(r->token == 27 && r->size == BAND_BYTES && r->offset == written % BITMAP_BYTES);
        if (mode == REVOKED && written == BITMAP_BYTES) return 0;
        memcpy(shell + r->offset, r->data, r->size);
        written += r->size;
        return 1;
    case MK61_COLOR_SCRATCH_READ:
        assert(r->token == 27 && r->size == sizeof(shell));
        if (mode == REVOKED) return 0;
        staged_at_cut++;
        memcpy(r->data, shell, r->size);
        return 1;
    case MK61_COLOR_SCRATCH_RELEASE: assert(r->token == 27); return 1;
    default: assert(false); return 0;
    }
}
static bool route_wait(void *ctx, unsigned slices) {
    if (frame <= 320) {
        for (unsigned left = slices * (AW_AUDIO_RATE / 50); left;) {
            int16_t batch[AW_AUDIO_BLOCK];
            unsigned count = left < AW_AUDIO_BLOCK ? left : AW_AUDIO_BLOCK;
            assert(samples + count <= sizeof(pcm) / sizeof(*pcm));
            assert(aw_audio_render(audio, batch, count));
            if (mode == ORIGINAL) memcpy(pcm + samples, batch, count * sizeof(*batch));
            else assert(!memcmp(pcm + samples, batch, count * sizeof(*batch)));
            samples += count;
            left -= count;
        }
    }
    return frame_wait(ctx, slices);
}
static bool show(void *ctx, const uint8_t *pixels, const uint16_t *palette) {
    if (frame == 115 || frame == 155) {
        unsigned scene = frame == 115 ? 1 : 2;
        assert(vm->backdrop_scene == scene + 1 && !vm->packed && !vm->backdrop_rows);
        if (mode == EARLY) {
            assert(!packed_size[scene] && !reads);
        } else if (mode != ORIGINAL) {
            assert(packed_size[scene] == (scene == 1 ? 3935 : 3755));
            assert(reads == (mode == BROKEN || mode == PARTIAL ? AW_VIDEO_PAGE_BYTES : 0));
        }
        read_at_cut += reads;
        ++hit;
    }
    assert(present(ctx, pixels, palette));
    if (mode == EARLY && vm->backdrop_scene && vm->backdrop_rows == AW_VIDEO_HEIGHT / 2)
        vm->backdrop = UINT32_MAX; /* No more time to finish the raw strips. */
    assert(frame < 1802);
    uint32_t hash = aw_storm_frame_hash(pixels, palette);
    if (mode == ORIGINAL) reference[frame] = hash;
    if (hash != reference[frame]) {
        fprintf(stderr, "mode %d at %u: expected %08X, got %08X\n", mode, frame, reference[frame], hash);
        abort();
    }
    for (unsigned y = 0; y < AW_VIDEO_HEIGHT; ++y) {
        unsigned row = (y + scan) % AW_VIDEO_HEIGHT;
        for (unsigned x = 0; x < AW_VIDEO_WIDTH; ++x) {
            unsigned p = pixels[y * AW_VIDEO_STRIDE + x / 2];
            assert(gram[row * AW_VIDEO_WIDTH + x] == palette[(p >> (x & 1 ? 0 : 4)) & 15]);
        }
    }
    if (vm->packed && vm->packed_bands == AW_VIDEO_BANDS) {
        packed_size[vm->backdrop_scene] = vm->packed_bytes;
        if (mode == BROKEN) vm->packed[0] = vm->packed[1] = 0;
        if (mode == PARTIAL) vm->packed_bands = UINT8_MAX;
    }
    ++frame;
    reads = 0;
    return true;
}
static void run(enum mode variant) {
    const mk61_app_api api = {.millis_ms = now, .service = idle};
    const mk61_app_services mock = {.call = call};
    _Alignas(aw_display_pages) uint8_t bitmap[BITMAP_BYTES];
    uint8_t page[AW_VIDEO_PAGE_BYTES], spare[AW_VIDEO_PAGE_BYTES], list[4096];
    aw_assets memory;
    aw_asset_entry entries[AW_ASSET_LIMIT];
    aw_video live;
    aw_video_bands bands;
    aw_vm machine;
    aw_audio mixer;
    aw_display_compact compact;
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/MEMLIST.BIN", directory) < (int)sizeof(path));
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t bytes = fread(list, 1, sizeof(list), f);
    assert(bytes && !ferror(f));
    fclose(f);
    mode = variant;
    memset(store, 0, sizeof(store));
    memset(gram, 0, sizeof(gram));
    memset(bitmap, 0xA7, sizeof(bitmap));
    memset(packed_size, 0, sizeof(packed_size));
    mk61_api = &api; services = &mock;
    assets = &memory; video = &live; vm = &machine; audio = &mixer; compact_display = &compact;
    frame = ticks = samples = scan = written = hit = read_at_cut = staged_at_cut = 0;
    last_frame = next_keys = 0;
    input = (aw_input){0};
    compact_ready = true;
    scroll_ready = scroll_disabled = pages_ready = false;
    pages_available = mode != ORIGINAL;
    assert(aw_assets_init(assets, entries, list, bytes, sizeof(store), NULL, read_bank, read_memory, write_memory));
    raw_base = assets->used + 5 * AW_VIDEO_PAGE_BYTES + AW_VIDEO_PAGE3_PACKED_BYTES;
    const unsigned tail = (BITMAP_BYTES - AW_TEXT_BYTES + AW_PLAN_BYTES) & ~7u;
    aw_font = bitmap + tail;
    assert(snprintf(path, sizeof(path), "%s/AWTEXT.BIN", directory) < (int)sizeof(path));
    f = fopen(path, "rb");
    assert(f && fread(bitmap + tail - AW_PLAN_BYTES, 1, AW_TEXT_BYTES, f) == AW_TEXT_BYTES);
    fclose(f);
    const unsigned room = (tail - sizeof(*storm) - sizeof(*pages_display)) & ~7u;
    pages_display = (aw_display_pages *)(bitmap + room);
    storm = (aw_display_storm *)(pages_display + 1);
    memset(storm, 0, sizeof(*storm));
    assert(aw_display_compact_init(&compact, assets, assets->used + 4 * AW_VIDEO_PAGE_BYTES,
                                   bitmap, room, bitmap, room));
    assert(aw_display_pages_init(pages_display, &compact, raw_base));
    uint8_t saved[BITMAP_BYTES];
    memcpy(saved, bitmap, sizeof(saved));
    assert(aw_video_init(video, assets, assets->used, page, show, NULL));
    assert(aw_video_use_spare(video, spare));
    aw_video_track_bands(video, &bands);
    assert(aw_vm_init(vm, assets, video, (aw_vm_host){NULL, route_wait, NULL, sound, music, stop_audio}, 1));
    aw_audio_init(audio, assets, vm);
    vm->vars[0xBC] = 0x10; vm->vars[0xC6] = 0x80; vm->vars[0xF2] = 4000; vm->vars[0xDC] = 33;
    assert(aw_vm_set_part(vm, AW_POOL_PART));
    for (unsigned step = 0; step < 1800; ++step) {
        aw_input keys = {.directions = step < 90 ? AW_INPUT_UP : AW_INPUT_RIGHT, .button = step >= 90};
        if (step >= 120 && step % 55 < 18) keys.directions |= AW_INPUT_UP;
        assert(aw_vm_frame(vm, &keys));
    }
    assert(frame == 1802 && hit == 2 && samples == 609500);
    uint64_t route = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < frame; ++i) route = (route ^ reference[i]) * UINT64_C(1099511628211);
    assert(route == UINT64_C(0xDEBE2AC625BAA207));
    assert(staged_at_cut == (mode == STAGED ? 2 : 0));
    if (mode == PACKED) {
        /* Restart while scrolling is still active. The old prediction is
         * retired and the new pool sequence can acquire the bitmap again. */
        assert(scroll_ready && aw_vm_set_part(vm, AW_POOL_PART));
        assert(!vm->restore_workspace && !vm->packed && !vm->backdrop_scene);
        assert(!memcmp(bitmap + room, saved + room, sizeof(bitmap) - room));
        assert(present(NULL, video->pixels, video->palette));
        assert(vm->restore_workspace == restore_workspace);
        /* Execute a text opcode against deliberately overwritten tables in
         * this disposable VM. Both the string and its glyph must be restored
         * before the interpreter reads them. */
        const uint8_t script[] = {0x0E,0,0, 0x0D,0, 0x12,1,0x94,0,0,15, 0x11};
        memset(bitmap + room, 0, sizeof(bitmap) - room);
        assert(aw_assets_write(assets, entries[vm->code_id].store_offset, script, sizeof(script)));
        aw_input keys = {0};
        assert(aw_vm_frame(vm, &keys) && !vm->restore_workspace);
        const uint8_t *glyph = saved + tail + ('Y' - 32) * 8;
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) {
                uint8_t pair = video->pixels[y * AW_VIDEO_STRIDE + x / 2];
                assert(((pair >> (x & 1 ? 0 : 4)) & 15) == ((glyph[y] & (128 >> x)) ? 15 : 0));
            }
    }
    assert(aw_vm_set_part(vm, AW_VM_LAST_PART));
    assert(!vm->restore_workspace && !vm->packed && !scenery_token);
    assert(!memcmp(bitmap + room, saved + room, sizeof(bitmap) - room));
    printf("Pool mode %u: %u frames, %u PCM samples, %u + %u packed bytes, %u bytes read at cuts, %u staged\n",
           mode, frame, samples, packed_size[1], packed_size[2], read_at_cut, staged_at_cut);
}
int main(int argc, char **argv) {
    struct app_state state = {0};
    app = &state;
    assert(argc == 2);
    directory = argv[1];
    for (enum mode variant = ORIGINAL; variant <= EARLY; ++variant) run(variant);
    return 0;
}
