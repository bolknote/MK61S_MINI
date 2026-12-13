"""A/B the placement of dirty-band writes and INDEX4 packing during the 80-row preload."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("aw86", HERE.parent / "preload2486/build.py")
prior = importlib.util.module_from_spec(loader)
loader.loader.exec_module(prior)
base, once = prior.base, prior.once
baseline = prior.output / "calibrated"
output = Path(".build/aw2475").resolve()


def meter(src):
    src = src[:src.index("/* The compact renderer passes")]
    # Only small rectangles are visible here. Hidden writes can still be 128 kB.
    src = once(src, "    uint32_t stamp, visible_bytes, hidden_bytes;\n    uint32_t cs, enter, leave;",
               "    uint32_t stamp, hidden_bytes, cs, leave;\n    uint16_t visible_bytes, wait;")
    src = once(src, "measuring_spare, pace, meter_error", "measuring_spare, meter_error")
    mark = "static unsigned pcm_misses(void)"
    src = once(src, mark, '#include "batch.h"\n' + mark)
    mark = "    const uint32_t start = index >= 0 ? exit_now() : 0;"
    src = once(src, mark, """    const uint32_t ticks = tracking && visible ? selected_ticks() : 0;
""" + mark)
    mark = "            samples[index].visible_bytes += bytes;"
    return once(src, mark, """            if (tracking) {
                unsigned k = tracking->count++;
                tracking->submit[k] = start - samples[index].leave;
                tracking->cs[k] = ticks;
                if (k == 2) tracking = NULL;
            }
""" + mark)


def main_source(src):
    src = re.sub(r"static volatile uint8_t parity\[\d+\];\n", "", src).replace(" parity[0]=0;", "")
    src = once(src, "pace = mode", "batch = mode")
    src = once(src, "pace, pages_ready", "batch, pages_ready")
    src = once(src, "    (void)ctx; mk61_api->service(); audio_pump(); poll_keys();", """    (void)ctx;
    if (tracking) {
        uint32_t t = exit_now();
        mk61_api->service();
        tracking->service += exit_now() - t;
        t = exit_now(); audio_pump(); tracking->sound += exit_now() - t;
        t = exit_now(); poll_keys(); tracking->keys += exit_now() - t;
    } else {
        mk61_api->service(); audio_pump(); poll_keys();
    }""")
    src = once(src, "        samples[i].enter = exit_now();", "        samples[i].leave = exit_now();")
    src = once(src, "    if (i >= 2) samples[i].leave = exit_now();", """    if (i >= 2) {
        uint32_t end = exit_now(), elapsed = end - samples[i].leave;
        if (elapsed > UINT16_MAX) meter_error = true;
        samples[i].wait = elapsed;
        samples[i].leave = end;
        if (burst_frame()) tracking = current_burst();
    }""")
    src = once(src, "samples[i].leave - samples[i].enter", "samples[i].wait")
    mark = "        if (pages_ready && !aw_display_pages_write_one(pages_display)) return false;"
    src = once(src, mark, """        uint32_t t = tracking ? exit_now() : 0;
""" + mark + """
        if (tracking) tracking->writeback += exit_now() - t;""")
    mark = '                report("PRE PATH'
    return once(src, mark, '                burst_report();\n' + mark)


def compact(src):
    src = once(src, "    if (banded && wait && !full && count) {", """    unsigned packed = 0;
    if (banded && wait && !full && count) {""")
    src = once(src, "extern void visible_cost", "extern bool visible_cost")
    src = once(src, "        visible_cost(bytes, count);", """        /* The staging callback stores snapshots in the reserved final
         * band. Keep the packed INDEX4 rectangles entirely below it. */
        if (visible_cost(bytes, count) && bytes / 4u <= d->scratch_bytes - BAND_BYTES) {
            for (unsigned i = 0; i < count; ++i) {
                const rectangle r = rects[i];
                unsigned width = r.x1 - r.x0;
                for (unsigned row = r.y0; row < r.y1; ++row) {
                    memcpy(d->scratch + packed, pixels + row * AW_VIDEO_STRIDE + r.x0, width);
                    packed += width;
                }
            }
        }""")
    src = once(src, "    const bool clear = !d->valid;",
               "    const uint8_t *queued = packed ? d->scratch : NULL;\n    const bool clear = !d->valid;")
    return once(src, "            if (!contiguous) {", """            if (queued) {
                source = queued;
                queued += rows * row_bytes;
            } else if (!contiguous) {""")


def spare(src):
    mark = "    unsigned page = pages_display->visible;"
    src = once(src, mark, """    if (batch && burst_frame()) current_burst()->pack = exit_now() - current_burst()->pack;
""" + mark)
    mark = "    seed_rows += rows;"
    return once(src, mark, mark + """
    /* The visible snapshot may now be saved before the timer. The pages
     * renderer still owns invalidation if a subsequent transfer fails. */
    if (batch && burst_frame()) {
        uint32_t start = exit_now();
        while (pages_display->pending_bands) {
            if (!aw_display_pages_write_one(pages_display)) return SPARE_FAILURE;
            pump(NULL);
            if (pump_failed || input.quit) return false;
        }
        current_burst()->writeback = exit_now() - start;
    }""")


def retime(out, single):
    header = out / "batch.h"
    header.write_text("#define AW_BURST_PACED\n" + header.read_text())
    # 2473 and 2474 go directly to wait_for_frame. 2475–2477 call it from
    # stage83, after submitting and saving the hidden strip.
    f = out / "spare.h"
    text = f.read_text()
    start = text.index("    /* The visible snapshot")
    stop = text.index("    return wait_for_frame(NULL);", start)
    flush = text[start:stop]
    f.write_text(text[:start] + text[stop:])
    flush = once(flush, "if (batch && burst_frame()) {", "if (early_snapshot) {\n        early_snapshot = false;")
    flush = once(flush, "current_burst()->writeback =", "if (burst_frame()) current_burst()->writeback =")
    flush = once(flush, "return SPARE_FAILURE;", "return false;")
    f = out / "main.c"
    mark = "    const int i = sample_index(scan_frame);"
    text = once(f.read_text(), mark, flush + mark)
    if not single:
        # With the extra 2451 and 2485 code the observer needs smaller
        # counters. Share timer reads at adjacent service boundaries.
        text = prior.cut(text, "    if (tracking) {\n        uint32_t t = exit_now();",
                         "    if (storm_exit.pending) (void)flush_exit_job(false);", """    uint32_t wake = exit_now();
    mk61_api->service();
    uint32_t sound = exit_now();
    audio_pump();
    uint32_t keys = exit_now();
    poll_keys();
    if (tracking) {
        tracking->service += sound - wake;
        tracking->sound += keys - sound;
        tracking->keys += exit_now() - keys;
    }
""")
    f.write_text(text)


def build(single, paced=False, balanced=False):
    if not __debug__:
        raise RuntimeError("run with assertions")
    base.check_pio()
    if not (baseline / "arm/AWP2482.APP").exists():
        prior.build(True)
    if single and not (prior.baseline.parent / "advance/host-B-0-legacy.txt").exists():
        prior.prior.build(advance=True)
    variant = ("paced" if single else "sequence") if paced else ("single" if single else "batch")
    if balanced:
        variant = "balanced-single" if single else "balanced"
    out = output / variant
    out.mkdir(exist_ok=True, parents=True)
    for name in ("cs_stamp.h", "preload.h", "display_storm.cpp", "vm.c", "video.c", "repeat.h"):
        shutil.copyfile(baseline / name, out / name)
    shutil.copyfile(HERE / "batch.h", out / "batch.h")
    for name, patch in (("meter.h", meter), ("main.c", main_source), ("display_compact.c", compact),
                        ("spare.h", spare)):
        (out / name).write_text(patch((baseline / name).read_text()))
    if single:
        # Save the driver's only move for 2483. The in-game renderer handles
        # the 2451 exit and a rejected second reservation at 2485 normally.
        f = out / "main.c"
        f.write_text(prior.cut(f.read_text(), "static uint32_t strip_hash(", "static bool wait_for_exit(",
                               "static bool stage_exit_strip(void) { storm_exit.enabled = false; return true; }\n"))
    if paced:
        retime(out, single)
    if balanced:
        header = out / "batch.h"
        header.write_text("#define AW_BURST_BALANCED\n" + header.read_text())
        f = out / "spare.h"
        f.write_text(once(f.read_text(), "if (batch && burst_frame())", "if (burst_frame())"))
    units = [out / n if (out / n).exists() else base.p.GAME / n for n in base.p.SOURCES]
    prior.validate(out, units, single=single)
    for side in (0, 1):
        ref = prior.prior.traffic((baseline / f"host-B-{side}.txt").read_text())
        for mode in "AB":
            log = (out / f"host-{mode}-{side}.txt").read_text()
            actual = prior.prior.traffic(log)
            if single:
                assert actual[2485] == (2, 1, 0, 128000)
                assert all(actual[n] == ref[n] for n in range(2472, 2483))
            else:
                assert actual == ref
            assert re.findall(r"(?m)^RECT (\d+) 3 ", log) == ["2475", "2476", "2477"]
            if balanced:
                # Check both sides of the cutoff, including the neighbors.
                leads = {int(row[1]): int(row[2]) for row in map(str.split, log.splitlines())
                         if row[:1] == ["PACE"]}
                assert [leads[i] for i in range(2472, 2479)] == [3, 6, 7 if mode == "B" else 6, 6, 7, 6, 9]
                if mode == "A":
                    control = leads
                else:
                    assert [n for n in leads if leads[n] != control[n]] == [2474]
                    print("Only 2474 changes by 1 ms, layout", side, "PASS")
    original = (out / "main.c").read_text()
    padding = 0
    for _ in range(5):
        base.probe.package(out, units, "AWP2482", None)
        size = json.loads((out / "arm/AWP2482.json").read_text())["memory_bytes"]
        if 41353 <= size <= 41356:
            print("APP footprint", size)
            return
        padding += 41355 - size
        if padding <= 0:
            raise ValueError(f"observer too large ({size})")
        mark = "int main(void) {"
        (out / "main.c").write_text(once(original, mark,
            f"static volatile uint8_t parity[{padding}];\n" + mark + " parity[0]=0;"))
    raise ValueError("failed to match the retail memory budget")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    group = cli.add_mutually_exclusive_group()
    group.add_argument("--single", action="store_true", help="use only the 2483 move on the older panel driver")
    group.add_argument("--paced", action="store_true", help="retime the five consecutive three-window updates")
    group.add_argument("--sequence", action="store_true", help="check the new timing with all three moves locally")
    group.add_argument("--balanced", action="store_true", help="retime the preceding update with all three moves")
    group.add_argument("--balanced-single", action="store_true", help="check the same adjustment with one move")
    args = cli.parse_args()
    balanced = args.balanced or args.balanced_single
    build(args.single or args.paced or args.balanced_single, args.paced or args.sequence or balanced, balanced)
