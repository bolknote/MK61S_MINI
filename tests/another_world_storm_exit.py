"""Check the retail renderer at the exit from the black and white flashes."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

EDGE = Path(__file__).resolve().parent / "another_world_spi/writeback/edge"
sys.path.insert(0, str(EDGE))
from build_edge import check_images, once, p


def build(out, transform=None):
    out.mkdir()
    main = (p.GAME / "main.c").read_text()
    if transform is not None:
        main = transform(main)
    landmark = "static bool frame_wait(void *ctx, unsigned slices) {"
    main = once(main, landmark, """unsigned exit_frame;
static unsigned exit_slices;
""" + landmark + "\n    exit_slices = slices;")
    # This synthetic clock advances by a millisecond on every API read. At the
    # end of 2,448 simulated frames it is over a second late. Also exercise a
    # renderer that reaches the two final solid pages on schedule.
    landmark = "    last_frame = aw_frame_deadline(last_frame, mk61_api->millis_ms(), slices);"
    main = once(main, landmark, landmark + """
    if (exit_frame == 2448 && !getenv("AW_EXIT_LATE"))
        last_frame = mk61_api->millis_ms() + slices * AW_FRAME_SLICE_MS;
""")
    landmark = "    const bool intro = vm->part == AW_STORM_PART;"
    main = once(main, landmark, landmark + """
    if (intro && exit_frame == 2450) {
        extern void expect_black_flip(const uint8_t *, const uint16_t *, uint32_t);
        expect_black_flip(pixels, palette, last_frame);
        if (getenv("AW_EXIT_MISMATCH")) storm->tail.black_hash ^= 1u;
    }
""")
    landmark = "        if (shown) return !input.quit && !pump_failed;"
    main = once(main, landmark, """        if (intro && shown) {
            extern void aw_host_check_pixels(const uint8_t *, const uint16_t *, unsigned);
            extern void report_exit_frame(unsigned, unsigned);
            if (exit_frame >= 2387) {
                if (exit_frame != 2450) aw_host_check_pixels(pixels, palette, exit_frame);
                printf("SCK H %u %08X\\n", exit_frame, aw_storm_frame_hash(pixels, palette));
                if (exit_frame >= 2448) report_exit_frame(exit_frame, exit_slices);
            }
            if (++exit_frame == 2454) input.quit = true;
        }
""" + landmark)
    (out / "main.c").write_text("#include <stdio.h>\n#include <stdlib.h>\n" + main)

    mock = p.host_mock()
    landmark = "static unsigned visible_page, checked_frames;"
    mock = once(mock, landmark, landmark + """
extern unsigned exit_frame;
static unsigned pixel_bytes, visible_bytes, flips;
static uint8_t expected_indices[AW_VIDEO_PAGE_BYTES];
static uint16_t expected_palette[16];
static uint32_t black_deadline;
static bool black_pending, retried_flip;

void expect_black_flip(const uint8_t *pixels, const uint16_t *palette, uint32_t deadline) {
    assert(!black_pending);
    memcpy(expected_indices, pixels, sizeof(expected_indices));
    memcpy(expected_palette, palette, sizeof(expected_palette));
    black_deadline = deadline;
    black_pending = true;
}

void report_exit_frame(unsigned frame, unsigned slices) {
    printf("EXIT %u %u %u %u %u %u\\n", frame, slices, pixel_bytes, visible_bytes, flips, black_pending);
    pixel_bytes = visible_bytes = flips = 0;
}
""")
    landmark = "                visible_page = *(const uint32_t *)payload;"
    mock = once(mock, landmark, landmark + """
                if (exit_frame >= 2448) ++flips;
                if (black_pending) {
                    assert((int32_t)(now_ms - black_deadline) >= 0);
                    aw_host_check_pixels(expected_indices, expected_palette, 2450);
                    black_pending = false;
                }
""")
    landmark = "        if (a == MK61_COLOR_PAGE_SELECT || a == MK61_COLOR_PAGE_SHOW) {"
    mock = once(mock, landmark, landmark + """
            if (a == MK61_COLOR_PAGE_SHOW && black_pending && !retried_flip && getenv("AW_EXIT_BUSY")) {
                retried_flip = true;
                return 2;
            }
""")
    landmark = "        ++presents; return 1;"
    mock = once(mock, landmark, """        if (exit_frame >= 2448) {
            const unsigned bytes = 2 * f->width * f->height;
            assert(!black_pending || mock_page != visible_page);
            pixel_bytes += bytes;
            if (mock_page == visible_page) visible_bytes += bytes;
        }
""" + landmark)
    landmark = "    if (op == MK61_SERVICE_CAPABILITIES)"
    mock = once(mock, landmark, """    if (op == MK61_SERVICE_COMPUTE) {
        if (a == MK61_COMPUTE_PROBE) return MK61_COMPUTE_MAGIC;
        if (a == MK61_COMPUTE_HZ) return 125000000u;
        return 1;
    }
""" + landmark)
    landmark = "if (a == MK61_AUDIO_CLOSE) { ended = true; return 1; }"
    mock = once(mock, landmark, "if (a == MK61_AUDIO_PREPARE) return 1;\n        " + landmark)
    mock = once(mock, 'checked_frames == 67 && strstr(debug_output, "SCK END 0 0")', 'checked_frames == 67')
    shutil.copyfile(p.GAME / "display_storm.cpp", out / "display_storm.cpp")
    return p.compile_host(out, [p.GAME / name for name in p.SOURCES], out / "main.c", mock, defines=())


def replay(app, data, *, busy=False, late=False, mismatch=False):
    env = dict(os.environ)
    for key, enabled in (("AW_EXIT_BUSY", busy), ("AW_EXIT_LATE", late), ("AW_EXIT_MISMATCH", mismatch)):
        if enabled:
            env[key] = "1"
        else:
            env.pop(key, None)
    log = subprocess.check_output([app, data, "profile-pages"], text=True, env=env)
    check_images(log)
    frames = [tuple(map(int, line.split()[1:])) for line in log.splitlines() if line.startswith("EXIT ")]
    if [row[:2] for row in frames] != [(n, 2) for n in range(2448, 2454)]:
        raise ValueError(f"exit schedule disagrees with the original 50 Hz game clock: {frames}")
    for frame, slices, wire, visible, flips, pending in frames:
        print(f"{frame} DOS={20*slices}ms pixels={wire}B visible={visible}B page_shows={flips} pending={pending}")
    return frames


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("--cache", type=Path, help="override AWSTORM.BIN for the cached run")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        out = Path(tmp)
        sys.path.insert(0, str(EDGE.parents[1] / "storm_exit"))
        from pipeline import prepare
        control = build(out / "control")
        candidate = build(out / "candidate", prepare)
        data = args.data.resolve()
        fixture = out / "game"
        fixture.mkdir()
        for f in data.iterdir():
            if f.is_file() and f.name.casefold() != "awstorm.bin":
                (fixture / f.name).symlink_to(f)
        print("Candidate fallback without cache")
        fallback = replay(candidate, fixture)
        path = args.cache or data / "AWSTORM.BIN"
        (fixture / "AWSTORM.BIN").symlink_to(path.resolve(strict=True))
        print("Stock APP with cache")
        baseline = replay(control, fixture)
        if fallback != baseline:
            raise ValueError(f"fallback changed the exit sequence: {fallback}")
        print("Candidate with stale black frame signature")
        if replay(candidate, fixture, mismatch=True) != baseline:
            raise ValueError("the candidate accepted a mismatched black frame")
        print("Candidate with an expired black frame deadline")
        if replay(candidate, fixture, late=True) != baseline:
            raise ValueError("the candidate deferred an overdue frame")
        for busy in (False, True):
            print(f"Candidate with cache, busy once = {busy}")
            optimized = replay(candidate, fixture, busy=busy)
            if not optimized[2][-1] or optimized[3][-1]:
                raise ValueError("the VM did not run ahead of the black frame latch")
