"""Compare a live-pixel preload with the retail display path at 125/24 MHz."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
EXIT = HERE.parent / "storm_exit"
sys.path.insert(0, str(EXIT))
import check_retail
from test_clock import check as check_pio

probe, once = check_retail.probe, check_retail.once
p = probe.p


def sources(out, fast, slim=False):
    for src in [HERE / "preload.h", HERE / "meter.h", EXIT / "cs_stamp.h", p.GAME / "display_storm.cpp"]:
        shutil.copyfile(src, out / src.name)
    video = (p.GAME / "video.c").read_text()
    mark = "bool aw_video_palette(aw_video *v, uint32_t source, uint32_t size, uint8_t index) {"
    video = once(video, mark, "bool scan_palette(aw_video *v, uint32_t source, uint32_t size, uint8_t index, uint16_t *out) {")
    video = once(video, "        v->palette[i] =", "        out[i] =")
    (out / "video.c").write_text(video + "\n" + mark + "\n    return v && scan_palette(v, source, size, index, v->palette);\n}\n")
    src = (p.GAME / "main.c").read_text()
    src = src.replace("services->call(MK61_SERVICE_COLOR_DISPLAY, ", "measured_panel(")
    src = once(src, "static bool flush_exit_job(bool block) {", '''#include "meter.h"
extern bool scan_palette(aw_video *, uint32_t, uint32_t, uint8_t, uint16_t *);
#ifdef AW_TRACE_HOST
#include <stdio.h>
#include <stdlib.h>
extern void aw_host_check_pixels(const uint8_t *, const uint16_t *, unsigned);
static uint8_t held_pixels[AW_VIDEO_PAGE_BYTES];
static uint16_t held_colors[16];
static unsigned held, checked;
#endif
static bool flush_exit_job(bool block) {''')
    mark = "            if (result != 2) {\n                storm_exit.pending"
    src = once(src, mark, '''#ifdef AW_TRACE_HOST
            if (result == 1 && held) {
                aw_host_check_pixels(held_pixels, held_colors, held);
                checked = held;
                held = 0;
            }
#endif
''' + mark)
    mark = "static bool present_pages(void *ctx,"
    src = once(src, mark, '#include "preload.h"\n' + mark)
    mark = "    if (!aw_display_pages_present(pages_display,"
    src = once(src, mark, '''    if (candidate && scan_frame >= 2479 && scan_frame <= 2481 &&
        vm->part == AW_STORM_PART && !lead_ms && !storm->ready) {
        ctx = (void *)pixels;
        wait = preload_wait;
    }
''' + mark)
    boot = "    first_strip = true; last_frame = mk61_api->millis_ms();"
    src = once(src, boot, '''    uint8_t mode = 0;
    if (file_size("AW2482.CFG") != 1 || !file_read("AW2482.CFG", 0, &mode, 1) || (mode != 'A' && mode != 'B')) {
        error = "bad test mode"; goto done;
    }
    candidate = mode == 'B';
    const uint32_t hz = mk61_app_compute_hz(services);
    const bool pio = cs_begin();
    report("PRE BOOT %u %u %u %u %u %u %u %u\\n", candidate, pages_ready, paired_frames,
           storm_exit.enabled, hz, actual_spi_hz, pio, background_cache.size + background_tail.size);
    if (!pages_ready || !paired_frames || !storm_exit.enabled || hz != 125000000u || actual_spi_hz != 24000000u || !pio) {
        error = "pages, cache, clock or PIO"; goto done;
    }
''' + boot)
    src = once(src, "done:\n", "done:\n    cs_end();\n")
    src = once(src, '    if (error) message(error, "Press any key");', '    if (error) report("PRE FAIL %s\\n", error);')
    mark = "static bool frame_wait(void *ctx, unsigned slices) {"
    waiting = '''
    if (scan_frame == 2452) pcm_before = pcm_misses();
    const int index = sample_index(scan_frame);
    if (index >= 0) samples[index].slices = slices;
'''
    begin = "    const bool intro = vm->part == AW_STORM_PART;"
    early = ""
    if fast:
        src = once(src, '"AWSTORM.BIN"', '"AWPS82.BIN"')
        src = once(src, '"AWEXIT.BIN"', '"AWPE82.BIN"')
        mark_part = "    if (!aw_vm_set_part(vm, AW_VM_FIRST_PART))"
        src = once(src, mark_part, '''    vm->vars[0xBC] = 0x10; vm->vars[0xC6] = 0x80;
    vm->vars[0xF2] = 4000; vm->vars[0xDC] = 33;
    if (!aw_vm_set_part(vm, AW_STORM_PART))''')
        start = src.index("    if (!services->call(MK61_SERVICE_AUDIO_STREAM, MK61_AUDIO_OPEN,")
        stop = src.index("    audio_open = true;", start) + len("    audio_open = true;")
        src = src[:start] + src[stop:]
        waiting = '''
    if (scan_frame < 2350) return fast_wait(slices);
    if (!audio_open) {
        mk61_service_audio r = {0}; r.rate = AW_AUDIO_RATE; r.volume = 100;
        if (!services->call(MK61_SERVICE_AUDIO_STREAM, MK61_AUDIO_OPEN, 0, sizeof(r), &r)) return false;
        audio_open = true; next_audio = last_frame = mk61_api->millis_ms();
    }
''' + waiting
        early = '''
    if (!intro || !pages_ready) return false;
    if (scan_frame < 2350) { ++scan_frame; ++storm_exit.frame; ++storm->at; return true; }
'''
    else:
        # The reference exercises the entire retail entry sequence, including texts and sound.
        src = once(src, mark, mark + "\n    (void)fast_wait;")
    src = once(src, mark, mark + waiting)
    src = once(src, begin, begin + early + '''
#ifdef AW_TRACE_HOST
    if (intro && (scan_frame == 2450 || scan_frame == 2452)) {
        memcpy(held_pixels, pixels, sizeof(held_pixels));
        memcpy(held_colors, palette, sizeof(held_colors));
        held = scan_frame;
    }
#endif''')
    mark = "        if (shown) return !input.quit && !pump_failed;"
    src = once(src, mark, '''        if (intro && shown) {
            if (scan_frame == 2350) report("PRE FIRST %08X\\n", aw_storm_frame_hash(pixels,palette));
#ifdef AW_TRACE_HOST
            if (scan_frame >= 2350) printf("HASH %u %08X\\n",scan_frame,aw_storm_frame_hash(pixels,palette));
            if (scan_frame >= 2387) {
                if (checked != scan_frame && !storm_exit.pending) {
                    aw_host_check_pixels(pixels,palette,scan_frame);
                    held = 0;
                }
                if (scan_frame <= 2453) printf("SCK H %u %08X\\n",scan_frame,aw_storm_frame_hash(pixels,palette));
            }
#endif
            if (scan_frame++ == SAMPLE_LAST) {
                while (measured_pending && !input.quit && !pump_failed) {
                    unsigned r = harvest_edge();
                    if (r != 2) { if (!r) meter_error = true; break; }
                    pump(NULL);
                }
                for (unsigned i = 0; i < SAMPLE_COUNT; ++i) {
                    unsigned n = i < 2 ? 2452 + i : SAMPLE_FIRST + i - 2;
                    report("PRE F %u %u %u %u %u %u\\n", n, samples[i].slices, samples[i].kind,
                           samples[i].stamp, samples[i].visible_bytes, samples[i].hidden_bytes);
                }
                report("PRE END %u %u %u %u %u %u %08X\\n", preload.groups, preload.bands,
                       preload.bytes, pcm_before, pcm_misses(), meter_error, aw_storm_frame_hash(pixels,palette));
                report("PRE PATH %u %u\\n", rebases, deferred_windows);
                input.quit = true;
            }
        }
''' + mark)
    units = [out / n if n in ("main.c", "video.c", "display_storm.cpp") else p.GAME / n for n in p.SOURCES]
    if slim:
        # The measured scene is intro-only. Retain the retail two-page path and
        # make unsupported routes fail, to leave both 32 KB direct pages available.
        a = src.index("    const bool gameplay =")
        b = src.index("    if (pages_ready) {\n        const uint32_t *identities", a)
        src = src[:a] + src[b:]
        a = src.index("        if (assets->fault || !wait_for_frame(ctx) || !end_pages())")
        b = src.index("\nstatic void sound(", a)
        src = src[:a] + "    }\n    return false;\n}\n" + src[b:]
        for name in ("end_pages", "restore_pages", "end_scroll"):
            src, count = re.subn(r"^static bool "+name+r"\([^\n]*\n.*?^\}\n", "", src, flags=re.M|re.S)
            assert count == 1
        src = once(src, "static unsigned scroll_offset;\nstatic int16_t previous_shake;\n", "")
        # Unused pre-roll text must never be reached in the displayed sequence.
        vm = (p.GAME / "vm.c").read_text()
        a, b = vm.index("static bool text("), vm.index("bool aw_vm_init(")
        vm = vm[:a] + '''extern bool preroll_text(void);
static bool text(aw_vm *v, uint16_t id, uint16_t x, uint16_t y, uint8_t color) {
    (void)v; (void)id; (void)x; (void)y; (void)color;
    return preroll_text();
}
''' + vm[b:]
        (out / "vm.c").write_text(vm)
        src += "\nbool preroll_text(void) { return scan_frame < 2350; }\n"
        units = [out / "vm.c" if u.name == "vm.c" else u for u in units]
    (out / "main.c").write_text(src)
    return units


def host(out, units, fixture, mode, swap, legacy=False):
    mock = once(check_retail.gram.host_mock(), 'checked_frames == 67 && strstr(debug_output, "EXIT END 0 0 0")', "checked_frames == 100")
    mark = 'return gram_service(a,*(const uint32_t *)payload);'
    mock = once(mock, mark, 'return getenv("GRAM_NO_SPARE") ? 0 : gram_service(a,*(const uint32_t *)payload);')
    app = out / "phase-host"
    if not app.exists():
        app = p.compile_host(out, units, out / "main.c", mock, defines=())
    (fixture / "AW2482.CFG").write_bytes(mode.encode())
    env = {k:v for k,v in os.environ.items() if k not in ("GRAM_SWAP", "GRAM_NO_SPARE")}
    if swap: env["GRAM_SWAP"] = "1"
    if legacy: env["GRAM_NO_SPARE"] = "1"
    proc = subprocess.run([app,fixture,"profile-pages"], text=True, capture_output=True, env=env)
    if proc.returncode:
        raise ValueError(f"{mode}/{swap}: {proc.stderr[-1300:]}\n{proc.stdout[-600:]}")
    probe.check_images(proc.stdout)
    suffix = "-legacy" if legacy else ""
    (out / f"host-{mode}-{swap}{suffix}.txt").write_text(proc.stdout)
    lines = [line for line in proc.stdout.splitlines() if line.startswith("HASH ")]
    assert len(lines) == 137 and lines[0] == "HASH 2350 4FC268F0" and lines[-1] == "HASH 2486 14824B77"
    return lines


def build(out, data, toolchain):
    check_pio()
    out.mkdir(exist_ok=True, parents=True)
    with TemporaryDirectory() as work:
        fixture = Path(work)
        for asset in data.iterdir():
            if asset.is_file() and asset.name.upper() != "AW2482.CFG":
                (fixture / asset.name).symlink_to(asset)
        for alias, cache in (("AWPS82.BIN", "AWSTORM.BIN"), ("AWPE82.BIN", "AWEXIT.BIN")):
            (fixture / alias).symlink_to(data / cache)
        ref_dir = out / "reference"
        ref_dir.mkdir(exist_ok=True)
        for dest, fast, slim in [(ref_dir,False,False), (out,True,True)]:
            (dest / "phase-host").unlink(missing_ok=True)
            units = sources(dest, fast, slim)
            if not fast:
                reference = host(dest, units, fixture, "A", 0)
                for side in (0, 1):
                    for legacy in (False, True):
                        if host(dest, units, fixture, "B", side, legacy) != reference:
                            raise ValueError("preload changed the frames after a normal startup")
            else:
                for mode in "AB":
                    for side in (0,1):
                        for legacy in (False,True):
                            if host(dest,units,fixture,mode,side,legacy) != reference:
                                raise ValueError("pre-roll or hidden writes changed the source frames")
        probe.package(out, units, "AWP2482", toolchain)
        metadata = out / "arm/AWP2482.json"
        size = json.loads(metadata.read_text())["memory_bytes"]
        retail_size = struct.unpack_from("<I", (data / "ANOTHER.APP").read_bytes(), 32)[0]
        if size > retail_size: raise ValueError("the observer displaces resources available to the retail APP")
        if size < retail_size:
            path = out / "main.c"
            original = path.read_text()
            padding = 0
            for _ in range(3):
                padding += retail_size - size
                mark = "int main(void) {"
                path.write_text(once(original, mark, f"static volatile uint8_t parity[{padding}];\n" + mark + "\n    parity[0] = 0;"))
                probe.package(out, units, "AWP2482", toolchain)
                size = json.loads(metadata.read_text())["memory_bytes"]
                if size == retail_size: break
        if json.loads(metadata.read_text())["memory_bytes"] != retail_size:
            raise ValueError("the test and retail images must leave identical SRAM for video pages")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--data", type=Path, required=True)
    cli.add_argument("--toolchain", type=Path)
    opt = cli.parse_args()
    build(opt.out.resolve(),opt.data.resolve(),opt.toolchain)
