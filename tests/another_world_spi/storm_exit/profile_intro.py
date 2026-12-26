"""Profile the host VM and compare its LCD traffic with the on-board trace.

Only the test executable gets counters. No wall-clock time on the host is
used to estimate device timings. Costs accumulated between calls to present()
include any post-display work of the preceding VM step.
"""
import argparse
import csv
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from check_retail import build, once, probe

FIELDS = (
    "draws", "shapes", "polygons", "page3_polygons", "vertices", "spans",
    "span_pixels", "psram_read_calls", "psram_read_bytes", "psram_write_bytes",
    "asset_reads_512",
)


def with_counters(out, units, main, mock, **options):
    source = main.read_text()
    read = "static bool store_read(void *ctx, uint32_t offset, void *out, uint32_t size) {"
    write = "static bool store_write(void *ctx, uint32_t offset, const void *in, uint32_t size) {"
    decl = "unsigned costs[" + str(len(FIELDS)) + "];\n"
    source = once(source, read, decl + read + """
    ++costs[7];
    costs[8] += size;
    if (assets && offset < assets->used && size == AW_ASSET_PAGE) ++costs[10];""")
    source = once(source, write, write + "\n    costs[9] += size;")
    ready = "    const uint8_t *vm_pixels = pixels;"
    returned = "        if (app->storm_exit.failed) shown = false;"
    for marker, phase in ((ready, "VM"), (returned, "OUT")):
        # The first VM count contains startup and the copy-protection
        # screen. Do not treat it as the cost of intro step zero.
        sample = r'''    if (intro) {
        printf("COST %u PHASE", observed);
        for (unsigned i = 0; i < sizeof(costs) / sizeof(costs[0]); ++i)
            printf(" %u", costs[i]);
        printf("\n");
        memset(costs, 0, sizeof(costs));
    }
'''
        source = once(source, marker, sample.replace("PHASE", phase) + marker)
    main.write_text(source)
    video = next(p for p in units if p.name == "video.c")
    source = "extern " + decl + video.read_text()
    for marker, code in (
        ("static bool draw_shape(shape *s, uint8_t color, uint16_t zoom, point at, unsigned depth) {",
         "if (!depth) ++costs[0];\n    ++costs[1];"),
        ("static bool fill_polygon(shape *s, uint8_t color, point center) {",
         "++costs[2];\n    costs[3] += s->v->draw_page == 3;\n    costs[4] += s->count;"),
        ("    const unsigned from = (unsigned)x1 / 2, to = (unsigned)x2 / 2;",
         "++costs[5];\n    costs[6] += x2 - x1 + 1;"),
    ):
        source = once(source, marker, marker + "\n    " + code)
    counted = out / "video_profile.c"
    counted.write_text(source)
    units = [counted if p == video else p for p in units]
    return probe.p.compile_host(out, units, main, mock, **options)


def profile(game):
    with TemporaryDirectory() as tmp:
        app = build(Path(tmp), (game / "AWTEXT.BIN").read_bytes(), compiler=with_counters)
        log = subprocess.check_output([app, game, "profile-pages"], text=True)
    probe.check_images(log)
    if "INTRO END A4F69CE7" not in log.splitlines():
        raise ValueError("incomplete intro")
    costs = {"VM": [], "OUT": [], "WIRE": []}
    for line in log.splitlines():
        if line.startswith("COST "):
            _, frame, phase, *values = line.split()
            columns = len(FIELDS)
        elif line.startswith("WIRE "):
            phase, frame, *values = line.split()
            columns = 2
        else:
            continue
        if int(frame) != len(costs[phase]) or len(values) != columns:
            raise ValueError(line)
        costs[phase].append(list(map(int, values)))
    if any(len(part) != 2614 for part in costs.values()):
        raise ValueError("expected 2614 samples in each phase")
    return costs


def main():
    if not __debug__:
        raise RuntimeError("the GRAM model requires assertions")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="directory with DOS data and matching APP caches")
    parser.add_argument("csv", type=Path)
    args = parser.parse_args()
    costs = profile(args.game.resolve())
    with args.csv.open("w", newline="", encoding="ascii") as output:
        writer = csv.writer(output, lineterminator="\n")
        writer.writerow(["frame", *FIELDS, "render_read_bytes", "render_write_bytes",
                         "host_front_bytes", "host_back_bytes"])
        for n in range(1, 2614):
            vm = costs["VM"][n]
            writer.writerow([n, *vm, *costs["OUT"][n][8:10], *costs["WIRE"][n]])


if __name__ == "__main__":
    main()
