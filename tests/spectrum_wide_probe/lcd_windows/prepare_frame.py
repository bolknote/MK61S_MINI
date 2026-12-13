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


def prepare(base, digest, candidate, output):
    raw = (base / "manifest.json").read_bytes()
    if sha256(raw) != digest:
        raise ValueError("control manifest hash mismatch")
    m = json.loads(raw)
    if m["experiment"] != "irq-refill" or m["short_feeds"] != [8, 11, 11, 8]:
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
    shutil.copyfile(candidate, package / "CANDIDATE.APP")
    del m["diagnostic_feeds"]
    m.update(experiment="frame-prefetch", control_manifest=digest, short_apps=FRAME_APPS,
             short_feeds=FRAME_ORDER, long_app="candidate", long_feed=11)
    for name in ("board.py", "handoff_metrics.py", "CANDIDATE.APP"):
        m["sha256"][name] = sha256((package / name).read_bytes())
    raw = (json.dumps(m, indent=2) + "\n").encode()
    (package / "manifest.json").write_bytes(raw)
    subprocess.run([sys.executable, package / "board.py", "--sha256", sha256(raw)], cwd=ROOT, check=True)
    return sha256(raw)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True, help="existing IRQ package directory")
    parser.add_argument("--sha256", required=True, help="agreed control manifest SHA-256")
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    print("Manifest SHA-256", prepare(args.base.resolve(), args.sha256, args.candidate, args.output.resolve()))
