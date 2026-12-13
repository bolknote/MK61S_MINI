"""Qualify both GRAM layouts, then run one approved 125/24 MHz ABBAAB series."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import sys
import time

HERE = Path(__file__).resolve().parent
PHASES = HERE.parent / "preload2483/phases"
sys.path.insert(0, str(PHASES))
loader = importlib.util.spec_from_file_location("phases", PHASES / "device.py")
phases = importlib.util.module_from_spec(loader)
loader.loader.exec_module(phases)
device, sha = phases.device, phases.sha
hil = device.hil


def package(isolated, advance=False, sequence=False):
    variant = "sequence" if sequence else "advance" if advance else "isolated" if isolated else "probe"
    return Path(".build/aw2485", variant)


def resident(directory, repeat):
    meta = json.loads((directory / "image/manifest.json").read_text())
    fw = [meta["build_id"].upper(), meta["firmware_integrity"]["crc32"].upper()]
    assert sha(directory / "image/mk61s-picocalc-pico-h.bin") == meta["bin_sha256"]
    for name in ("loadable_app_api.h", "loadable_app_services.h"):
        assert sha(directory / "source/code" / name) == sha(Path("code") / name)
    for name in ("native_app.cpp", "hardware.cpp"):
        source = (directory / "source/ports/picocalc" / name).read_text()
        assert "MK61_COLOR_PAGE_SPARE" in source and "MK61_COLOR_PAGE_REBASE" in source
    assert ("pages_base_=" in source) == repeat
    return fw, meta["bin_sha256"]


def ready(firmware):
    hil.PORT = device.uid_port()
    hil.wait_usb_identity(5)
    port = hil.Serial(time.monotonic() + 20)
    try:
        counts = []
        for _ in range(2):
            s = port.status()
            hil.readiness(s, *firmware)
            assert phases.qualified_memory(s), "PSRAM QPI required with no fallback or errors"
            for field in ("PROBE_FAILURES=0", "PANEL_INIT=1", "SYS_HZ=125000000", "DIRTY=0", "SETTINGS=LOADED"):
                assert re.search(r"(?<![A-Z_])" + field + r"\b", s), field
            counts.append(re.findall(r"\bI2C_(?:ABORTS|TIMEOUTS)=\d+", s))
            time.sleep(.3)
        assert len(counts[0]) == 2 and counts[0] == counts[1]
        print("Ready", hil.UID, hil.PORT, *firmware, "125 MHz QPI OK", *counts[0], flush=True)
    finally:
        port.close()


def reference(root, variant, layout, repeat):
    suffix = "-legacy" if variant == "B" and not repeat else ""
    return (root / f"host-{variant}-{layout}{suffix}.txt").read_text()


def add_bus(log, row, host, advance):
    # Times are measured from the previous SHOW. For B/2484 the first
    # accepted request belongs to the preload, before the VM produces 2484.
    points = [tuple(map(int, line.split()[1:])) for line in log.splitlines() if line.startswith("BUS ")]
    assert [r[0] for r in points] == [2483, 2484, 2485]
    for frame, released, ready_at, first, before, total in points:
        interval = row[f"to_{frame}_us"]
        early = (frame == 2484 and row["moves"] >= 2) or (advance and row["variant"] == "B")
        assert 0 <= released <= ready_at <= interval
        assert first <= interval and (first < ready_at) == early
        assert before <= total
        low, low_ready = (round(ticks * 2 / 125, 3) for ticks in (total, before))
        assert low <= interval + 2 and low_ready <= ready_at + 2
        if not host:
            assert low > 0
        row[f"release_{frame}_us"] = released
        row[f"ready_{frame}_us"] = ready_at
        row[f"first_{frame}_us"] = first
        row[f"cs_before_ready_{frame}_us"] = low_ready
        row[f"cs_{frame}_us"] = low


def measure(log, variant, spec, host=False):
    if not host:
        device.check_ack(log, spec["apps"][device.PROBE])
    advance = spec.get("advance", False)
    sequence = spec.get("sequence", False)
    moves = 1 + int(spec["repeat"] and (variant == "B" or advance)) + int(sequence)
    assert "PRE FIRST 4FC268F0" in log.splitlines() and f"PRE PATH {moves} {int(sequence)}" in log.splitlines()
    assert re.search(rf"(?m)^PRE BOOT {int(variant == 'B')} 1 1 1 125000000 24000000 1 \d+$", log)
    end = re.search(r"(?m)^PRE END 3 25 128000 (\d+) (\d+) 0 14824B77$", log)
    assert end and "4294967295" not in end.groups()
    assert re.search(r"(?m)^SNAP 2482 ", log)
    sig = phases.signature(log)
    assert tuple(s[0] for s in sig) == device.SEEN
    isolated = spec.get("isolated", False)
    root = package(isolated, advance, sequence)
    layouts = [i for i in (0, 1) if sig == phases.signature(reference(root, variant, i, spec["repeat"]))]
    assert len(layouts) == 1, (sig, layouts)
    row = dict(variant=variant, layout=layouts[0], moves=moves, pcm_underruns=(int(end[2]) - int(end[1])) % 2**32)
    previous = None
    for n, _, _, stamp, _, hidden in phases.events(log):
        if previous and n == previous[0] + 1:
            delta = (stamp - previous[1]) % 2**32
            assert 0 < delta < 1_000_000
            row[f"to_{n}_us"] = delta
        if n in (2483, 2484, 2485):
            row[f"hidden_{n}"] = hidden
        previous = n, stamp
    diff = re.findall(r"(?m)^DIFF (\d+) (\d+) (\d+)$", log)
    assert [int(r[0]) for r in diff] == [2483, 2485]
    for n, us, ticks in diff:
        active = int(ticks) * 2 / 125
        assert active <= int(us) + 2
        row[f"compare_{n}_us"] = int(us)
        row[f"lcd_during_compare_{n}_us"] = round(active, 3)
    if isolated:
        add_bus(log, row, host, advance)
    return row


def main():
    if not __debug__:
        raise RuntimeError("run with assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("verify", "run"))
    cli.add_argument("--firmware", required=True, type=Path)
    cli.add_argument("--repeat", action="store_true", help="require two PAGE_REBASE operations for B")
    group = cli.add_mutually_exclusive_group()
    group.add_argument("--isolate", action="store_true", help="both modes overlap DMA, only B stages 2485")
    group.add_argument("--advance", action="store_true", help="both modes stage 2485, B sends the next prefix")
    group.add_argument("--sequence", action="store_true", help="require the earlier retail exit and three moves")
    cli.add_argument("--sha")
    args = cli.parse_args()
    if (args.isolate or args.advance or args.sequence) and not args.repeat:
        cli.error("this experiment requires --repeat and a compatible resident")
    root = package(args.isolate, args.advance, args.sequence)
    files = {**phases.files, device.PROBE: root / "arm" / device.PROBE}
    fw, binary = resident(args.firmware, args.repeat)
    scripts = [HERE / name for name in ("build.py", "device.py", "mock.c.inc", "repeat.h")]
    if args.advance or args.sequence:
        scripts.append(HERE / "advance.h")
    scripts += [PHASES / name for name in ("device.py", "build.py", "timeline.py")]
    scripts += [Path(m.__file__) for m in (device, device.board, hil)]
    spec = dict(uid=hil.UID, seconds=720, series=device.ORDER, clocks=[125000000, 24000000],
                firmware=fw, bin_sha256=binary, repeat=args.repeat,
                experiment="A packed, B remove duplicate SELECT and stage 2485 if supported. SM0 CS edge, SM1 CS low.",
                config_name=device.CFG, config={v: device.digest(v.encode()) for v in "AB"},
                files={n: dict(sha256=sha(p), bytes=p.stat().st_size) for n, p in files.items()},
                apps={n: device.app_identity(files[n]) for n in (device.PROBE, device.RETAIL)},
                scripts={str(p.relative_to(Path.cwd())): sha(p) for p in scripts},
                traces={p.name: sha(p) for p in sorted(root.glob("host-*.txt"))})
    if args.isolate:
        spec.update(isolated=True, experiment="Both modes skip SELECT after REBASE. B alone stages 80 rows for 2485.")
    if args.advance:
        spec.update(isolated=True, advance=True,
                    experiment="Both move twice. B starts the 120 remaining rows at the previous SHOW and corrects before display.")
    if args.sequence:
        spec.update(isolated=True, advance=True, sequence=True,
                    experiment="Both move at 2451, 2483 and 2485. B starts the latter two transfers at the previous SHOW.")
    assert 41353 <= spec["apps"][device.PROBE]["memory"] <= 41356
    for mode in "AB":
        for layout in (0, 1):
            log = reference(root, mode, layout, args.repeat)
            assert measure(log, mode, spec, host=True)["layout"] == layout
    blob = (json.dumps(spec, indent=2) + "\n").encode()
    manifest = root / f"manifest-{fw[0]}.json"
    if args.action == "verify":
        manifest.write_bytes(blob)
        print("PASS", fw, device.digest(blob), spec["files"])
    else:
        assert args.sha == device.digest(blob) and manifest.read_bytes() == blob
        ready(fw)
        device.measure = measure
        device.run(files, spec, root / ("board-" + fw[0]), *fw)


if __name__ == "__main__":
    main()
