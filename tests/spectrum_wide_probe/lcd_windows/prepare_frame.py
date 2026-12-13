#!/usr/bin/env python3
"""Pair a new ZXVIDEO.APP with the exact control and resident from an IRQ run."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

from board import HERE, ROOT, sha256
from handoff_metrics import FRAME_APPS, FRAME_ORDER


def prepare(base, digest, candidate, output, latency_app=None, *, idle=False):
    raw = (base / "manifest.json").read_bytes()
    if sha256(raw) != digest:
        raise ValueError("control manifest hash mismatch")
    m = json.loads(raw)
    if idle and (not latency_app or m.get("latency") is not True):
        raise ValueError("idle decode needs the paired APP comparison and a WBG4 probe")
    if latency_app:
        if m["experiment"] != "frame-prefetch" or tuple(m["short_feeds"]) != FRAME_ORDER:
            raise ValueError("expected the verified frame prefetch comparison")
    elif m["experiment"] != "irq-refill" or m["short_feeds"] != [8, 11, 11, 8]:
        raise ValueError("expected the control IRQ package")
    for name, expected in m["sha256"].items():
        if (Path(name).parent not in (Path("."), Path("WDWN1201")) or
                sha256((base / name).read_bytes()) != expected):
            raise ValueError("invalid control file " + name)

    package, image = output / "package", output / "image"
    (package / "WDWN1201").mkdir(parents=True, exist_ok=False)
    image.mkdir(exist_ok=False)
    for name in ("manifest.json", "mk61s-picocalc-pico-h.bin", "mk61s-picocalc-pico-h.uf2"):
        shutil.copyfile(base.parent / "image" / name, image / name)
    for name in m["sha256"]:
        src = HERE if name in ("board.py", "handoff_metrics.py") else base
        shutil.copyfile(src / name, package / name)
    if latency_app:
        from latency import TRACE_BYTES, IDLE_RECORD, ORDER
        # Promote the previous winner, keeping the resident and Z80 input identical.
        shutil.copyfile(base / "CANDIDATE.APP", package / "WDWN1201/ZXVIDEO.APP")
        shutil.copyfile(latency_app, package / "LATENCY.APP")
        shutil.copyfile(HERE / "latency.py", package / "latency.py")
        (package / "TRACE.BIN").write_bytes(bytes(IDLE_RECORD.size*len(ORDER) if idle else TRACE_BYTES))
        m.update(latency="idle" if idle else True)
    else:
        del m["diagnostic_feeds"]
    shutil.copyfile(candidate, package / "CANDIDATE.APP")
    m.update(experiment="frame-prefetch", control_manifest=digest, short_apps=FRAME_APPS,
             short_feeds=FRAME_ORDER, long_app="candidate", long_feed=11)
    m["sha256"] = {p.relative_to(package).as_posix(): sha256(p.read_bytes())
                   for p in sorted(package.rglob("*")) if p.is_file()}
    raw = (json.dumps(m, indent=2) + "\n").encode()
    (package / "manifest.json").write_bytes(raw)
    subprocess.run([sys.executable, package / "board.py", "--sha256", sha256(raw)], cwd=ROOT, check=True)
    return sha256(raw)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True, help="package directory of the previous control experiment")
    parser.add_argument("--sha256", required=True, help="agreed control manifest SHA-256")
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--latency-app", type=Path, help="run the paired latency measurements before stock APPs")
    parser.add_argument("--compare-idle", action="store_true", help="measure hidden bank preparation with WBG4")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    print("Manifest SHA-256", prepare(args.base.resolve(), args.sha256, args.candidate, args.output.resolve(),
                                     args.latency_app, idle=args.compare_idle))
