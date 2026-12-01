"""Build the 80-row GRAM spare experiment and replay both page placements."""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from storm_exit import build as probe
from storm_exit.gram_layout import dos_frames
sys.path.insert(0, str(HERE.parent))
once = probe.once


def make_cache(out, data):
    frames, _ = dos_frames(data)
    colors = [value for (value,) in struct.iter_unpack("<H", frames[2451])]
    palette = sorted(set(colors))
    if len(palette) != 5:
        raise ValueError("unexpected palette at 2451")
    index = {color: i for i, color in enumerate(palette)}
    pixels = bytes(index[a] << 4 | index[b] for a, b in zip(colors[::2], colors[1::2]))
    # Depending on which logical page held white, the 80 spare rows represent
    # either the top or the bottom of the future frame. Store both possibilities.
    strips = pixels[:80*160] + pixels[120*160:]
    palette.extend([0] * (16 - len(palette)))
    (out / "AWG2451.BIN").write_bytes(struct.pack("<16H", *palette) + strips)
    hashes = []
    for offset in range(0, len(strips), 3200):
        value = 2166136261
        for byte in strips[offset:offset+3200]:
            value = ((value ^ byte) * 16777619) & 0xffffffff
        hashes.append(value)
    (out / "checks.h").write_text(
        "static const uint32_t expected_strips[]={" + ",".join(hex(x)+"u" for x in hashes) + "};\n"
        "static const uint16_t expected_palette[]={" + ",".join(hex(x) for x in palette) + "};\n"
    )


def instrument(out):
    units = probe.instrument(out, False)
    src = (out / 'main.c').read_text()
    src = once(src, 'mode = file_size("AWXCTL.TAG") == 1;', 'mode = file_size("AWXCTL.TAG"); if (mode > 3) {error="bad GRAM mode";goto done;}')
    src = once(src, 'storm_exit_enabled = mode != 0;', 'storm_exit_enabled = mode == 1 || mode == 3;')
    mark = 'static bool wait_for_frame(void *ctx) { return wait_for_frame_lead(ctx, 0); }'
    src = once(src, mark, '''static bool wait_for_frame(void *ctx) {
    unsigned lead = mode == 1 && intro_frame == 2452 ? 4u : mode == 1 && intro_frame == 2453 ? 15u : 0u;
    return wait_for_frame_lead(ctx, lead);
}''')

    mark = 'static bool page_rect(void *ctx,'
    src = once(src, mark, '#include "checks.h"\n#include "gram.h"\n'+mark)
    mark = '    (void)clear;\n    return present_rect(ctx, x, y, width, height, pixels, palette, false);'
    src = once(src, mark, '''    (void)clear;
    if (mode && intro_frame == 2451) {
        if (x != 0 || width != AW_VIDEO_WIDTH || pages_display->selected != gram_white) return false;
        const unsigned top = y > gram_late_y ? y : gram_late_y;
        const unsigned bottom = y + height < gram_late_y + 120 ? y + height : gram_late_y + 120;
        if (top >= bottom) return true;
        pixels += (top - y) * AW_VIDEO_STRIDE;
        y = top;
        height = bottom - top;
    }
    return present_rect(ctx, x, y, width, height, pixels, palette, false);''')
    mark = '        const bool shown = defer_black ? schedule_exit_black(black) : storm->ready && intro'
    src = once(src, mark, '''        if (mode && intro_frame == 2451) {
            if (gram_written != 80 || pages_display->visible == gram_white ||
                aw_storm_frame_hash(pixels,palette) != 0xa4f69ce7u ||
                gram_command(GRAM_REBASE) != 1) return false;
        }
'''+mark)
    mark = '        if (shown) {\n            if (intro_frame == 2350)'
    src = once(src, mark, '''        if (shown) {
            if (mode && intro_frame >= 2443 && intro_frame <= 2446 && !gram_stage(intro_frame)) return false;
            if (intro_frame == 2350)''')
    (out / 'main.c').write_text(src)
    return units


def host_mock():
    mock = probe.mock()
    mark = 'static unsigned visible_page, checked_frames;'
    mock = once(mock, mark, mark+'\n'+(HERE / 'gram_mock.h').read_text())
    mark = 'const uint16_t *pair = &mock_gram[visible_page][2 * i];'
    mock = once(mock, mark, 'const uint16_t *pair = &physical_gram[gram_at(logical_origin(visible_page),2*i)];')
    mark = '        if (a == MK61_COLOR_PAGE_SELECT || a == MK61_COLOR_PAGE_SHOW) {'
    mock = once(mock, mark, '''        if (a == MK61_COLOR_PAGES_BEGIN_V2+1 || a == MK61_COLOR_PAGES_BEGIN_V2+2)
            return gram_service(a,*(const uint32_t *)payload);
'''+mark)
    mock = once(mock, 'if(a==MK61_COLOR_PAGE_SELECT) {++page_selects;', 'if(a==MK61_COLOR_PAGE_SELECT) {spare_write=false; ++page_selects;')
    mark = '                visible_page = *(const uint32_t *)payload;'
    mock = once(mock, mark, '''                if (rebased_page==(int)*(const uint32_t *)payload) assert(late_rows==120);
'''+mark)
    mark = '        for(unsigned row=0;row<f->height;++row)for(unsigned col=0;col<f->width;++col) {'
    mock = once(mock, mark, '''        unsigned write_origin = spare_write ? shifted_origin : logical_origin(mock_page);
        if(spare_write || (rebased_page==(int)mock_page && late_rows<120)) {
            unsigned *count=spare_write?&early_rows:&late_rows;
            const unsigned start=spare_write?early_start:late_start;
            assert(f->x==0 && f->width==320 && f->y==60+start+*count);
            *count+=f->height;assert(*count<=(spare_write?80u:120u));
        }
'''+mark)
    mark = 'mock_gram[mock_page][(f->y-60+row)*320+f->x+col]'
    mock = once(mock, mark, 'physical_gram[gram_at(write_origin,(f->y-60+row)*320+f->x+col)]')
    return mock


def add_strip_measurements(out):
    """Instrument only the extended image, keeping the base ARM image identical."""
    src = (out / "main.c").read_text()
    marker = "        uint32_t begin=measuring() ? exit_now() : 0;"
    src = once(src, marker, "        uint32_t begin=(measuring() || (intro_frame>=2443 && intro_frame<=2448)) ? exit_now() : 0;")
    (out / "main.c").write_text(src)
    meter_path = out / "measure.h"
    meter = meter_path.read_text()
    marker = "static void note_latch(uint32_t begin) {"
    meter = once(meter, marker, """static uint32_t preparation_latch[6], strip_time[4][3];
""" + marker + """
    if (intro_frame>=2443 && intro_frame<=2448) {
        const uint32_t stamp = cs_stamp();
        const unsigned i = intro_frame-2443;
        if (preparation_latch[i] || (int32_t)(stamp - begin) < -2 ||
            (int32_t)(exit_now() - stamp) < -2) stamp_error = true;
        preparation_latch[i] = stamp;
    }
""")
    marker = "static void print_exit(void) {"
    meter = once(meter, marker, marker + """
    for (unsigned i=0; i<6; ++i) {
        if (!preparation_latch[i]) stamp_error = true;
        log_exit("GRAM L %u %u\\n", i+2443, preparation_latch[i]);
    }
    for (unsigned i=0; mode && i<4; ++i)
        log_exit("GRAM S %u %u %u %u\\n", i+2443, strip_time[i][0], strip_time[i][1], strip_time[i][2]);
""")
    meter_path.write_text(meter)
    path = out / "gram.h"
    gram = path.read_text()
    marker = "static bool gram_stage(unsigned n) {"
    gram = once(gram, marker, marker + "\n    const uint32_t start = exit_now();")
    marker = "    if (slot->scratch_bytes < size"
    gram = once(gram, marker, "    const uint32_t read_start = exit_now();\n" + marker)
    marker = "    uint32_t hash = AW_STORM_HASH_INIT;"
    gram = once(gram, marker, "    strip_time[n-2443][0] = exit_now() - read_start;\n" + marker)
    marker = "    if (hash != expected_strips[part]"
    gram = once(gram, marker, "    const uint32_t transfer_start = exit_now();\n" + marker)
    marker = "    gram_written += 20;"
    gram = once(gram, marker, """    const uint32_t done = exit_now();
    strip_time[n-2443][1] = done - transfer_start;
    strip_time[n-2443][2] = done - start;
""" + marker)
    path.write_text(gram)


def check_run(log, mode, trace_strips):
    probe.check_images(log)
    frames = [tuple(map(int, row.split())) for row in re.findall(r"^EXIT F (.+)$", log, re.M)]
    if [(f[0], f[1], f[2], f[4]) for f in frames] != [
        (2449, 2, 1, 0), (2450, 2, 1, 0), (2451, 2, 1, 76800 if mode else 128000),
        (2452, 2, 2, 4664), (2453, 2, 2, 27976)
    ]:
        raise ValueError(f"unexpected display transaction sequence: {frames}")
    scheduled = re.findall(r"^EXIT WORK (\d+) ", log, re.M)
    if len(scheduled) != 1 or bool(int(scheduled[0])) != (mode in (1, 3)) or "EXIT END 0 0 0" not in log:
        raise ValueError("unexpected latch, PCM or observer result")
    if trace_strips:
        latches = re.findall(r"^GRAM L (\d+) (\d+)$", log, re.M)
        if [int(n) for n, _ in latches] != list(range(2443, 2449)):
            raise ValueError("missing early page latch")
        strips = re.findall(r"^GRAM S (\d+) (\d+) (\d+) (\d+)$", log, re.M)
        if [int(n) for n, *_ in strips] != (list(range(2443, 2447)) if mode else []):
            raise ValueError("missing early upload")
        if any(int(total) < int(read) + int(upload) for _, read, upload, total in strips):
            raise ValueError("inconsistent strip measurement")


def build(out, data, cache, toolchain, trace_strips):
    out.mkdir(parents=True, exist_ok=True)
    make_cache(out, data)
    shutil.copyfile(HERE / "gram.h", out / "gram.h")
    units = instrument(out)
    if trace_strips:
        add_strip_measurements(out)
    with TemporaryDirectory(dir=out) as tmp:
        fixture = Path(tmp)
        for f in data.iterdir():
            if f.is_file() and f.name.lower() not in ("awxctl.tag", "awx2451.bin", "awg2451.bin"):
                (fixture / f.name).symlink_to(f)
        (fixture / "AWX2451.BIN").symlink_to(cache)
        (fixture / "AWG2451.BIN").symlink_to(out / "AWG2451.BIN")
        units, app = probe.compile_intro_host(out, units, host_mock(), fixture)
        for swapped in (False, True):
            env = dict(os.environ)
            if swapped:
                env["GRAM_SWAP"] = "1"
            else:
                env.pop("GRAM_SWAP", None)
            for mode in range(4):
                tag = fixture / "AWXCTL.TAG"
                if mode:
                    tag.write_bytes(b"1" * mode)
                else:
                    tag.unlink(missing_ok=True)
                log = subprocess.check_output([app, fixture, "profile-pages"], text=True, env=env)
                check_run(log, mode, trace_strips)
                (out / f"host-{int(swapped)}-{mode}.txt").write_text(log)
                print(f"Page placement {int(swapped)}, mode {mode}: 67 exact frames.")
    probe.package(out, units, "AWGRAM", toolchain)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--data", type=Path, required=True, help="directory with DOS data files")
    cli.add_argument("--cache", type=Path, required=True, help="original AWS5 cache")
    cli.add_argument("--output-dir", type=Path, required=True)
    cli.add_argument("--toolchain", type=Path)
    cli.add_argument("--trace-strips", action="store_true", help="time the preceding page latches and four early uploads")
    args = cli.parse_args()
    build(args.output_dir.resolve(), args.data.resolve(), args.cache.resolve(strict=True),
          args.toolchain, args.trace_strips)
