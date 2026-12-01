"""Check the 2452 deferred transfer plus four known 2453 windows, through frame 2454."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

import test_queue52 as queue

gram, probe, once = queue.gram, queue.probe, queue.once
WINDOWS = [(178, 7, 72, 73), (170, 80, 34, 32), (110, 112, 62, 19), (150, 139, 106, 61)]


def instrument(out):
    units = queue.instrument(out)
    src = (out / 'main.c').read_text()
    marker = '#include "queue52.h"'
    src = once(src, marker, marker + '\n#include "windows53.h"')
    # Reuse the full signature already computed to queue 2452.
    src = once(src, 'aw_storm_frame_hash(pixels,palette)==0xb1ba4957u',
               '(windows_previous_hash=aw_storm_frame_hash(pixels,palette))==0xb1ba4957u')
    marker = '        const bool shown = defer_black'
    src = once(src, marker, '''        const uint8_t *original_pixels = pixels;
        const uint16_t *original_palette = palette;
        if (intro_frame == 2453) {
            windows_tracking = true;
            if (getenv("W53_BAD_IDS")) pages_display->identities[pages_display->visible][0] ^= 0x80000000u;
            if (getenv("W53_BAD_PALETTE")) {
                static uint16_t alternate_palette[16];
                memcpy(alternate_palette, palette, sizeof(alternate_palette));
                alternate_palette[7] ^= 0x001fu;
                palette = alternate_palette;
            }
            if (getenv("W53_BAD_SLOT")) pages_display->slot[pages_display->visible]->valid = false;
            if (getenv("W53_BAD_NEW")) {
                /* A real index change outside all four known rectangles. */
                static uint8_t alternate[AW_VIDEO_PAGE_BYTES];
                static uint32_t altered_ids[AW_VIDEO_BANDS];
                memcpy(altered_ids, identities, sizeof(altered_ids));
                altered_ids[0] = 0; /* A modified band has no trusted VM identity. */
                identities = altered_ids;
                memcpy(alternate, pixels, sizeof(alternate));
                alternate[0] ^= 0x10;
                pixels = alternate;
            }
        }
''' + marker)
    marker = '        if (shown) {'
    src = once(src, marker, '''        windows_tracking = false;
        if (intro_frame == 2453) windows_target = NULL;
''' + marker + '''
            if (intro_frame == 2452) bind_windows(palette, identities);
            if (intro_frame == 2453 || intro_frame == 2454) {
                unsigned page = pages_display->visible;
                assert(page < 2 && page == pages_display->selected && !pages_display->pending_bands);
                assert(!pages_display->pending_pixels);
                assert(windows_snapshot(pages_display->slot[page], pixels, palette));
                assert(!memcmp(pages_display->identities[page], identities, sizeof(windows_ids)));
                if (intro_frame == 2454) {
                    aw_host_check_pixels(pixels,palette,intro_frame);
                    log_exit("NEXT 2454 %08X\\n", aw_storm_frame_hash(pixels,palette));
                }
            }''')
    marker = 'aw_storm_frame_hash(pixels,palette));\n            }\n#endif'
    src = once(src, marker, 'aw_storm_frame_hash(original_pixels,original_palette));\n            }\n#endif')
    marker = '    if (intro_frame==2452 && q52_eligible) {'
    src = once(src, marker, '''    if (intro_frame==2453) {
        log_exit("WINDOW %u %u %u %u\\n", x, y, width, height);
        ++windows_rects;
    }
''' + marker)
    marker = '                print_exit();'
    src = once(src, marker, '''                log_exit("WINDOWS53 %u %u %u %u\\n", windows_used, windows_reads, windows_bytes, windows_rects);
''' + marker)
    src = once(src, 'if (++intro_frame > LAST_EXIT)', 'if (++intro_frame == LAST_EXIT+2)')
    (out / 'main.c').write_text(src)
    shutil.copyfile(queue.HERE / 'windows53.h', out / 'windows53.h')
    return patch_renderer(out, units)


def patch_renderer(out, units):
    original = next(p for p in units if p.name == 'display_compact.c')
    src = original.read_text()
    marker = 'static bool read_band('
    src = once(src, marker, '''extern void windows_read(unsigned bytes);
extern void windows_applied(void);
extern bool windows_match(aw_display_compact *, const uint8_t *, const uint16_t *);
''' + marker)
    marker = '    if (!size || size > BAND_BYTES) return false;'
    src = once(src, marker, marker + '\n    windows_read(size);')
    marker = '    if (full) {\n        *dirty'
    rects = ', '.join(f'{{{x//2},{(x+w)//2},{y},{y+h}}}' for x, y, w, h in WINDOWS)
    src = once(src, marker, f'''    if (!full && banded && !shift && !known && windows_match(d, pixels, palette)) {{
        static const rectangle regions[] = {{{rects}}};
        count = sizeof(regions)/sizeof(regions[0]);
        memcpy(rects, regions, sizeof(regions));
        *dirty = (1u << AW_VIDEO_BANDS) - 1u;
        windows_applied();
    }} else if (full) {{
        *dirty''')
    src += '''
#ifdef AW_TRACE_HOST
bool windows_snapshot(aw_display_compact *d, const uint8_t *pixels, const uint16_t *palette) {
    if (!d->valid || memcmp(d->palette, palette, sizeof(d->palette))) return false;
    for (unsigned band=0; band<AW_VIDEO_BANDS; ++band)
        if (!read_band(d,band) || memcmp(d->scratch,pixels+band*BAND_BYTES,BAND_BYTES)) return false;
    return true;
}
#endif
'''
    renderer = out / 'display_compact.c'
    renderer.write_text(src)
    return [renderer if p == original else p for p in units]


def check(out, data, cache):
    out.mkdir(exist_ok=True, parents=True)
    gram.make_cache(out, data)
    shutil.copyfile(gram.HERE/'gram.h', out/'gram.h')
    units = instrument(out)
    with TemporaryDirectory(dir=out) as tmp:
        fixture = Path(tmp)
        for f in data.iterdir():
            if f.is_file() and f.name.lower() not in ('awlead.bin','awg2451.bin','awx2451.bin'):
                (fixture/f.name).symlink_to(f)
        (fixture/'AWX2451.BIN').symlink_to(cache)
        (fixture/'AWG2451.BIN').symlink_to(out/'AWG2451.BIN')
        (fixture/'AWLEAD.BIN').write_bytes(bytes((4,15)))
        mock = once(gram.host_mock(), 'checked_frames == 67', 'checked_frames == 68')
        # A forced change of palette gives 2453 a real hidden-page switch.
        # Its CS signature differs from that expected by the unmodified HIL meter.
        mark = 'checked_frames == 68 && strstr(debug_output, "EXIT END 0 0 0")'
        mock = once(mock, mark, 'checked_frames == 68 && strstr(debug_output, getenv("W53_BAD_PALETTE") ? "EXIT END 0 0 1" : "EXIT END 0 0 0")')
        _, app = probe.compile_intro_host(out, units, mock, fixture)
        following = None
        for case in ('control','candidate','swapped','bad_old','bad_new','bad_ids','bad_slot','bad_palette'):
            env = {k:v for k,v in os.environ.items() if not k.startswith(('W53_', 'Q52_', 'GRAM_'))}
            if case == 'swapped': env['GRAM_SWAP'] = '1'
            elif case != 'candidate': env['W53_'+case.upper()] = '1'
            log = subprocess.check_output([app, fixture, 'profile-pages'], env=env, text=True)
            (out/f'host-{case}.txt').write_text(log)
            probe.check_images(log)
            metrics = next(s for s in log.splitlines() if s.startswith('WINDOWS53 '))
            hit, reads, size, count = map(int, metrics.split()[1:])
            fast = case in ('candidate', 'swapped')
            assert hit == int(fast) and 'QUEUE52 1 1 1 0' in log
            assert ('EXIT END 0 0 1' if case == 'bad_palette' else 'EXIT END 0 0 0') in log
            rects = [tuple(map(int,s.split()[1:])) for s in log.splitlines() if s.startswith('WINDOW ')]
            if case not in ('bad_new', 'bad_slot', 'bad_palette'):
                assert rects == WINDOWS and count == len(rects)
            elif case == 'bad_new':
                assert any(x == 0 and y == 0 for x,y,_,_ in rects)
            else:
                assert sum(w*h for _,_,w,h in rects) == 320*200
            if fast: assert (reads, size) == (0, 0)
            elif case not in ('bad_slot', 'bad_palette'): assert reads == 25 and size > 0
            next_hash = next(s for s in log.splitlines() if s.startswith('NEXT '))
            if following is None: following = next_hash
            assert following == next_hash
            print(case, metrics, next_hash, flush=True)


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--output-dir', type=Path, required=True)
    cli.add_argument('--data', type=Path, required=True)
    cli.add_argument('--cache', type=Path, required=True)
    args = cli.parse_args()
    check(args.output_dir.resolve(), args.data.resolve(), args.cache.resolve(strict=True))
