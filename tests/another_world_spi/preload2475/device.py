"""Verify the three visible rectangles on both layouts and run one granted series."""
import argparse
import importlib.util
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("aw86_device", HERE.parent / "preload2486/device.py")
timing = importlib.util.module_from_spec(loader)
loader.loader.exec_module(timing)
prior, device, sha = timing.prior, timing.device, timing.sha
phases = timing.phases
root = Path(".build/aw2475/batch")
targets = (2475, 2476, 2477)


def check_page_path(src):
    # The Wide fixture runs its own transfer/worker code. Match the panel
    # operations here to the methods exercised by the recovery fixture.
    def region(text, first, last):
        begin = text.index(first)
        return text[begin:text.index(last, begin)]

    def page_methods(path):
        cpp = (path / "hardware.cpp").read_text()
        header = (path / "hardware.hpp").read_text()
        chunks = [region(cpp, "Panel::" + fn + "(", "\n}") for fn in
                  ("prepare_color_pages", "set_color_page_origin", "color_pages_settled",
                   "color", "end_color_pages", "queue_color")]
        chunks.append(region(header, "u8 pages_write_", "u32 pages_scan_changed_at_"))
        chunks.append(region(header, "unsigned color_page_offset", "\n"))
        chunks.append(region(cpp, "bool Panel::transfer_color_rect", "    if(!scroll_.offset)"))
        return chunks

    assert page_methods(src) == page_methods(Path("ports/picocalc"))


def resident(single, balanced=False):
    directory = Path(".build/wide-handoff-20261213" if single else ".build/aw2485")
    if balanced:
        directory = Path(".build/wide-third-20261213" if single else ".build/aw2474/third")
    fw, binary = prior.resident(directory, not single)
    if balanced and single:
        assert fw == ["DC5CF070", "82855061"]
        assert binary == "3a50dba00fd39985662c31aece9beca7d7de311194b27de8b69cca5905038e7c"
    elif balanced:
        assert fw == ["91334750", "5EBF5830"]
        assert binary == "16d0c3999143e242a9441ac9f3dc9b9cbb4d0bda477fe63c6c801abe492d97dc"
    elif not single:
        assert fw == ["415FC519", "32FEFDF0"]
        return fw, binary, {}
    else:
        assert fw == ["B27F28E9", "E21369F8"]
        assert binary == "1716c1f0e605e94dbaec34ff52ef32974bf9b7452edcde76034c9c23d1603077"
    image = directory / "image/manifest.json"
    meta = json.loads(image.read_text())
    assert meta["psram_bus"] == "qpi-with-spi-fallback" and meta["lcd_spi_requested_hz"] == 24000000
    src = directory / "source/ports/picocalc"
    for name in ("native_app.cpp", "psram.cpp", "io_worker.cpp"):
        assert sha(src / name) == sha(Path(".build/aw2485/source/ports/picocalc") / name)
    panel = (src / "hardware.cpp").read_text()
    assert ("|| !pages_display_on_ || page_rebased_ ||" in panel) == single
    assert "page_rebased_=true;" in panel
    if not single:
        check_page_path(src)
        assert sha(src / "main.cpp") == sha(Path(".build/wide-third-20261213/source/ports/picocalc/main.cpp"))
    assert "constexpr unsigned CS = PICO_DEFAULT_SPI_CSN_PIN;" in panel
    board = src / "boards/mk61_picocalc_pico_h.h"
    assert "#define PICO_DEFAULT_SPI_CSN_PIN 13" in board.read_text()
    assert "PIO bus=pio1;" in (src / "psram.cpp").read_text()
    refs = [image, board] + [src / f for f in ("hardware.cpp", "hardware.hpp", "main.cpp", "native_app.cpp",
                                                "psram.cpp", "io_worker.cpp")]
    refs += [directory / "source/code" / f for f in ("loadable_app_api.h", "loadable_app_services.h")]
    return fw, binary, {str(p.relative_to(directory)): sha(p) for p in refs}


def records(log, tag):
    return [tuple(map(int, line.split()[1:])) for line in log.splitlines() if line.startswith(tag + " ")]


def details(log, host=False):
    rects, work = records(log, "RECT"), records(log, "WORK")
    assert tuple(r[0] for r in rects) == tuple(w[0] for w in work) == targets
    edges = {n: (wait, after, cs) for n, lead, wait, after, cs in records(log, "PACE")}
    summary = {}
    for rect, costs in zip(rects, work):
        n, count, a, b, c, t1, t2, t3 = rect
        _, pack, writeback, service, sound, keys = costs
        wait, after, end = edges[n]
        assert count == 3 and 0 <= a <= b <= c <= after
        active = [((v-u) % 2**32) * 2 / 125 for u, v in ((t1, t2), (t2, t3), (t3, end))]
        if not host:
            assert min(active) > 0 and sum(active) <= after + 4
        summary[n] = dict(pack=pack, writeback=writeback, service=service, sound=sound, keys=keys,
                          wait=wait, after=after, submit=(a, b, c), active=active)
    return summary


def measure(log, variant, spec, host=False):
    timing.root = root
    single = spec["single"]
    expected = timing.calibrated_leads.copy()
    if spec.get("paced") and variant == "B":
        expected[1:6] = [6, 6, 6, 7, 6]
    if spec.get("balanced"):
        expected[1:6] = [6, 7 if variant == "B" else 6, 6, 7, 6]
    row = timing.measure(log, variant, spec, host, path=(1, 0) if single else (3, 1),
                         expected_leads=expected)
    if single:
        assert (2485, 2, 1, 0, 128000) in phases.signature(log)
    detail = details(log, host)
    for n, size in zip(targets, (6388, 9336, 5656)):
        assert (n, 2, 2, size, 10240) in phases.signature(log)
        if variant == "A" and not spec.get("balanced"):
            assert detail[n]["pack"] == 0
        elif host:
            assert detail[n]["writeback"] > 0
        elif spec.get("balanced"):
            assert detail[n]["pack"] > 0 and detail[n]["writeback"] > 0
    return row


def main():
    global root
    if not __debug__:
        raise RuntimeError("run with assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("verify", "run"))
    group = cli.add_mutually_exclusive_group()
    group.add_argument("--single", action="store_true")
    group.add_argument("--paced", action="store_true")
    group.add_argument("--balanced", action="store_true")
    group.add_argument("--balanced-single", action="store_true")
    cli.add_argument("--sha")
    args = cli.parse_args()
    balanced = args.balanced or args.balanced_single
    if balanced:
        args.single = args.balanced_single
        root = root.with_name("balanced-single" if args.single else "balanced")
    elif args.paced:
        args.single = True
        root = root.with_name("paced")
    elif args.single:
        root = root.with_name("single")
    fw, binary, sources = resident(args.single, balanced)
    files = {**phases.files, device.PROBE: root / "arm" / device.PROBE}
    scripts = [HERE / "build.py", HERE / "batch.h", HERE / "device.py", HERE.parent / "preload2486/build.py"]
    scripts += [Path(m.__file__) for m in (timing, prior, phases, device, device.board, device.hil)]
    scripts.append(prior.PHASES / "timeline.py")
    spec = dict(uid=device.hil.UID, seconds=720, series=device.ORDER, clocks=[125000000, 24000000],
                firmware=fw, bin_sha256=binary, sources=sources, frames=timing.frames, calibrated=True,
                single=args.single,
                experiment="Both arms use calibrated advance. B packs three rectangles and saves "
                           "dirty bands before the timer at 2475–2477. SM0 CS edges and SM1 active ticks.",
                config_name=device.CFG, config={v: device.digest(v.encode()) for v in "AB"},
                files={n: dict(sha256=sha(p), bytes=p.stat().st_size) for n, p in files.items()},
                apps={n: device.app_identity(files[n]) for n in (device.PROBE, device.RETAIL)},
                scripts={str(p.relative_to(Path.cwd())): sha(p) for p in scripts},
                traces={p.name: sha(p) for p in sorted(root.glob("host-*.txt"))})
    if args.paced:
        spec.update(paced=True, experiment="A original calibrated schedule. B prepack and early snapshot "
                    "for three-window updates 2473–2477 with leads 6/6/6/7/6. Single REBASE at 2483.")
    if balanced:
        spec.update(balanced=True, experiment="Both arms prepack and save snapshots early. Only 2474 "
                    "changes lead from 6 to 7 ms. " + ("One move." if args.single else "Three moves."))
    assert 41353 <= spec["apps"][device.PROBE]["memory"] <= 41356
    for mode in "AB":
        for side in (0, 1):
            row = measure((root / f"host-{mode}-{side}.txt").read_text(), mode, spec, host=True)
            assert row["layout"] == side and not row["pcm_underruns"]
    blob = (json.dumps(spec, indent=2) + "\n").encode()
    manifest = root / f"manifest-{fw[0]}.json"
    if args.action == "verify":
        manifest.write_bytes(blob)
        print("PASS", fw, device.digest(blob), spec["files"])
    else:
        assert args.sha == device.digest(blob) and manifest.read_bytes() == blob
        prior.ready(fw)
        device.measure = measure
        device.run(files, spec, root / ("board-" + fw[0]), *fw)


if __name__ == "__main__":
    main()
