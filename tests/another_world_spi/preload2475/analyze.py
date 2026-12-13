"""Recheck the AW2475 archive and separate CPU costs from per-window CS activity."""
import argparse
import importlib.util
import json
from pathlib import Path
from statistics import mean, median

import device as test

loader = importlib.util.spec_from_file_location("aw86_analysis", test.HERE.parent / "preload2486/analyze.py")
series = importlib.util.module_from_spec(loader)
loader.loader.exec_module(series)


def profile(root, archived, build):
    if archived:
        logs = (root / "controller.log").read_text().split("Run ")[1:]
    else:
        logs = [(root / f"board-{build}/{i}-{mode}.txt").read_text()
                for i, mode in enumerate(test.device.ORDER, 1)]
    for mode in "AB":
        selected = [test.details(log) for log, arm in zip(logs, test.device.ORDER) if mode == arm]
        print(mode, "median us: frame pack writeback service sound keys wait after, submit starts, CS low")
        for n in test.targets:
            data = [d[n] for d in selected]
            scalar = [median(r[name] for r in data) for name in
                      ("pack", "writeback", "service", "sound", "keys", "wait", "after")]
            arrays = [[round(median(r[name][k] for r in data)) for k in range(3)]
                      for name in ("submit", "active")]
            print(n, *scalar, *arrays)


def compare(rows, balanced=False):
    ranges = [(2475, 2477), (2473, 2482)]
    if balanced:
        ranges += [(2474, 2475), (2482, 2486), (2473, 2494)]
    for mode in "AB":
        for first, last in ranges:
            intervals = [r[f"to_{n}_us"] for r in rows if r["variant"] == mode for n in range(first, last+1)]
            hits = sum(map(series.on_time, intervals))
            error = mean(abs(t - 40000) for t in intervals)
            print(f"{mode} {first-1} -> {last}: {hits}/{len(intervals)}, "
                  f"{min(intervals)}..{max(intervals)} us, MAE {error:.1f} us, {1e6/mean(intervals):.3f} FPS")


def page_budget(rows, measurements):
    """Pool only the common page path. CS low includes pauses with the panel selected."""
    print(f"Layout {rows[0]['layout']}, min/median/max in us: frame interval, CS low, CS high, timer wait")

    def bounds(values):
        return "/".join(f"{v:.1f}" for v in (min(values), median(values), max(values)))

    for frame in range(2482, 2488):
        samples = []
        for row in rows:
            path = measurements[row["run"] - 1]
            interval = row[f"to_{frame}_us"]
            # SM1 counts one tick per two CPU cycles on the 125 MHz board.
            low = (path[frame][3] - path[frame - 1][3]) % 2**32 * 2 / 125
            samples.append((interval, low, interval - low, path[frame][1]))
        print(frame, *(bounds(values) for values in zip(*samples)))


def main():
    if not __debug__:
        raise RuntimeError("run with assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--archive", type=Path, help="directory with controller.log, CSV and receipts")
    cli.add_argument("--full", action="store_true", help="include all neighboring frame timings")
    group = cli.add_mutually_exclusive_group()
    group.add_argument("--single", action="store_true", help="use local single-move measurements")
    group.add_argument("--paced", action="store_true", help="use the retimed series")
    group.add_argument("--balanced", action="store_true", help="isolate 2474 with three page moves")
    group.add_argument("--balanced-single", action="store_true", help="isolate 2474 with one page move")
    args = cli.parse_args()
    if args.archive:
        test.root = args.archive
        spec = json.loads((test.root / "manifest.json").read_text())
        build = spec["firmware"][0]
        args.balanced = spec.get("balanced", False)
    elif args.balanced or args.balanced_single:
        test.root = test.root.with_name("balanced-single" if args.balanced_single else "balanced")
        build = "DC5CF070" if args.balanced_single else "91334750"
    elif args.single or args.paced:
        test.root = test.root.with_name("paced" if args.paced else "single")
        build = "B27F28E9"
    else:
        build = "415FC519"
    rows, measurements = series.verify(test.root, bool(args.archive), build)
    balanced = args.balanced or args.balanced_single
    series.summarize(rows, measurements, 2474 if balanced else 2475, 2477)
    compare(rows, balanced)
    profile(test.root, bool(args.archive), build)
    if args.full:
        series.summarize(rows, measurements, 2473, 2494)
        if balanced:
            for side in sorted({r["layout"] for r in rows}):
                page_budget([r for r in rows if r["layout"] == side], measurements)


if __name__ == "__main__":
    main()
