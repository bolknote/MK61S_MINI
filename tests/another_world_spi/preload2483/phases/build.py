"""Instrument the paired PSRAM probes without changing the retail APP."""
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("preload82", HERE.parents[1] / "preload2482/build.py")
base = importlib.util.module_from_spec(loader)
loader.loader.exec_module(base)
once = base.once
out = Path(".build/aw2483-phases").resolve()
reference = Path(".build/aw2483-direct")
data = Path(".build/game-library/sd/Games/Another World").resolve()


def clock(source):
    # Three instructions from wire.pio:selected. SM0 times CS rises as before.
    source = once(source, "#define exit_now aw_phase_mock_us", """#define exit_now aw_phase_mock_us
static uint32_t selected_ticks(void) { return 0; }""")
    source = once(source, "    XP(0) = 1;\n    return true;", """    XP(0x48 + 4 * 7) = 0x00c9; // jmp pin 9
    XP(0x48 + 4 * 8) = 0x0047; // jmp x-- 7
    XP(0x48 + 4 * 9) = 7;      // jmp 7
    XSM(1, 4) = (13u << 24) | (9u << 12) | (7u << 7);
    XSM(1, 16) = 0xa02b;
    XSM(1, 16) = 7;
    XP(0) = 3;
    return true;""")
    source = once(source, "    XP(0) = 0;\n    const uint32_t now", "    XP(0) = 2;\n    const uint32_t now")
    source = once(source, "    XP(0) = 1;", "    XP(0) = 3;")
    return once(source, "#define XRESET", """static uint32_t selected_ticks(void) {
    XSM(1, 16) = 0xa0c1; // mov isr, x
    XSM(1, 16) = 0x8000; // push noblock
    return ~XP(0x24);
}
#define XRESET""")


def meter(source):
    mark = "static void record_edge("
    source = once(source, mark, '#include "profile.h"\n' + mark)
    source = once(source, "    samples[sample].stamp = t;", """    if (kind == 1) flip_event(t);
    samples[sample].stamp = t;""")
    # Keep the existing busy loop and its concurrent snapshot writes. Only
    # when the worker is idle, sample the pixel CS edge before SHOW overwrites it.
    mark = "    const uint32_t start = index >= 0 ? exit_now() : 0;"
    source = once(source, mark, """    if (tracing && op == MK61_COLOR_PAGE_SHOW) {
        if (panel_write_page != *(const uint32_t *)payload) return 0;
        unsigned idle = services->call(MK61_SERVICE_COLOR_DISPLAY, MK61_COLOR_PAGE_SELECT, 0, size, payload);
        if (idle != 1) return idle;
        point(SHOW_BEGIN, cs_stamp());
    }
""" + mark)
    source = once(source, "        if (op == MK61_COLOR_PAGE_REBASE) ++rebases;", """        if (op == MK61_COLOR_PAGE_REBASE) {
            ++rebases;
            point(REBASED, 0);
        } else if (tracing) point(SELECT_END, cs_stamp());""")
    return once(source, "        if (visible) {", """        point(ACCEPT, start);
        if (visible) {""")


def main_source(source):
    source = re.sub(r"static volatile uint8_t parity\[\d+\];\n", "", source).replace(" parity[0]=0;", "")
    mark = "    return services->call(MK61_SERVICE_BUFFER, op, 0, sizeof(r), &r) != 0;"
    source = once(source, mark, """    uint32_t start = operation_start();
    bool ok = services->call(MK61_SERVICE_BUFFER, op, 0, sizeof(r), &r) != 0;
    if (tracing) {
        if (op == MK61_BUFFER_READ) totals.reads += exit_now() - start;
        else totals.writes += exit_now() - start;
    }
    return ok;""")
    for mark, before in [
        ("    (void)ctx; mk61_api->service(); audio_pump(); poll_keys();", "    uint32_t start = operation_start();"),
        ("    const uint32_t deadline = last_frame - lead_ms;", "    point(TIMER_BEGIN, last_frame - lead_ms - mk61_api->millis_ms());"),
        ("    if (scan_frame < 2350) return fast_wait(slices);", "    point(VM_WAIT, 0);"),
        ("    const uint32_t value = page;\n    for (;;) {", "    if (operation == MK61_COLOR_PAGE_SELECT) point(SELECT_BEGIN, page);"),
        ("    const bool intro = vm->part == AW_STORM_PART;", "    point(READY, 0);"),
        ("            if (scan_frame++ == SAMPLE_LAST) {", "            if (scan_frame == 2482 || scan_frame == 2484) point(RELEASE, 0);"),
        ('                report("SNAP ', "                report_events();"),
    ]:
        source = once(source, mark, before + "\n" + mark)
    source = once(source, "        aw_storm_pump(storm, pages_display, &storm_lcd, NULL);",
                  "        aw_storm_pump(storm, pages_display, &storm_lcd, NULL);\n    if (tracing) totals.pumps += exit_now() - start;")
    source = once(source, "    for (;;) {\n        const unsigned result = try_rect(ctx,",
                  "    point(REQUEST, width * height * 2);\n    for (;;) {\n        const unsigned result = try_rect(ctx,")
    mark = "    return !input.quit && !pump_failed;\n}\n/* The last hidden"
    return once(source, mark, "    point(TIMER_END, 0);\n" + mark)


def wrap(source, function, args, index):
    start = source.index("bool " + function + "(")
    signature = source[start:source.index("{", start)].strip()
    source = once(source, signature + " {", "static " + signature.replace(function, function + "_body") + " {")
    return source + f"""
{signature} {{
    extern uint32_t operation_start(void);
    extern void operation_end(unsigned, uint32_t);
    uint32_t start = operation_start();
    bool ok = {function}_body({args});
    operation_end({index}, start);
    return ok;
}}
"""


def build():
    base.check_pio()
    if not (reference / "arm/AWP2482.APP").exists():
        subprocess.run([sys.executable, HERE.parent / "direct/build.py"], check=True)
    out.mkdir(exist_ok=True, parents=True)
    for name in ("spare.h", "preload.h", "display_storm.cpp", "vm.c"):
        shutil.copyfile(reference / name, out / name)
    shutil.copyfile(HERE / "profile.h", out / "profile.h")
    for name, patch in (("meter.h", meter), ("cs_stamp.h", clock), ("main.c", main_source)):
        (out / name).write_text(patch((reference / name).read_text()))
    video = wrap((reference / "video.c").read_text(), "aw_video_copy", "v, src, dst, scroll", 1)
    (out / "video.c").write_text(wrap(video, "aw_video_polygon", "v, base, size, offset, zoom, x, y", 2))
    (out / "display_compact.c").write_text(wrap((reference / "display_compact.c").read_text(),
                                               "aw_display_band_store", "d, band, source", 0))
    units = [out / n if (out / n).exists() else base.p.GAME / n for n in base.p.SOURCES]
    (out / "phase-host").unlink(missing_ok=True)
    with tempfile.TemporaryDirectory() as work:
        fixture = Path(work)
        for f in data.iterdir():
            if f.is_file() and f.name.upper() != "AW2482.CFG":
                (fixture / f.name).symlink_to(f)
        for alias, name in (("AWPS82.BIN", "AWSTORM.BIN"), ("AWPE82.BIN", "AWEXIT.BIN")):
            (fixture / alias).symlink_to(data / name)
        for side in (0, 1):
            for mode in "AB":
                hashes = base.host(out, units, fixture, mode, side)
                name = f"host-{mode}-{side}.txt"
                ref = (reference / name).read_text().splitlines()
                assert hashes == [line for line in ref if line.startswith("HASH ")]
                def traffic(lines):
                    return [r.split()[:5] + r.split()[6:] for r in lines if r.startswith("PRE F ")]
                assert traffic(ref) == traffic((out / name).read_text().splitlines())
                print(mode, side, "137 VM hashes, 100 LCD images, identical SPI payloads", flush=True)
    source = (out / "main.c").read_text()
    padding = 0
    for _ in range(5):
        base.probe.package(out, units, "AWP2482", None)
        size = json.loads((out / "arm/AWP2482.json").read_text())["memory_bytes"]
        if 41353 <= size <= 41356:
            return
        padding += 41355 - size
        if padding <= 0:
            raise ValueError(f"observer too large ({size})")
        mark = "int main(void) {"
        (out / "main.c").write_text(once(source, mark,
            f"static volatile uint8_t parity[{padding}];\n" + mark + " parity[0]=0;"))
    raise ValueError("failed to match the retail memory budget")


if __name__ == "__main__":
    build()
