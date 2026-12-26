"""Replay the shipping APP's full intro on both physical GRAM placements."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

from gram import build_gram as gram
from tools.apps.another.build_another_app import PLAN_BYTES, text_defines

probe, once = gram.probe, gram.once
CUT_BYTES = {38: 11248, 225: 38576, 414: 24, 852: 2400}
PRELOADS = (4, 58, 217, 565, 1258, 2303, 2336, 2352, 2371)


FLASH_FAILURES = ("color", "suffix", "binding", "intervening")


def build(out, tables, *, compiler=None):
    src = (probe.p.GAME / "main.c").read_text()
    mark = "static bool flush_exit_job(bool block) {"
    src = once(src, mark, '''static unsigned observed, checked, held, accelerated;
static uint8_t expected[AW_VIDEO_PAGE_BYTES];
static uint16_t colors[16];
extern void aw_host_check_pixels(const uint8_t *, const uint16_t *, unsigned);
''' + mark)
    mark = "            if (result != 2) {\n                app->storm_exit.pending"
    src = once(src, mark, '''            if (result == 1 && held) {
                aw_host_check_pixels(expected, colors, held);
                checked = held;
                held = 0;
            }
''' + mark)
    # Force retries after successful transfers. Count only real VM writes
    # inside the retry path, independently of any snapshots for the LCD.
    mark = "    return !burst || vm->part != AW_STORM_PART || aw_video_write_displayed(video, 1);"
    src = once(src, mark, """
    if (!burst || vm->part != AW_STORM_PART) return true;
    const unsigned before = retry_bytes;
    tracking_retry = true;
    const bool ok = aw_video_write_displayed(video, 1);
    tracking_retry = false;
    if (retry_bytes - before > 2 * AW_VIDEO_BAND_ROWS * AW_VIDEO_STRIDE) abort();
    return ok;""")
    mark = "static bool store_write(void *ctx, uint32_t offset, const void *in, uint32_t size) {"
    src = once(src, mark, """static unsigned retry_bytes;
static bool tracking_retry;
""" + mark + """
    if (tracking_retry) retry_bytes += size;""")
    mark = "    const bool intro = vm->part == AW_STORM_PART;"
    src = once(src, mark, mark + '''
    const uint8_t *vm_pixels = pixels;
    const uint16_t *vm_palette = palette;
    unsigned altered_row = 0;
    /* Vary a used color in the predecessor or a pixel outside the plan
     * in the target. Leave the VM's own tables and pixels intact. */
    const unsigned edge = observed + !!getenv("BAD_BEFORE");
    const bool cut = edge == 38 || edge == 225 || edge == 414 || edge == 852;
    bool preload = false;
    for (unsigned i = 0; i < AW_STORM_SCENES; ++i)
        if (observed == aw_storm_scene(i)) preload = true;
    if (intro && ((observed == 2354 && getenv("BAD_FILL_COLOR")) ||
                  (observed == 2416 && getenv("BAD_FILL_WHITE_COLOR")) ||
                  (observed == 2457 && getenv("BAD_FILL_TAIL_COLOR")) ||
                  (observed == 2353 && getenv("BAD_FILL_INTERVENING")) ||
                  (observed == 2355 && getenv("BAD_FILL_ANCHOR")) ||
                  (observed == 1318 && getenv("BAD_COLUMN_BASE")) ||
                  (observed == 1340 && getenv("BAD_COLUMN_BASE")) ||
                  (cut && getenv("BAD_BEFORE")) ||
                  ((observed == 54 || observed == 2348) && getenv("SWAP_DURING_LOAD")))) {
        static uint16_t altered[16];
        memcpy(altered, palette, sizeof(altered));
        altered[pixels[0] >> 4] ^= 1;
        palette = altered;
    }
    if (intro && ((observed == 2354 && getenv("BAD_FILL_SUFFIX")) ||
                  (observed == 2357 && getenv("BAD_FILL_INDEX")) ||
                  (observed == 2416 && getenv("BAD_FILL_WHITE_SUFFIX")) ||
                  (observed == 2453 && getenv("ALTER_PIXEL")) ||
                  (observed == 2456 && getenv("BAD_FILL_TAIL_PIXEL")) ||
                  (observed == 1328 && getenv("BAD_COLUMN_PIXEL")) ||
                  (cut && getenv("BAD_AFTER")) ||
                  (preload && getenv("BAD_PRELOAD")) ||
                  (observed == 2472 && getenv("ALTER_ANCHOR")) ||
                  ((observed == 2482 || observed == 2520 || observed == 2559 || observed == 2562) &&
                   getenv("ALTER_HEAD")))) {
        static uint8_t changed[AW_VIDEO_PAGE_BYTES];
        memcpy(changed, pixels, sizeof(changed));
        if (getenv("BAD_PRELOAD")) altered_row = 80;
        if (observed == 2354 || observed == 2416) altered_row = 198;
        if (observed >= 2482) altered_row = head_start() + 8;
        changed[altered_row * AW_VIDEO_STRIDE] ^= 0x10;
        pixels = changed;
    }
    if (intro && (observed == 2450 || observed == 2452)) {
        memcpy(expected, pixels, sizeof(expected));
        memcpy(colors, palette, sizeof(colors));
        held = observed;
    }''')
    mark = "        if (shown) return running();"
    src = once(src, mark, '''        if (intro && shown) {
            if ((!observed || checked != observed) && !app->storm_exit.pending) {
                aw_host_check_pixels(pixels,palette,observed);
                held = 0;
            }
            if (observed >= 2387) {
                if (observed < 2454) printf("SCK H %u %08X\\n",observed,aw_storm_frame_hash(vm_pixels,vm_palette));
                if (observed == 2454) {
                    printf("RETAIL WINDOWS %u NEXT %08X\\n",accelerated,aw_storm_frame_hash(pixels,palette));
                }
                if (observed == 2494)
                    printf("RETAIL END %08X\\n",aw_storm_frame_hash(pixels,palette));
                if (observed == 2613) {
                    printf("INTRO END %08X\\n",aw_storm_frame_hash(pixels,palette));
                    if (getenv("BUSY_BURST")) printf("EARLY VM %u\\n", retry_bytes);
                    input.quit = true;
                }
            }
            ++observed;
        }
''' + mark)
    mark = "    if (step <= EXIT_LAST - EXIT_WINDOWS &&"
    src = once(src, mark, '''    if (n == EXIT_WINDOWS && getenv("STALE_BINDING")) app->storm_exit.bound_page = 2;
    if (n == 2458 && getenv("BAD_FILL_TAIL_BINDING")) app->storm_exit.bound_page = 2;
''' + mark)
    mark = "    return app->storm_exit.capture || wait_for_frame_lead(ctx, slot->lead_ms);"
    src = once(src, mark, r'''    if (observed >= 2453 && observed <= 2460)
        printf("PATCH_LEAD %u %u\n", observed, slot->lead_ms);
''' + mark)
    mark = "    return wait_for_frame_lead(ctx, slot->lead_ms);"
    src = once(src, mark, r'''    printf("LEAD %u %u %u\n", n, slot->lead_ms, slot->pack_ahead);
''' + mark)
    mark = "        const uint32_t *identities = aw_video_band_identities(video);"
    src = once(src, mark, mark + '''
        if (intro && observed == 2359 && getenv("BAD_FILL_LINK"))
            storm->cut_binding = (pages_display->visible ^ 1u) + 1;
        if (intro && observed == 1326 && getenv("BAD_COLUMN_PAGE"))
            storm->cut_binding = (pages_display->visible ^ 1u) + 1;
        if (intro && observed == 2354 && getenv("BAD_FILL_BINDING"))
            app->storm_exit.predicted_fill = 0;
        if (intro && observed == 2416 && getenv("BAD_FILL_WHITE_BINDING"))
            app->storm_exit.predicted_fill = (pages_display->visible ^ 1u) + FLASH_2354;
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
                                r'''
void used_windows(void) {
    if (observed == 2453) ++accelerated;
    else printf("PATCH %u\n", observed);
}
''')
    shutil.copyfile(probe.p.GAME / "display_storm.cpp", out / "display_storm.cpp")
    mock = gram.host_mock()
    mark = "    if (op == MK61_SERVICE_COLOR_DISPLAY) {"
    mock = once(mock, mark, mark + """
        static unsigned lease;
        if (a == MK61_COLOR_SCRATCH_BEGIN) {
            const mk61_service_color_scratch *s = payload;
            assert(all_frames == 2300 && !lease && !s->offset && !s->data && !s->token && s->size == 32);
            if (getenv("OLD_PANEL") || getenv("SINGLE_MOVE") || getenv("NO_SCRATCH")) return 0;
            return lease = 81;
        }
        if (a == MK61_COLOR_SCRATCH_RELEASE) {
            assert(lease && lease == ((mk61_service_color_scratch *)payload)->token);
            lease = 0;
            return 1;
        }
        assert(!lease);
        static unsigned busy_polls;
        if (busy_polls && (a == MK61_COLOR_PRESENT || a == MK61_COLOR_PAGE_SELECT ||
                           a == MK61_COLOR_PAGE_SHOW)) {
            --busy_polls;
            return 2;
        }""")
    mark = "        ++presents; return 1;"
    mock = once(mock, mark, """
        if (getenv("BUSY_BURST") && all_frames >= 2352 && all_frames <= 2378)
            busy_polls = f->pixel_bytes / 350;
""" + mark)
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
                 "(all_frames == 2367 || all_frames == 2443 || " +
                 " || ".join(f"checked_frames == {n} - 2387"
                                    for n in (2475, 2483, 2519, 2521, 2558, 2561)) + ")")
    model = once(model, "        if (rebased_page >= 0) {", '''
        if (rebased_page >= 0 && getenv("SINGLE_MOVE")) return 0;
        if (rebased_page >= 0) {''')
    model = once(model, "    origin[page] = shifted_origin;", r'''    printf("REBASE %u\n", all_frames);
    origin[page] = shifted_origin;''')
    mock = mock[:start] + model + "\n" + mock[end:]
    mock = once(mock, 'return gram_service(a,*(const uint32_t *)payload);',
                'return getenv("OLD_PANEL") ? 0 : gram_service(a,*(const uint32_t *)payload);')
    # Keep the existing GRAM model's clock relative to the first storm frame.
    mock = once(mock, 'static unsigned visible_page, checked_frames;',
                'static unsigned visible_page, checked_frames, all_frames, front_bytes, back_bytes;')
    mock = once(mock, '    assert(frame == 2387 + checked_frames);', r'''    assert(frame == all_frames++);
    printf("WIRE %u %u %u\n", frame, front_bytes, back_bytes);
    front_bytes = back_bytes = 0;''')
    mock = once(mock, 'checked_frames == 67 && strstr(debug_output, "EXIT END 0 0 0")',
                'checked_frames == 2614 - 2387 && all_frames == 2614')
    mark = "    ++checked_frames;"
    mock = once(mock, mark, r'''    if (frame == 2454) printf("RETAIL GRAM %u %u %d\n",early_rows,late_rows,rebased_page);
    if (frame >= 2387) ++checked_frames;''')
    mark = "        unsigned write_origin = spare_write ? shifted_origin : logical_origin(mock_page);"
    mock = once(mock, mark, r'''        if (spare_write || mock_page != visible_page) back_bytes += f->pixel_bytes * 4;
        else front_bytes += f->pixel_bytes * 4;
        if (checked_frames >= 2475 - 2387 && (spare_write || mock_page != visible_page))
            printf("HIDDEN %u %u\n", 2387 + checked_frames, (unsigned)f->pixel_bytes * 4);
''' + mark)
    units = [out / n if n == "display_compact.c" else probe.p.GAME / n for n in probe.p.SOURCES]
    compile_host = compiler or probe.p.compile_host
    return compile_host(out, units, out / "main.c", mock, defines=text_defines(tables))


def check(data, storm, exit_cache):
    with TemporaryDirectory() as work:
        root = Path(work)
        game = root / "game"
        game.mkdir()
        for f in data.iterdir():
            if f.is_file() and f.name.upper() not in ("AWSTORM.BIN", "AWEXIT.BIN", "AWTEXT.BIN"):
                (game / f.name).symlink_to(f)
        (game / "AWSTORM.BIN").symlink_to(storm)
        has_scenes = storm.read_bytes()[:4] == b"AWS6"
        content = exit_cache.read_bytes()
        block = 25632
        assert len(content) in (block, 3 * block)
        extended = content if len(content) == 3 * block else None
        content = content[:block]
        regular = {}
        damaged = bytearray(content)
        damaged[32] ^= 0x10
        damaged[32 + 12800] ^= 0x10
        # Use the same tables as the ARM build without requiring a cross compiler.
        dump = root / "tables"
        subprocess.run(["cc", "-std=c11", "-I", probe.p.GAME, "-x", "c", "-", "-o", dump],
                       text=True, check=True, input="""#include <stdio.h>
#include "display_plan.h"
#include "text.c"
int main(void) {
    return fwrite(&aw_plan, sizeof(aw_plan), 1, stdout) != 1 ||
           fwrite(aw_font, sizeof(aw_font), 1, stdout) != 1 ||
           fwrite(&packed_strings, sizeof(packed_strings), 1, stdout) != 1;
}
""")
        tables = subprocess.check_output([dump])
        if (data / "AWTEXT.BIN").is_file():
            assert (data / "AWTEXT.BIN").read_bytes() in (tables, tables[PLAN_BYTES:])
        (game / "AWTEXT.BIN").write_bytes(tables)
        app = build(root, tables)
        flash_cases = [(failure, side, 80, 120, 1)
                       for failure in FLASH_FAILURES for side in (0, 1)] if has_scenes else []
        for mode, side, early, late, fast in (
            *flash_cases,
            *(("flash_" + key, side, 80, 120, 1)
              for key in ("pixel", "page", "anchor") for side in (0, 1)),
            *(("tail_" + mode, side, 80, 120, 1)
              for mode in ("color", "pixel", "binding") for side in (0, 1)),
            *([("white_" + mode, side, 80, 120, 1)
               for mode in ("color", "suffix", "binding") for side in (0, 1)] if has_scenes else []),
            ("busy", 0, 80, 120, 1), ("busy", 1, 80, 120, 1),
            ("normal", 0, 80, 120, 1), ("normal", 1, 80, 120, 1),
            ("before", 0, 80, 120, 1), ("after", 1, 80, 120, 1),
            ("base", 0, 80, 120, 1), ("base", 1, 80, 120, 1),
            ("column", 0, 80, 120, 1), ("column", 1, 80, 120, 1),
            ("page", 0, 80, 120, 1), ("page", 1, 80, 120, 1),
            ("preload", 0, 80, 120, 1), ("swap", 1, 80, 120, 1),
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
                   if not k.startswith("BAD_FILL_") and k not in ("BUSY_BURST", "GRAM_SWAP", "OLD_PANEL", "STALE_BINDING", "ALTER_PIXEL", "SINGLE_MOVE", "NO_SCRATCH",
                                "GRAM_NO_SPARE", "ALTER_ANCHOR", "ALTER_HEAD", "BAD_TEXT", "BAD_BEFORE", "BAD_AFTER",
                                "BAD_PRELOAD", "SWAP_DURING_LOAD", "BAD_COLUMN_BASE",
                                "BAD_COLUMN_PIXEL", "BAD_COLUMN_PAGE")}
            if mode in FLASH_FAILURES or mode.startswith(("white_", "tail_")):
                env["BAD_FILL_" + mode.upper()] = "1"
            if mode == "busy": env["BUSY_BURST"] = "1"
            if mode == "base": env["BAD_COLUMN_BASE"] = "1"
            if mode == "column": env["BAD_COLUMN_PIXEL"] = "1"
            if mode == "page": env["BAD_COLUMN_PAGE"] = "1"
            if mode == "before": env["BAD_BEFORE"] = "1"
            if mode == "after": env["BAD_AFTER"] = "1"
            if mode == "preload": env["BAD_PRELOAD"] = "1"
            if mode == "swap": env["SWAP_DURING_LOAD"] = "1"
            if mode.startswith("flash_"):
                env[{"flash_pixel": "BAD_FILL_INDEX", "flash_page": "BAD_FILL_LINK",
                     "flash_anchor": "BAD_FILL_ANCHOR"}[mode]] = "1"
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
            assert "INTRO END A4F69CE7" in log.splitlines()
            rows = [line.split() for line in log.splitlines()]
            patches = [int(r[1]) for r in rows if r[:1] == ["PATCH"]]
            wire = {int(r[1]): tuple(map(int, r[2:])) for r in rows if r[:1] == ["WIRE"]}
            # Restoring a correct frame after an unexpected pixel or palette
            # also needs the normal renderer. Only the next edge is safe again.
            skipped = {"base": (1319, 1340, 1341), "column": (1328, 1329),
                       "page": (1326,)}.get(mode, ())
            expected = [n for n in range(1319, 1352) if n not in skipped]
            assert [n for n in patches if 1319 <= n <= 1351] == expected, patches
            intervals = {2353: 52100, 2356: 51304, 2357: 47972, 2358: 37588, 2359: 33872, 2360: 17344}
            if mode in ("intervening", "preload"):
                del intervals[2353]
            if mode == "flash_pixel":
                del intervals[2357], intervals[2358]
            if mode == "flash_anchor":
                del intervals[2356]
            if mode == "flash_page":
                del intervals[2359]
            assert [n for n in patches if 2352 <= n <= 2360] == list(intervals), (mode, patches)
            for n, length in intervals.items():
                assert wire[n] == (length, 0), (mode, n, wire[n])
            # Losing one link invalidates all subsequent patches, even if
            # later VM frames once again have the expected fingerprints.
            stop = {"tail_color": 2457, "tail_pixel": 2456, "tail_binding": 2458}.get(mode, 2461)
            tail = list(range(2454, stop)) if fast else []
            assert [n for n in patches if n >= 2454] == tail, (mode, patches)
            selected = ([2453] + tail) if fast else []
            offsets = [17, 20, 20, 20, 20, 15, 14, 12]
            assert [(int(r[1]), int(r[2])) for r in rows if r[:1] == ["PATCH_LEAD"]] == list(zip(selected, offsets))
            for n in tail:
                size = 22016 if n <= 2456 else 12452 if n == 2457 else 8500
                assert wire[n] == (size, 0), (mode, n, wire[n])
            assert all(wire[n] == (5136, 0) for n in expected)
            assert all(sum(wire[n]) != 5136 for n in skipped)
            patches = [n for n in patches if n < 1319]
            if mode in ("before", "after"):
                assert not patches, patches
                assert all(sum(wire[n]) == 128000 for n in CUT_BYTES)
            else:
                assert patches == list(CUT_BYTES), patches
                for n, size in CUT_BYTES.items():
                    assert wire[n] == (size, 0), (n, wire[n])
            if has_scenes and mode == "preload":
                assert all(sum(wire[n]) > 0 for n in PRELOADS), [wire[n] for n in PRELOADS]
            moves = [int(row[1]) for row in rows if row[:1] == ["REBASE"]]
            sequence = [2451, 2482, 2484, 2520, 2522, 2559, 2562]
            if mode == "normal":
                regular[side] = wire
            if mode.startswith("white_"):
                assert wire[2415] == (0, 76800), wire[2415]
                assert sum(wire[2416]) == 128000, wire[2416]
            if mode in FLASH_FAILURES:
                assert wire[2352] == (0, 51200), wire[2352]
                assert wire[2354] == (0, 128000), wire[2354]
                if mode == "intervening": assert wire[2353] == (0, 128000), wire[2353]
            if mode == "busy":
                written = [int(r[2]) for r in rows if r[:2] == ["EARLY", "VM"]]
                assert len(written) == 1 and written[0] > 0, written
            if mode in ("normal", "busy"):
                assert wire[2354] == (0, 76800 if has_scenes else 128000), wire[2354]
                assert wire[2416] == (0, 51200 if has_scenes else 128000), wire[2416]
                if has_scenes: assert wire[2415] == (0, 76800), wire[2415]
                assert moves == sequence, moves
                if has_scenes:
                    for n in PRELOADS:
                        # Step 2352 shows its prepared page, then seeds the next flash.
                        assert wire[n] == (0, 51200 if n == 2352 else 0), (n, wire[n])
                        expected = [51200, 51200, 25600] if n in (4, 2303) else [25600] * 5
                        if n != 2303:
                            expected.append(0)
                        hidden = [wire[k][1] for k in range(n - len(expected), n)]
                        if n == 4:
                            # The mock also counts loading screens before VM step zero.
                            assert hidden[0] >= expected[0]
                            hidden, expected = hidden[1:], expected[1:]
                        assert hidden == expected, (n, hidden)
                    for start, stop in ((854, 1040), (1376, 1934)):
                        assert all(wire[k][0] == 0 for k in range(start, stop + 1))
                    for n, size in ((5, 128000), (23, 46384), (24, 92704), (2289, 128000),
                                    (2290, 128000), (2299, 92448), (2304, 128000), (2337, 39456),
                                    (2355, 65920), (2372, 128000), (2373, 54056)):
                        assert wire[n] == (0, size), (n, wire[n])
                # The host accepts every transfer immediately. Even then the
                # worker must leave the two heavy updates unobstructed.
                assert wire[2407][1] == wire[2408][1] == 0
                assert [wire[n][1] for n in range(2409, 2414)] == [25600] * 5
                assert [wire[n][1] for n in range(2418, 2421)] == [25600, 51200, 25600]
                for n in (2519, 2558, 2561):
                    assert wire[n][1] == 51200, (n, wire[n])
                for n in (2521, 2523, 2560, 2563):
                    assert wire[n][0] == 0 and 0 < wire[n][1] < 90000, (n, wire[n])
                leads = {int(r[1]): tuple(map(int, r[2:])) for r in rows if r[:1] == ["LEAD"]}
                assert [leads[n] for n in range(2473, 2478)] == [(n, 1) for n in (6, 6, 6, 7, 6)], leads
                assert leads[2486] == (5, 0)
                hidden = [sum(int(r[2]) for r in rows if r[:2] == ["HIDDEN", str(n)]) for n in range(2475, 2486)]
                # The prefix is posted from the previous SHOW. Board traces
                # charge those bytes to the destination frame instead.
                # Earlier cuts can change which logical page is at physical row 0.
                first = rebased == side
                head83, head85 = (72, 64) if first else (64, 72)
                assert hidden == [10240, 10240, 10240, 20480, 40960, 40960, 46080,
                                  12964 + head83 * 640,
                                  (88416 if first else 81680) + 51200 - head83 * 640,
                                  5000 + head85 * 640,
                                  (85620 if first else 86032) - head85 * 640], hidden
            if mode in ("single", "anchor"): assert moves == [2451]
            if mode == "head": assert moves == sequence
            if mode in ("old", "corrupt"): assert not moves
            if mode == "missing": assert moves == sequence[1:]
            print(f"{mode}, layout {side}: 2614 pixel comparisons, moves {moves}, patches {patches}.", flush=True)
        if extended:
            assert has_scenes
            for mode in ("paired", "BUSY_BURST", "SINGLE_MOVE", "NO_SCRATCH", "OLD_PANEL",
                         "bad-first", "bad-second", "palette", "truncated"):
                payload = bytearray(extended)
                if mode in ("bad-first", "bad-second"):
                    off = block if mode == "bad-first" else block * 2
                    for row in (0, 80):
                        payload[off + 32 + row * 160 + 3] ^= 2
                if mode == "palette":
                    payload[block] ^= 2
                if mode == "truncated":
                    payload.pop()
                (game / "AWEXIT.BIN").write_bytes(payload)
                for side in (0, 1):
                    options = dict(env)
                    options.pop("GRAM_SWAP", None)
                    if side:
                        options["GRAM_SWAP"] = "1"
                    if mode.isupper():
                        options[mode] = "1"
                    log = subprocess.check_output([app, game, "profile-pages"], text=True, env=options)
                    probe.check_images(log)
                    assert "INTRO END A4F69CE7" in log.splitlines()
                    rows = [line.split() for line in log.splitlines()]
                    moves = [int(r[1]) for r in rows if r[:1] == ["REBASE"]]
                    wire = {int(r[1]): tuple(map(int, r[2:])) for r in rows if r[:1] == ["WIRE"]}
                    assert len(wire) == 2614
                    if mode in ("paired", "BUSY_BURST"):
                        assert moves == [2304, 2372] + sequence, (mode, moves)
                        # No SD or panel upload on 2371. All four 20-row
                        # strips have already been submitted on 2367..2370.
                        assert wire[2371] == (0, 0)
                        for start in (2300, 2367):
                            for n in range(start, start + 4):
                                front, back = regular[side][n]
                                assert wire[n] == (front, back + 12800), (mode, n, wire[n])
                        assert all(wire[n] == regular[side][n] for n in range(2472, 2495))
                    elif mode == "NO_SCRATCH":
                        assert moves == sequence and wire == regular[side]
                    elif mode == "SINGLE_MOVE":
                        assert moves == [2451]
                    elif mode == "truncated":
                        assert moves == sequence[1:]
                    else:
                        assert moves == ([2304] if mode == "bad-second" else []), (mode, moves)
                    for n in (2304, 2372, 2451):
                        assert sum(wire[n]) == (76800 if n in moves else 128000), (mode, n, wire[n])
                    print(f"Paired cache {mode}, layout {side}: 2614 pixel comparisons, moves {moves}.", flush=True)
        # Exercise the entire file reader and all frames on cache rejection.
        if has_scenes:
            clip = storm.read_bytes()
            target = game / "AWSTORM.BIN"
            (game / "AWEXIT.BIN").write_bytes(content)
            for tag, payload in (("checksum", clip[:-1] + bytes([clip[-1] ^ 3])),
                                 ("truncated", clip[:-1]), ("absent", None)):
                target.unlink(missing_ok=True)
                if payload is not None:
                    target.write_bytes(payload)
                for side in (0, 1):
                    env.pop("GRAM_SWAP", None)
                    if side:
                        env["GRAM_SWAP"] = "1"
                    log = subprocess.check_output([app, game, "profile-pages"], text=True, env=env)
                    assert "INTRO END A4F69CE7" in log.splitlines() and "PATCH " not in log
                    assert log.count("WIRE ") == 2614
                    assert all(f"WIRE {n} 0 0" not in log.splitlines() for n in PRELOADS)
                    print(f"Cache {tag}, layout {side}: 2614 pixel comparisons, normal renderer.", flush=True)
            target.symlink_to(storm)
        path = game / "AWTEXT.BIN"
        for content in (tables[:8] + bytes([tables[8] ^ 1]) + tables[9:],
                        tables[:-1] + bytes([tables[-1] ^ 1]), tables[:-1], None):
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
