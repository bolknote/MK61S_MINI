"""Build one clock-identical A/B probe for the 2452 → 2453 transition."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory

import build_compact as compact
import test_windows53 as windows

queue, probe, gram, once = windows.queue, windows.probe, windows.gram, windows.once


def sources(out):
    units = queue.instrument(out, for_device=True)
    src = (out / "main.c").read_text()
    src = once(src, '#include "queue52.h"', '#include "queue52.h"\n#include "windows53.h"')
    src = once(src, "aw_storm_frame_hash(pixels,palette)==0xb1ba4957u",
               "(windows_previous_hash=aw_storm_frame_hash(pixels,palette))==0xb1ba4957u")
    start = src.index('    if (file_size("AWLEAD.BIN")')
    end = src.index('    tune_gram=', start)
    src = src[:start] + '''    uint8_t variant = 0;
    if (file_size("AWWIN.CFG") != 1 || !file_read("AWWIN.CFG", 0, &variant, 1) ||
        (variant != 'A' && variant != 'B')) { error="bad AWWIN.CFG"; goto done; }
    window_candidate = variant == 'B';
    tune_leads[0] = 4;
    tune_leads[1] = 20;
''' + src[end:]
    marker = "    if (intro_frame==2452 && q52_eligible) {"
    src = once(src, marker, "    if (windows_tracking) ++windows_rects;\n" + marker)
    marker = "        const bool shown = defer_black"
    src = once(src, marker, "        windows_tracking = intro_frame == 2453;\n" + marker)
    marker = "        if (shown) {"
    src = once(src, marker, '''        windows_tracking = false;
        if (intro_frame == 2453) windows_target = NULL;
''' + marker + '''
            if (intro_frame == 2452) {
                q52_released = q52_pending;
                bind_windows(palette, identities);
            }''')
    marker = "                print_exit();"
    src = once(src, marker, '''                log_exit("WINDOW AB %u %u %u %u %u\\n",
                    (unsigned)window_candidate, windows_used, windows_reads, windows_bytes, windows_rects);
''' + marker)
    # This segment uses two LCD pages. The previous physical series had no
    # optional gameplay background cache. Pin the same layout in A and B.
    src = once(src, "static bool scroll_ready, scroll_disabled, pages_available;",
               "static const bool scroll_ready = false;\nstatic bool pages_available;")
    src = once(src, "scroll_ready = scroll_disabled = pages_available = false;", "pages_available = false;")
    src = once(src, "external, screen, previous_frame, background_cache, background_tail;",
               "external, screen, previous_frame;")
    start = src.index("static void drop_background(")
    src = src[:start] + src[src.index("static bool file_read(", start):]
    start = src.index("    if (compact_ready) {\n        if (acquire_direct(&background_cache")
    src = src[:start] + src[src.index("    if (compact_ready && 6 * AW_VIDEO_PAGE_BYTES", start):]
    src = once(src, "    drop_background();\n", "")
    src = once(src, "background_cache.size+background_tail.size", "0u")
    (out / "main.c").write_text(src)
    shutil.copyfile(queue.HERE / "windows53.h", out / "windows53.h")
    units = windows.patch_renderer(out, units)
    return units, compact.compact_units(out, units)


def check_host(app, sd, out, label, variant, swapped=False):
    (sd / "AWWIN.CFG").write_bytes(variant.encode())
    env = {k: v for k, v in os.environ.items() if not k.startswith(("GRAM_", "W53_", "Q52_"))}
    if swapped:
        env["GRAM_SWAP"] = "1"
    log = subprocess.check_output([app, sd, "profile-pages"], text=True, env=env)
    (out / f"host-{label}.txt").write_text(log)
    gram.check_run(log, 1, False)
    expected = "0 0 25 8526 4" if variant == "A" else "1 1 0 0 4"
    if (f"WINDOW AB {expected}" not in log.splitlines() or
            "TUNE BOOT 1 1 1 125000000 24000000 1" not in log.splitlines() or
            "TUNE SET 4 20 1" not in log.splitlines()):
        raise ValueError(f"{label} did not exercise the intended path")
    queued, _, sent, _ = map(int, re.search(r"^QUEUE52 (\d+) (\d+) (\d+) (\d+)$", log, re.M).groups())
    if queued != (variant == "B") or sent != queued:
        raise ValueError("unexpected deferred transfer")
    frames = re.findall(r"^MATCH \d+ [0-9A-F]{8}$", log, re.M)
    if len(frames) != 104:
        raise ValueError("incomplete replay")
    return frames


def build(out, data, cache, toolchain):
    compact.check_first()
    compact.check_last()
    out.mkdir(parents=True, exist_ok=True)
    gram.make_cache(out, data)
    shutil.copyfile(gram.HERE / "gram.h", out / "gram.h")
    full, slim = sources(out)
    with TemporaryDirectory(dir=out) as folder:
        sd = Path(folder)
        for file in data.iterdir():
            if file.is_file() and file.name.upper() not in ("AWWIN.CFG", "AWX2451.BIN", "AWG2451.BIN"):
                (sd / file.name).symlink_to(file)
        (sd / "AWX2451.BIN").symlink_to(cache)
        (sd / "AWG2451.BIN").symlink_to(out / "AWG2451.BIN")
        mock = once(gram.host_mock(), 'reject_background = argc == 3 && !strcmp(argv[2], "no-background");',
                    "reject_background = true;")
        reference = probe.p.compile_host(out, full, out / "main.c", mock, defines=())
        expected = check_host(reference, sd, out, "reference", "A")
        app = probe.p.compile_host(out, slim, out / "main.c", mock, defines=())
        for swapped in (False, True):
            for variant in "AB":
                label = f"{variant}-{int(swapped)}"
                if check_host(app, sd, out, label, variant, swapped) != expected:
                    raise ValueError(f"{label} differs from the text-enabled VM")
                print(f"{label}: 104 frame signatures and 67 controller images match; correct queue, windows and clocks.", flush=True)
    probe.package(out, slim, "AWWIN", toolchain)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output-dir", type=Path, required=True)
    cli.add_argument("--data", type=Path, required=True)
    cli.add_argument("--cache", type=Path, required=True)
    cli.add_argument("--toolchain", type=Path)
    args = cli.parse_args()
    build(args.output_dir.resolve(), args.data.resolve(), args.cache.resolve(strict=True), args.toolchain)
