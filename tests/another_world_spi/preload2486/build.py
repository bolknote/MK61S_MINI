"""Time visible INDEX4 updates against the same three-move sequence in both arms."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import tempfile

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("aw85", HERE.parent / "preload2485/build.py")
prior = importlib.util.module_from_spec(loader)
loader.loader.exec_module(prior)
base, once = prior.base, prior.once
baseline = Path(".build/aw2485/sequence")
output = Path(".build/aw2486").resolve()
EXTRA = "EAE1AC0F 5C5643BF A37F1F1F BC6D330F 96FDCE17 5A739C67 1293F46F 5CE7BC6F".split()


def cut(src, start, stop, replacement=""):
    left = src.index(start)
    return src[:left] + replacement + src[src.index(stop, left):]


def meter(src, calibrated):
    src = once(src, "SAMPLE_FIRST = 2478, SAMPLE_LAST = 2486", "SAMPLE_FIRST = 2472, SAMPLE_LAST = 2494")
    src = once(src, "candidate, meter_error;", "pace, meter_error;\nstatic const bool candidate = true;")
    src = once(src, "unsigned kind, slices;\n    uint32_t cs, released, ready, cs_ready, first;",
               "uint32_t cs, enter, leave;\n    uint8_t kind, slices, lead;")
    src = once(src, "            if (!samples[index].hidden_bytes) samples[index].first = start;\n", "")
    instrument = src[:src.index("/* CS low during the compare")] + """
/* The compact renderer passes a wait callback only for the visible page.
 * Estimate RGB565 transfer + setup at 24 MHz. The original VM deadline
 * still anchors the following frame, even when the pump wakes up late. */
static unsigned advance_ms;
void visible_cost(unsigned bytes, unsigned count) {
    if (!pace || scan_frame < SAMPLE_FIRST || scan_frame > SAMPLE_LAST) return;
    unsigned ms = (bytes + 1250u) / 2500u + count - 1u;
    advance_ms = ms > 6u ? 6u : ms;
}
"""
    if calibrated:
        # A repeats the first series' B. The fit includes time after the
        # wait, not just clocks on the wire. One formula covers the window.
        instrument = once(instrument,
                          "    if (!pace || scan_frame < SAMPLE_FIRST || scan_frame > SAMPLE_LAST) return;",
                          """    if (scan_frame < SAMPLE_FIRST || scan_frame > SAMPLE_LAST) return;
    if (pace) {
        unsigned lead = (bytes + 4000u * count) / 2160u;
        advance_ms = lead > 9u ? 9u : lead;
        return;
    }""")
    return instrument


def compact(src):
    src = cut(src, "    extern void compare_stamp", "    const unsigned band_rows")
    src = once(src, "        compare_stamp(true);\n", "")
    return once(src, "    if (wait && !wait(ctx)) return false;", """    if (banded && wait && !full && count) {
        extern void visible_cost(unsigned bytes, unsigned count);
        unsigned bytes = 0;
        for (unsigned i = 0; i < count; ++i) {
            /* Each packed byte represents two pixels, four RGB565 bytes. */
            const rectangle r = rects[i];
            bytes += (r.x1 - r.x0) * (r.y1 - r.y0) * 4u;
        }
        visible_cost(bytes, count);
    }
    if (wait && !wait(ctx)) return false;""")


def main_source(src):
    src = re.sub(r"static volatile uint8_t parity\[\d+\];\n", "", src).replace(" parity[0]=0;", "")
    src = once(src, "candidate = mode", "pace = mode")
    src = once(src, "candidate, pages_ready", "pace, pages_ready")
    src = cut(src, "    if (scan_frame >= 2483 && scan_frame <= 2485) {\n        int i = sample_index",
              "    if (use_spare()", "    advance_ms = 0;\n")
    src = cut(src, "    if (scan_frame >= 2482 && scan_frame <= 2484)\n        samples[", "    /* Fence the last")
    src = once(src, "    const uint32_t deadline = last_frame - lead_ms;", """    const int i = sample_index(scan_frame);
    if (i >= 2) {
        if (!lead_ms && pages_display->visible == pages_display->selected)
            lead_ms = advance_ms;
        samples[i].lead = lead_ms;
        samples[i].enter = exit_now();
    }
    const uint32_t deadline = last_frame - lead_ms;""")
    mark = "    return !input.quit && !pump_failed;\n}\n/* The last hidden"
    src = once(src, mark, "    if (i >= 2) samples[i].leave = exit_now();\n" + mark)
    src = once(src, 'if (scan_frame >= 2350) printf("HASH',
               r'''if (scan_frame > 2486) printf("MORE %u %08X\n",scan_frame,aw_storm_frame_hash(pixels,palette));
            else if (scan_frame >= 2350) printf("HASH''')
    return cut(src, '                report("SNAP', '                report("PRE PATH', r'''                for (unsigned i = 2; i < SAMPLE_COUNT; ++i)
                    report("PACE %u %u %u %u %u\n", SAMPLE_FIRST+i-2, samples[i].lead,
                           samples[i].leave - samples[i].enter, samples[i].stamp - samples[i].leave,
                           samples[i].cs);
''')


def validate(out, units, *, single=False):
    mock = once((baseline / "mock.c").read_text(), "checked_frames == 100", "checked_frames == 108")
    if single:
        # A one-move panel refuses every reservation after the first REBASE.
        mock = once(mock, 'if (getenv("GRAM_NO_SPARE")) return 0;', 'return 0;')
    base.p.compile_host(out, units, out / "main.c", mock, defines=())
    with tempfile.TemporaryDirectory() as work:
        fixture = Path(work)
        for f in prior.phases.data.iterdir():
            if f.is_file() and f.name.upper() not in ("AW2482.CFG", "AWPS82.BIN", "AWPE82.BIN"):
                (fixture / f.name).symlink_to(f)
        for alias, name in (("AWPS82.BIN", "AWSTORM.BIN"), ("AWPE82.BIN", "AWEXIT.BIN")):
            (fixture / alias).symlink_to(fixture / name)
        for side in (0, 1):
            ref = ((baseline.parent / "advance" / f"host-B-{side}-legacy.txt") if single
                   else (baseline / f"host-B-{side}.txt")).read_text()
            expected = prior.traffic(ref)
            for mode in "AB":
                hashes = base.host(out, units, fixture, mode, side)
                assert hashes == [line for line in ref.splitlines() if line.startswith("HASH ")]
                log = (out / f"host-{mode}-{side}.txt").read_text()
                assert [line for line in log.splitlines() if line.startswith("MORE ")] == [
                    f"MORE {n} {v}" for n, v in enumerate(EXTRA, 2487)]
                actual = prior.traffic(log)
                assert all(actual[k] == v for k, v in expected.items())
                assert ("PRE PATH 1 0" if single else "PRE PATH 3 1") in log.splitlines()
                if mode == "A":
                    expected = actual
                assert actual == expected
                print(mode, side, "145 VM hashes, 108 LCD images, identical traffic PASS", flush=True)


def build(calibrated):
    out = output / ("calibrated" if calibrated else "probe")
    if not __debug__:
        raise RuntimeError("run with assertions")
    base.check_pio()
    if not (baseline / "arm/AWP2482.APP").exists():
        prior.build(sequence=True)
    out.mkdir(exist_ok=True, parents=True)
    for name in ("cs_stamp.h", "preload.h", "display_storm.cpp", "vm.c", "video.c", "repeat.h"):
        shutil.copyfile(baseline / name, out / name)
    (out / "meter.h").write_text(meter((baseline / "meter.h").read_text(), calibrated))
    for name, patch in (("main.c", main_source), ("display_compact.c", compact)):
        (out / name).write_text(patch((baseline / name).read_text()))
    # Remove the old snapshot diagnostics. The store, pump and identity changes stay in place.
    spare = (baseline / "spare.h").read_text()
    spare = re.sub(r"(?m)^[ \t]*(?:static uint32_t snapshot_us,|uint32_t (?:begin|t) = exit_now|"
                   r"(?:read_us|pack_us) \+=|t=exit_now|snapshot_(?:us|frame)=).*\n", "", spare)
    (out / "spare.h").write_text(spare)
    units = [out / n if (out / n).exists() else base.p.GAME / n for n in base.p.SOURCES]
    validate(out, units)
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
    cli.add_argument("--calibrated", action="store_true", help="compare two visible-write estimates")
    build(cli.parse_args().calibrated)
