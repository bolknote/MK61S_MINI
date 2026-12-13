"""Verify the completed 125 MHz run and summarize edge-to-edge times in microseconds."""
import argparse
import csv
import json
from pathlib import Path
from statistics import median, mean

import device as test


def verify(root, archived=False, build="415FC519"):
    manifest = root / ("manifest.json" if archived else f"manifest-{build}.json")
    spec = json.loads(manifest.read_text())
    folder = root if archived else root / ("board-" + build)
    assert spec["firmware"][0] == build and spec["series"] == test.device.ORDER
    assert spec["clocks"] == [125000000, 24000000]
    for name, digest in spec["traces"].items():
        if archived and not name.startswith("host-A-"):
            continue
        assert test.sha(root / name) == digest
    before = json.loads((folder / "board.json").read_text())
    assert before["uid"] == spec["uid"]
    crc = spec["firmware"][1]
    expected = dict(BUILD=build, EXPECTED=crc, ACTUAL=crc, FIRMWARE_CRC="valid",
                    RUNTIME="NONE", UI="CALCULATOR", SERVICE="CLOSED", USB_DISK="0")
    assert before["initial"] == expected == json.loads((folder / "cleanup.json").read_text())
    uploads = json.loads((folder / "uploads.json").read_text())
    for name, meta in spec["files"].items():
        assert all(uploads[name][k] == v for k, v in meta.items())
    for mode, digest in spec["config"].items():
        assert uploads[spec["config_name"] + "-" + mode]["sha256"] == digest
    test.device.check_ack((folder / "retail-exit.txt").read_text(), spec["apps"][test.device.RETAIL])
    rows = []
    measurements = []
    if archived:
        sections = (folder / "controller.log").read_text().split("Run ")
        assert len(sections) == 7 and not sections[0]
    for i, mode in enumerate(spec["series"], 1):
        if archived:
            title, log = sections[i].split("\n", 1)
            assert title == f"{i} {mode}"
        else:
            log = (folder / f"{i}-{mode}.txt").read_text()
        rows.append(dict(run=i, **test.measure(log, mode, spec)))
        timing = {}
        for line in log.splitlines():
            if line.startswith("PACE "):
                n, lead, wait, after, counter = map(int, line.split()[1:])
                timing[n] = (lead, wait, after, counter)
        measurements.append(timing)
    with (folder / "runs.csv").open(newline="") as src:
        assert list(csv.DictReader(src)) == [{k: str(v) for k, v in r.items()} for r in rows]
    print(build, "PASS", test.sha(manifest), "PCM misses", sum(r["pcm_underruns"] for r in rows))
    return rows, measurements


def estimate(measurements, path):
    """Fit the first series only. Use each geometry once, not once per run."""
    with path.open(newline="") as src:
        rects = {int(r["frame"]): (int(r["rgb565_bytes"]), int(r["rectangles"])) for r in csv.DictReader(src)}
    for side in (0, 1):
        events = test.phases.events(test.reference("A", side))
        assert {n: v for n, _, _, _, v, _ in events if n >= 2472 and v} == {n: d[0] for n, d in rects.items()}
    for n, (size, count) in rects.items():
        assert test.leads[n - 2472] == min(6, (size + 1250) // 2500 + count - 1)
        assert test.calibrated_leads[n - 2472] == min(9, (size + 4000 * count) // 2160)
    x, y = zip(*rects.values())
    z = [median(m[n][2] for m in measurements) for n in rects]

    def product(a, b):
        u, v = mean(a), mean(b)
        return sum((i-u) * (j-v) for i, j in zip(a, b))

    xx, xy, yy = product(x, x), product(x, y), product(y, y)
    xz, yz = product(x, z), product(y, z)
    a = (xz * yy - yz * xy) / (xx * yy - xy * xy)
    b = (yz - a * xy) / yy
    c = mean(z) - a * mean(x) - b * mean(y)
    print(f"Post-wait fit (us) = {a:.4f} * bytes + {b:.1f} * rectangles {c:+.1f}")


def on_time(us):
    return 38000 <= us <= 42000


def summarize(rows, measurements, first, last):
    for mode in "AB":
        selected = [r for r in rows if r["variant"] == mode]
        print(mode, "layouts", [r["layout"] for r in selected])
        print("frame    edge1 edge2 edge3  median  hits  lead_ms wait_us after_us low_us")
        all_times = []
        for n in range(first, last + 1):
            times = [r[f"to_{n}_us"] for r in selected]
            all_times.extend(times)
            points = [measurements[r["run"] - 1] for r in selected]
            lead, wait, after = [median(p[n][j] for p in points) for j in range(3)]
            low = median((p[n][3] - p[n-1][3]) % 2**32 * 2 / 125 for p in points)
            print(n, "  ", *times, " ", median(times), "   ", sum(map(on_time, times)),
                  f" {lead:7} {wait:7} {after:8} {low:6.0f}")
        print(f"{sum(map(on_time, all_times))}/{len(all_times)} in 38–42 ms, "
              f"{len(all_times) * 1e6 / sum(all_times):.3f} FPS, "
              f"worst deviation {max(abs(t - 40000) for t in all_times)} us")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("run with assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--full", action="store_true", help="include all neighboring intervals")
    cli.add_argument("--calibrated", action="store_true")
    cli.add_argument("--archive", type=Path, help="recheck saved receipts without a local build or USB")
    args = cli.parse_args()
    if args.calibrated:
        test.root = test.root.with_name("calibrated")
    if args.archive:
        test.root = args.archive / test.root.name
    rows, measurements = verify(test.root, bool(args.archive))
    if args.archive and not args.calibrated:
        estimate(measurements, args.archive / "visible.csv")
    summarize(rows, measurements, *((2473, 2494) if args.full else (2482, 2486)))
