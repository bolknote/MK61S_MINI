"""Replay the shipping APP through 2454 on both physical GRAM placements."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

from gram import build_gram as gram

probe, once = gram.probe, gram.once


def build(out):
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
    if (intro && observed == 2453 && getenv("ALTER_PIXEL")) {
        static uint8_t changed[AW_VIDEO_PAGE_BYTES];
        memcpy(changed, pixels, sizeof(changed));
        changed[0] ^= 0x10; /* Outside all four known windows. */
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
                else {
                    printf("RETAIL WINDOWS %u NEXT %08X\\n",accelerated,aw_storm_frame_hash(pixels,palette));
                    input.quit = true;
                }
            }
            ++observed;
        }
''' + mark)
    src = once(src, "    if (n == EXIT_WINDOWS &&", '''    if (n == EXIT_WINDOWS && getenv("STALE_BINDING")) storm_exit.bound_page = 2;
    if (n == EXIT_WINDOWS &&''')
    mark = "        const uint32_t *identities = aw_video_band_identities(video);"
    src = once(src, mark, mark + '''
        if (pixels != vm_pixels) {
            static uint32_t changed_ids[AW_VIDEO_BANDS];
            memcpy(changed_ids, identities, sizeof(changed_ids));
            changed_ids[0] = 0;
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
    mock = once(mock, 'return gram_service(a,*(const uint32_t *)payload);',
                'return getenv("OLD_PANEL") ? 0 : gram_service(a,*(const uint32_t *)payload);')
    mock = once(mock, 'checked_frames == 67 && strstr(debug_output, "EXIT END 0 0 0")', 'checked_frames == 68')
    mock = once(mock, "        fputs(debug_output,stdout);",
                '        printf("RETAIL GRAM %u %u %d\\n",early_rows,late_rows,rebased_page);\n        fputs(debug_output,stdout);')
    units = [out / n if n == "display_compact.c" else probe.p.GAME / n for n in probe.p.SOURCES]
    return probe.p.compile_host(out, units, out / "main.c", mock, defines=())


def check(data, storm, exit_cache):
    with TemporaryDirectory() as work:
        root = Path(work)
        game = root / "game"
        game.mkdir()
        for f in data.iterdir():
            if f.is_file() and f.name.upper() not in ("AWSTORM.BIN", "AWEXIT.BIN"):
                (game / f.name).symlink_to(f)
        (game / "AWSTORM.BIN").symlink_to(storm)
        content = exit_cache.read_bytes()
        assert len(content) == 25632
        damaged = bytearray(content)
        damaged[32] ^= 0x10
        damaged[32 + 12800] ^= 0x10
        app = build(root)
        for mode, side, early, late, fast in (
            ("normal", 0, 80, 120, 1), ("normal", 1, 80, 120, 1),
            ("changed", 0, 80, 120, 0),
            ("stale", 0, 80, 120, 0), ("corrupt", 0, 80, 0, 1), ("corrupt", 1, 80, 0, 1),
            ("old", 0, 0, 0, 0), ("missing", 0, 0, 0, 0)
        ):
            target = game / "AWEXIT.BIN"
            target.unlink(missing_ok=True)
            if mode != "missing":
                target.write_bytes(damaged if mode == "corrupt" else content)
            env = {k: v for k, v in os.environ.items() if k not in ("GRAM_SWAP", "OLD_PANEL", "STALE_BINDING", "ALTER_PIXEL")}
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
            print(f"{mode}, layout {side}: 68 pixel comparisons, {early}/{late} staged rows, {fast} verified window plan.", flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("data", type=Path)
    cli.add_argument("storm", type=Path)
    cli.add_argument("exit_cache", type=Path)
    args = cli.parse_args()
    check(args.data.resolve(), args.storm.resolve(), args.exit_cache.resolve())
