"""Test DMA overlap and page reuse, optionally isolating the second move."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("phases", HERE.parent / "preload2483/phases/build.py")
phases = importlib.util.module_from_spec(loader)
loader.loader.exec_module(phases)
base, once = phases.base, phases.once
reference = Path(".build/aw2483-timing")


def source(text):
    text = re.sub(r"static volatile uint8_t parity\[\d+\];\n", "", text).replace(" parity[0]=0;", "")
    text = once(text, "static bool page_show(void *ctx, unsigned page) { (void)ctx; return page_control(MK61_COLOR_PAGE_SHOW, page); }",
                """static bool staged85;
static bool stage85(unsigned page);
static bool page_show(void *ctx, unsigned page) {
    (void)ctx;
    if (!page_control(MK61_COLOR_PAGE_SHOW, page)) return false;
    return !candidate || scan_frame != 2483 || stage85(page);
}
static bool use_spare(void) {
    return scan_frame == 2483 || (scan_frame == 2485 && staged85);
}""")
    text = once(text, '    if (scan_frame == 2483) {', '    if (use_spare()) {')
    text = once(text, 'candidate && scan_frame==2482', 'scan_frame==2482')
    text = once(text, 'scan_frame==2483 && !finish83', 'use_spare() && !finish_move')
    text = once(text, '#include "spare.h"', '#include "spare.h"\n#include "repeat.h"')
    return once(text, '                report("PRE PATH', r'''                for (unsigned j = 0; j < 2; ++j)
                    report("DIFF %u %u %u\n", 2483+2*j, comparison[j].us, comparison[j].ticks);
                report("PRE PATH''')


def spare(text):
    text = once(text, "static bool finish83", "static bool finish_move")
    text = once(text, "    if (!candidate && !prepare83_snapshot()) return false;\n", "")
    return once(text, "    unsigned y = seed_first", """    /* REBASE has selected the write target. A redundant SELECT would
     * fence the last transfer before compare can start. */
    if (candidate) pages_display->selected = seed_page;
    unsigned y = seed_first""")


def meter(text):
    text = once(text, "? 2452 : scan_frame;", """? 2452 :
        (measuring_spare && scan_frame == 2483 && op == MK61_COLOR_PRESENT ? 2484 : scan_frame);""")
    return text + """
/* CS low during the compare itself, independently of the VM's wall clock. */
static struct { uint32_t us, ticks; } comparison[2];
void compare_stamp(bool end) {
    if (scan_frame != 2483 && scan_frame != 2485) return;
    unsigned n = (scan_frame - 2483) / 2;
    uint32_t t = exit_now(), ticks = selected_ticks();
    comparison[n].us = end ? t - comparison[n].us : t;
    comparison[n].ticks = end ? ticks - comparison[n].ticks : ticks;
}
"""


def compact(text):
    text = once(text, "    const unsigned band_rows = banded ?", """    extern void compare_stamp(bool end);
    if (banded) compare_stamp(false);
    const unsigned band_rows = banded ?""")
    return once(text, "    if (wait && !wait(ctx))", "    if (banded) compare_stamp(true);\n    if (wait && !wait(ctx))")


def mock():
    text = once(base.check_retail.gram.host_mock(), 'checked_frames == 67 && strstr(debug_output, "EXIT END 0 0 0")',
                'checked_frames == 100')
    start = text.index("static unsigned logical_origin(")
    end = text.index("uint32_t aw_host_startup_millis(", start)
    return text[:start] + (HERE / "mock.c.inc").read_text() + "\n" + text[end:]


def traffic(log):
    return {int(row[2]): tuple(map(int, row[3:5] + row[6:])) for row in map(str.split, log.splitlines())
            if row[:2] == ["PRE", "F"]}


def isolate(out):
    # Keep both variants identical through the display of 2483. Only B
    # requests the second set of spare rows in page_show().
    f = out / "spare.h"
    f.write_text(once(f.read_text(), "if (candidate) pages_display->selected = seed_page;",
                      "pages_display->selected = seed_page;"))
    f = out / "meter.h"
    text = once(f.read_text(), "    unsigned kind, slices;", """    unsigned kind, slices;
    uint32_t cs, released, ready, cs_ready, first;""")
    text = once(text, "    samples[sample].stamp = t;",
                "    samples[sample].cs = selected_ticks();\n    samples[sample].stamp = t;")
    text = once(text, "            samples[index].hidden_bytes += bytes;", """            if (!samples[index].hidden_bytes) samples[index].first = start;
            samples[index].hidden_bytes += bytes;""")
    f.write_text(text)
    f = out / "main.c"
    text = once(f.read_text(), "    if (use_spare() && !finish_move", """    if (scan_frame >= 2483 && scan_frame <= 2485) {
        int i = sample_index(scan_frame);
        samples[i].ready = exit_now();
        samples[i].cs_ready = selected_ticks();
    }
    if (use_spare() && !finish_move""")
    text = once(text, "    /* Fence the last visible write", """    if (scan_frame >= 2482 && scan_frame <= 2484)
        samples[sample_index(scan_frame)].released = exit_now();
    /* Fence the last visible write""")
    # PRE F timestamps are CS edges. Sample all other points relative to
    # the preceding edge so the RP2040 timer and PIO can wrap independently.
    text = once(text, '                report("PRE PATH', r'''                for (unsigned n = 2483; n <= 2485; ++n) {
                    int i = sample_index(n);
                    uint32_t start = samples[i-1].stamp;
                    report("BUS %u %u %u %u %u %u\n", n,
                           samples[i-1].released - start, samples[i].ready - start,
                           samples[i].first - start, samples[i].cs_ready - samples[i-1].cs,
                           samples[i].cs - samples[i-1].cs);
                }
                report("PRE PATH''')
    f.write_text(text)


def advance_move(out):
    """Keep both moves in both modes. Only B submits a prefix at SHOW."""
    f = out / "meter.h"
    text = once(f.read_text(), "static bool measuring_spare,", "static bool posting_ahead, measuring_spare,")
    f.write_text(once(text, "const unsigned owner = op", """const unsigned owner = posting_ahead ? scan_frame + 1 :
        op"""))
    f = out / "spare.h"
    text = f.read_text().split("static bool finish_move(")[0]
    f.write_text(text + (HERE / "advance.h").read_text())
    f = out / "main.c"
    text = once(f.read_text(), "static bool stage85(unsigned page);", """static bool stage85(unsigned page);
static bool start_move(unsigned visible);""")
    text = once(text, "    return !candidate || scan_frame != 2483 || stage85(page);", """    if (candidate && (scan_frame == 2482 || (scan_frame == 2484 && staged85)))
        return start_move(page);
    return scan_frame != 2483 || stage85(page);""")
    text = once(text, "static unsigned seed_first;", """static unsigned seed_first;
static unsigned head_rows(void) { return seed_first ? 72 : 64; }""")
    # Allow corrections to the two speculative strips. When the prefix
    # starts at zero, re-sending any intervening exact rows is harmless.
    text = once(text, """        const unsigned top = y > seed_first ? y : seed_first;
        const unsigned bottom = y + height < seed_first + 80 ? y + height : seed_first + 80;""",
                """        unsigned lo = candidate ? 0 : seed_first;
        unsigned hi = seed_first + 80 + (candidate && !seed_first ? head_rows() : 0);
        const unsigned top = y > lo ? y : lo;
        const unsigned bottom = y + height < hi ? y + height : hi;""")
    f.write_text(text)
    f = out / "display_compact.c"
    text = once(f.read_text(), "static bool read_band(aw_display_compact *d, unsigned band) {", """
extern const aw_display_compact *head_source;
extern uint32_t head_refresh;
static bool read_band(const aw_display_compact *d, unsigned band) {
    if (head_refresh & (1u << band)) d = head_source;""")
    text = once(text, "    if (banded) compare_stamp(true);", """    if (banded) {
        *dirty |= head_refresh;
        head_refresh = 0;
        compare_stamp(true);
    }""")
    f.write_text(text)


def validate(out, units, isolated, advance, sequence=False):
    simulator = mock()
    if sequence:
        # With the retail exit enabled, the first move is at 2451 and
        # the 2475 reservation already reuses the next free area.
        simulator = once(simulator, "checked_frames == 2483 - 2387",
                         "(checked_frames == 2475 - 2387 || checked_frames == 2483 - 2387)")
    if isolated:
        # A redundant select can fence DMA even when all pixel hashes agree.
        simulator = once(simulator, "spare_write=false; ++page_selects;", """assert(rebased_page < 0 || !late_rows ||
                    (checked_frames != 2483 - 2387 && checked_frames != 2485 - 2387) ||
                    mock_page != (unsigned)rebased_page);
                spare_write=false; ++page_selects;""")
    base.p.compile_host(out, units, out / "main.c", simulator, defines=())
    with tempfile.TemporaryDirectory() as work:
        fixture = Path(work)
        for f in phases.data.iterdir():
            if f.is_file() and f.name.upper() not in ("AW2482.CFG", "AWPS82.BIN", "AWPE82.BIN"):
                (fixture / f.name).symlink_to(f)
        for alias, name in (("AWPS82.BIN", "AWSTORM.BIN"), ("AWPE82.BIN", "AWEXIT.BIN")):
            (fixture / alias).symlink_to(phases.data / name)
        for side in (0, 1):
            layout = side ^ int(sequence)
            ref = (reference / f"host-B-{layout}.txt").read_text()
            cases = (("A", False), ("B", False)) if sequence else (("A", False), ("B", True), ("B", False))
            for mode, legacy in cases:
                hashes = base.host(out, units, fixture, mode, side, legacy)
                assert hashes == [r for r in ref.splitlines() if r.startswith("HASH ")]
                suffix = "-legacy" if legacy else ""
                log = (out / f"host-{mode}-{side}{suffix}.txt").read_text()
                actual, expected = traffic(log), traffic(ref)
                if advance and mode == "B":
                    expected[2483] = (2, 1, 0, (88416, 81680)[layout])
                if (mode == "B" or advance) and not legacy:
                    assert ("PRE PATH 3 1" if sequence else "PRE PATH 2 0") in log.splitlines()
                    expected[2484] = (2, 1, 0, expected[2484][3] + 51200)
                    assert 76800 <= actual[2485][3] < 128000
                    expected[2485] = (2, 1, 0, actual[2485][3])
                else:
                    assert "PRE PATH 1 0" in log
                assert actual == expected, (actual, expected)
                if isolated:
                    assert len(re.findall(r"(?m)^BUS ", log)) == 3
                    if not legacy and (advance or mode == "B"):
                        payload = (85620, 86032) if advance and mode == "B" else (85620, 76960)
                        assert actual[2485][3] == payload[layout]
                print(mode+suffix, side, "137 VM hashes, 100 LCD images PASS, hidden bytes",
                      [actual[n][3] for n in (2483, 2484, 2485)], flush=True)


def build(isolated=False, advance=False, sequence=False):
    advance = advance or sequence
    isolated = isolated or advance
    variant = "sequence" if sequence else "advance" if advance else "isolated" if isolated else "probe"
    out = Path(".build/aw2485", variant).resolve()
    if not __debug__:
        raise RuntimeError("run with assertions")
    base.check_pio()
    if not (reference / "arm/AWP2482.APP").exists():
        subprocess.run([sys.executable, HERE.parent / "preload2483/timing/build.py"], check=True)
    out.mkdir(exist_ok=True, parents=True)
    for name in ("preload.h", "display_storm.cpp", "vm.c", "video.c"):
        shutil.copyfile(reference / name, out / name)
    shutil.copyfile(HERE / "repeat.h", out / "repeat.h")
    for name, patch in (("meter.h", meter), ("cs_stamp.h", phases.clock), ("main.c", source), ("spare.h", spare)):
        (out / name).write_text(patch((reference / name).read_text()))
    (out / "display_compact.c").write_text(compact((base.p.GAME / "display_compact.c").read_text()))
    units = [out / n if (out / n).exists() else base.p.GAME / n for n in base.p.SOURCES]
    if isolated:
        isolate(out)
    if advance:
        advance_move(out)
    if sequence:
        f = out / "main.c"
        f.write_text(once(f.read_text(), "    if (scan_frame < 2475) { storm_exit.enabled=false; return true; }\n", ""))
    validate(out, units, isolated, advance, sequence)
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
    group.add_argument("--isolate", action="store_true", help="skip redundant SELECT in both A and B")
    group.add_argument("--advance", action="store_true", help="time a predicted first strip for both moves")
    group.add_argument("--sequence", action="store_true", help="include the previous retail move at 2451")
    args = cli.parse_args()
    build(args.isolate, args.advance, args.sequence)
