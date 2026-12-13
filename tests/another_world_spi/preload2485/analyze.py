"""Recheck one finished series from the APP log, readbacks and idle receipts."""
import argparse
import csv
import json
from pathlib import Path
from statistics import median

import device as test


def analyze(build, isolated=False, advance=False, sequence=False):
    root = test.package(isolated, advance, sequence)
    folder = root / ("board-" + build)
    manifest = root / f"manifest-{build}.json"
    spec = json.loads(manifest.read_text())
    assert spec.get("isolated", False) == (isolated or advance or sequence)
    assert spec.get("advance", False) == (advance or sequence)
    assert spec.get("sequence", False) == sequence
    assert spec["firmware"][0] == build and spec["series"] == test.device.ORDER
    assert spec["clocks"] == [125000000, 24000000]
    for name, digest in spec["traces"].items():
        assert test.sha(root / name) == digest
    before = json.loads((folder / "board.json").read_text())
    assert before["uid"] == spec["uid"]
    crc = spec["firmware"][1]
    expected = dict(BUILD=build, EXPECTED=crc, ACTUAL=crc, FIRMWARE_CRC="valid",
                    RUNTIME="NONE", SERVICE="CLOSED", UI="CALCULATOR", USB_DISK="0")
    assert before["initial"] == expected == json.loads((folder / "cleanup.json").read_text())
    uploads = json.loads((folder / "uploads.json").read_text())
    for name, meta in spec["files"].items():
        assert all(uploads[name][k] == v for k, v in meta.items())
    for mode, digest in spec["config"].items():
        assert uploads[spec["config_name"] + "-" + mode]["sha256"] == digest
    test.device.check_ack((folder / "retail-exit.txt").read_text(), spec["apps"][test.device.RETAIL])
    rows = []
    for i, mode in enumerate(spec["series"], 1):
        log = (folder / f"{i}-{mode}.txt").read_text()
        rows.append(dict(run=i, **test.measure(log, mode, spec)))
    with (folder / "runs.csv").open(newline="") as src:
        assert list(csv.DictReader(src)) == [{k: str(v) for k, v in r.items()} for r in rows]
    print(build, "PASS", test.sha(manifest), "PCM misses", sum(r["pcm_underruns"] for r in rows))
    for mode in "AB":
        selected = [r for r in rows if r["variant"] == mode]
        print(mode, "layouts", [r["layout"] for r in selected], "moves", [r["moves"] for r in selected])
        for frame in range(2482, 2487):
            times = [r[f"to_{frame}_us"] for r in selected]
            print(frame, times, "median", median(times), "on time", sum(38000 <= t <= 42000 for t in times))
        for frame in (2483, 2485):
            print("compare", frame, [r[f"compare_{frame}_us"] for r in selected],
                  "CS low", [r[f"lcd_during_compare_{frame}_us"] for r in selected])
        if isolated or advance or sequence:
            for n in range(2483, 2486):
                print("BUS", n, {key: median(r[f"{key}_{n}_us"] for r in selected)
                                 for key in ("release", "ready", "first", "cs_before_ready", "cs")})
        for start, finish in ((2483, 2485), (2482, 2485), (2482, 2486)):
            totals = [sum(r[f"to_{n}_us"] for n in range(start + 1, finish + 1)) for r in selected]
            print(start, "->", finish, totals, "median", median(totals))
    return rows


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("run with assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("build")
    group = cli.add_mutually_exclusive_group()
    group.add_argument("--isolate", action="store_true")
    group.add_argument("--advance", action="store_true")
    group.add_argument("--sequence", action="store_true")
    args = cli.parse_args()
    analyze(args.build, args.isolate, args.advance, args.sequence)
