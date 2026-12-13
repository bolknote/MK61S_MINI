"""Replay the shipping APP through 2494 on both physical GRAM placements."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

from gram import build_gram as gram
from tools.apps.another.build_another_app import text_defines

probe, once = gram.probe, gram.once


def build(out, tables):
    src = (probe.p.GAME / "main.c").read_text()
    mark = "static bool flush_exit_job(bool block) {"
    src = once(src, mark, '''static unsigned observed, checked, held, accelerated;
static uint8_t expected[AW_VIDEO_PAGE_BYTES];
static uint16_t colors[16];
extern void aw_host_check_pixels(const uint8_t *, const uint16_t *, unsigned);
''' + mark)
    mark = "            if (result != 2) {\n                storm_exit.pending"
    src = once(src, mark, '''            if (result == 1 && held) {
                aw_host_check_pixels(expected, colors, held);
                checked = held;
                held = 0;
            }
''' + mark)
    mark = "    const bool intro = vm->part == AW_STORM_PART;"
    src = once(src, mark, mark + '''
    const uint8_t *vm_pixels = pixels;
    unsigned altered_row = 0;
    if (intro && ((observed == 2453 && getenv("ALTER_PIXEL")) ||
                  (observed == 2472 && getenv("ALTER_ANCHOR")) ||
                  (observed == 2482 && getenv("ALTER_HEAD")))) {
        static uint8_t changed[AW_VIDEO_PAGE_BYTES];
        memcpy(changed, pixels, sizeof(changed));
        if (observed == 2482) altered_row = head_start() + 8;
        changed[altered_row * AW_VIDEO_STRIDE] ^= 0x10;
        pixels = changed;
    }
    if (intro && (observed == 2450 || observed == 2452)) {
        memcpy(expected, pixels, sizeof(expected));
        memcpy(colors, palette, sizeof(colors));
        held = observed;
    }''')
    mark = "        if (shown) return !input.quit && !pump_failed;"
    src = once(src, mark, '''        if (intro && shown) {
            if (observed >= 2387) {
                if (checked != observed && !storm_exit.pending) {
                    aw_host_check_pixels(pixels,palette,observed);
                    held = 0;
                }
                if (observed < 2454) printf("SCK H %u %08X\\n",observed,aw_storm_frame_hash(vm_pixels,palette));
                if (observed == 2454) {
                    printf("RETAIL WINDOWS %u NEXT %08X\\n",accelerated,aw_storm_frame_hash(pixels,palette));
                }
                if (observed == 2494) {
                    printf("RETAIL END %08X\\n",aw_storm_frame_hash(pixels,palette));
                    input.quit = true;
                }
            }
            ++observed;
        }
''' + mark)
    src = once(src, "    if (n == EXIT_WINDOWS &&", '''    if (n == EXIT_WINDOWS && getenv("STALE_BINDING")) storm_exit.bound_page = 2;
    if (n == EXIT_WINDOWS &&''')
    mark = "    return wait_for_frame_lead(ctx, slot->lead_ms);"
    src = once(src, mark, r'''    printf("LEAD %u %u %u\n", n, slot->lead_ms, slot->pack_ahead);
''' + mark)
    mark = "        const uint32_t *identities = aw_video_band_identities(video);"
    src = once(src, mark, mark + '''
        if (pixels != vm_pixels) {
            static uint32_t changed_ids[AW_VIDEO_BANDS];
            memcpy(changed_ids, identities, sizeof(changed_ids));
            changed_ids[altered_row / AW_VIDEO_BAND_ROWS] = 0;
            identities = changed_ids;
        }''')
    # Count the actual fast path inside the renderer, after all guards.
    renderer = (probe.p.GAME / "display_compact.c").read_text()
    renderer = once(renderer, "        count = d->window_count;", "        extern void used_windows(void); used_windows();\n        count = d->window_count;")
    (out / "display_compact.c").write_text(renderer)
    (out / "main.c").write_text("#include <stdio.h>\n#include <stdlib.h>\n" + src +
                                "\nvoid used_windows(void) { ++accelerated; }\n")
    shutil.copyfile(probe.p.GAME / "display_storm.cpp", out / "display_storm.cpp")
    mock = gram.host_mock()
    mark = '    assert(another_app_main() == 0);'
    mock = once(mock, mark, mark + '''
    if (getenv("BAD_TEXT")) {
        assert(key_waits == 1 && !presents && !graphics && !loading_text && !audio_samples);
        assert(!buffers[1] && !buffers[2] && !buffers[3] && !buffers[4]);
        return 0;
    }''')
    start = mock.index("static unsigned logical_origin(")
    end = mock.index("uint32_t aw_host_startup_millis(", start)
    model = (Path(__file__).resolve().parents[1] / "preload2485/mock.c.inc").read_text()
    model = once(model, "checked_frames == 2483 - 2387",
                 "(checked_frames == 2475 - 2387 || checked_frames == 2483 - 2387)")
    model = once(model, "        if (rebased_page >= 0) {", '''
        if (rebased_page >= 0 && getenv("SINGLE_MOVE")) return 0;
        if (rebased_page >= 0) {''')
    model = once(model, "    origin[page] = shifted_origin;", r'''    printf("REBASE %u\n", 2387 + checked_frames);
    origin[page] = shifted_origin;''')
    mock = mock[:start] + model + "\n" + mock[end:]
    mock = once(mock, 'return gram_service(a,*(const uint32_t *)payload);',
                'return getenv("OLD_PANEL") ? 0 : gram_service(a,*(const uint32_t *)payload);')
    mock = once(mock, 'checked_frames == 67 && strstr(debug_output, "EXIT END 0 0 0")', 'checked_frames == 108')
    mark = "    ++checked_frames;"
    mock = once(mock, mark, r'''    if (frame == 2454) printf("RETAIL GRAM %u %u %d\n",early_rows,late_rows,rebased_page);
''' + mark)
    mark = "        unsigned write_origin = spare_write ? shifted_origin : logical_origin(mock_page);"
    mock = once(mock, mark, r'''        if (checked_frames >= 2475 - 2387 && (spare_write || mock_page != visible_page))
            printf("HIDDEN %u %u\n", 2387 + checked_frames, (unsigned)f->pixel_bytes * 4);
''' + mark)
    units = [out / n if n == "display_compact.c" else probe.p.GAME / n for n in probe.p.SOURCES]
    return probe.p.compile_host(out, units, out / "main.c", mock, defines=text_defines(tables))


def check(data, storm, exit_cache):
    with TemporaryDirectory() as work:
        root = Path(work)
        game = root / "game"
        game.mkdir()
        for f in data.iterdir():
            if f.is_file() and f.name.upper() not in ("AWSTORM.BIN", "AWEXIT.BIN", "AWTEXT.BIN"):
                (game / f.name).symlink_to(f)
        (game / "AWSTORM.BIN").symlink_to(storm)
        content = exit_cache.read_bytes()
        assert len(content) == 25632
        damaged = bytearray(content)
        damaged[32] ^= 0x10
        damaged[32 + 12800] ^= 0x10
        # Use the same tables as the ARM build without requiring a cross compiler.
        dump = root / "tables"
        subprocess.run(["cc", "-std=c11", "-I", probe.p.GAME, "-x", "c", "-", "-o", dump],
                       text=True, check=True, input="""#include <stdio.h>
#include "text.c"
int main(void) {
    return fwrite(aw_font, sizeof(aw_font), 1, stdout) != 1 ||
           fwrite(&packed_strings, sizeof(packed_strings), 1, stdout) != 1;
}
""")
        tables = subprocess.check_output([dump])
        if (data / "AWTEXT.BIN").is_file():
            assert (data / "AWTEXT.BIN").read_bytes() == tables
        (game / "AWTEXT.BIN").write_bytes(tables)
        app = build(root, tables)
        for mode, side, early, late, fast in (
            ("normal", 0, 80, 120, 1), ("normal", 1, 80, 120, 1),
            ("single", 0, 80, 120, 1),
            ("anchor", 0, 80, 120, 1),
            ("head", 0, 80, 120, 1), ("head", 1, 80, 120, 1),
            ("changed", 0, 80, 120, 0),
            ("stale", 0, 80, 120, 0), ("corrupt", 0, 80, 0, 1), ("corrupt", 1, 80, 0, 1),
            ("old", 0, 0, 0, 0), ("missing", 0, 0, 0, 0)
        ):
            target = game / "AWEXIT.BIN"
            target.unlink(missing_ok=True)
            if mode != "missing":
                target.write_bytes(damaged if mode == "corrupt" else content)
            env = {k: v for k, v in os.environ.items()
                   if k not in ("GRAM_SWAP", "OLD_PANEL", "STALE_BINDING", "ALTER_PIXEL", "SINGLE_MOVE",
                                "GRAM_NO_SPARE", "ALTER_ANCHOR", "ALTER_HEAD", "BAD_TEXT")}
            if mode == "anchor": env["ALTER_ANCHOR"] = "1"
            if mode == "head": env["ALTER_HEAD"] = "1"
            if mode == "single": env["SINGLE_MOVE"] = "1"
            if side: env["GRAM_SWAP"] = "1"
            if mode == "old": env["OLD_PANEL"] = "1"
            if mode == "stale": env["STALE_BINDING"] = "1"
            if mode == "changed": env["ALTER_PIXEL"] = "1"
            log = subprocess.check_output([app, game, "profile-pages"], text=True, env=env)
            probe.check_images(log)
            assert f"RETAIL WINDOWS {fast} NEXT 25E314D7" in log.splitlines()
            gram_row = next(line for line in log.splitlines() if line.startswith("RETAIL GRAM "))
            actual_early, actual_late, rebased = map(int, gram_row.split()[2:])
            assert (actual_early, actual_late) == (early, late) and (rebased >= 0) == bool(late), gram_row
            assert "RETAIL END 5CE7BC6F" in log.splitlines()
            rows = [line.split() for line in log.splitlines()]
            moves = [int(row[1]) for row in rows if row[:1] == ["REBASE"]]
            if mode == "normal":
                assert moves == [2451, 2482, 2484], moves
                leads = {int(r[1]): tuple(map(int, r[2:])) for r in rows if r[:1] == ["LEAD"]}
                assert [leads[n] for n in range(2473, 2478)] == [(n, 1) for n in (6, 6, 6, 7, 6)], leads
                assert leads[2486] == (5, 0)
                hidden = [sum(int(r[2]) for r in rows if r[:2] == ["HIDDEN", str(n)]) for n in range(2475, 2486)]
                # The prefix is posted from the previous SHOW. Board traces
                # charge those bytes to the destination frame instead.
                head83, head85 = (72, 64) if side else (64, 72)
                assert hidden == [10240, 10240, 10240, 20480, 40960, 40960, 46080,
                                  12964 + head83 * 640,
                                  (88416 if side else 81680) + 51200 - head83 * 640,
                                  5000 + head85 * 640,
                                  (85620 if side else 86032) - head85 * 640], hidden
            if mode in ("single", "anchor"): assert moves == [2451]
            if mode == "head": assert moves == [2451, 2482, 2484]
            if mode in ("old", "corrupt"): assert not moves
            if mode == "missing": assert moves == [2482, 2484]
            print(f"{mode}, layout {side}: 108 pixel comparisons, moves {moves}, {fast} verified window plan.", flush=True)
        path = game / "AWTEXT.BIN"
        for content in (tables[:-1] + bytes([tables[-1] ^ 1]), tables[:-1], None):
            if content is None:
                path.unlink()
            else:
                path.write_bytes(content)
            run = subprocess.run([app, game, "profile-pages"], text=True, capture_output=True,
                                 env=dict(os.environ, BAD_TEXT="1"), check=True)
            assert "Check AWTEXT.BIN" in run.stderr, run.stderr
        print("Damaged, truncated and missing text resources rejected before playback, buffers released.")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("data", type=Path)
    cli.add_argument("storm", type=Path)
    cli.add_argument("exit_cache", type=Path)
    args = cli.parse_args()
    check(args.data.resolve(), args.storm.resolve(), args.exit_cache.resolve())
