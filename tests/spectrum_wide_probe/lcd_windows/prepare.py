#!/usr/bin/env python3
"""Build a clean A/B resident and stock SD payloads without accessing a device."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))
from fixtures import dense_snapshot
from board import HOST_FILES


def build(work, sdk, revision, toolchain, handoff=False, third_group=False, irq_refill=False):
    source = work / "source"
    source.mkdir(parents=True, exist_ok=False)
    paths = ("code", "ports/picocalc", "third_party", "tools", "dev", "sdk",
             "examples/portable-apps/SPECTRUM", "examples/portable-apps/MK61AI",
             "tests/check_picocalc_runtime.py")
    commit = subprocess.check_output(["git", "rev-parse", "--verify", revision + "^{commit}"],
                                     cwd=ROOT, text=True).strip()
    with subprocess.Popen(["git", "archive", commit, "--", *paths], cwd=ROOT, stdout=subprocess.PIPE) as archive:
        with tarfile.open(fileobj=archive.stdout, mode="r|") as files:
            files.extractall(source, filter="data")
        if archive.wait():
            raise RuntimeError("git archive failed")
    subprocess.run(["patch", "-p1", "-F", "0", "-i", str(HERE / "diagnostic.patch")], cwd=source, check=True)
    if handoff or third_group or irq_refill:
        subprocess.run(["patch", "-p1", "-F", "0", "-i", str(HERE / "handoff.patch")], cwd=source, check=True)
    if third_group or irq_refill:
        subprocess.run(["patch", "-p1", "-F", "0", "-i", str(HERE / "third_group.patch")], cwd=source, check=True)
    if irq_refill:
        subprocess.run(["patch", "-p1", "-F", "0", "-i", str(HERE / "irq_refill.patch")], cwd=source, check=True)
        shutil.copyfile(HERE / "wide_dma_trace.hpp", source / "ports/picocalc/wide_dma_trace.hpp")
    command = [sys.executable, source / "tools/firmware/picocalc/build_picocalc.py", "--sdk", sdk,
               "--build-path", work / "arm", "--output-dir", work / "image", "--lcd-spi-hz", "24000000",
               "--ai-psram-late-read"]
    if toolchain:
        command.extend(["--toolchain", toolchain])
    subprocess.run(command, cwd=source, check=True)

    sys.path.insert(0, str(source))
    from tools.apps.spectrum.build_spectrum_app import SOURCES, build_release_sound
    from tools.firmware.picocalc.build_picocalc import compiler_bin
    app = work / "app-arm"
    command = [sys.executable, source / "tools/apps/portable/build_portable_app.py", "--target", "picocalc-pico-h",
               "--shared-runtime", "--optimize-size", "--arm-toolchain-bin", compiler_bin(toolchain),
               "--name", "ZXVIDEO", "--define", "SPECTRUM_APP_PROFILE=3", "--define", "Z80_NO_WAIT_STATES",
               "--output-dir", app]
    for path in SOURCES:
        command.extend(["--source", source / path])
    subprocess.run(command, cwd=source, check=True)
    sound = build_release_sound(work / "m3-arm", toolchain)
    return bundle(work, commit, Path(sound["package"]), handoff, third_group, irq_refill)


def bundle(work, commit, sound, handoff=False, third_group=False, irq_refill=False):
    package = work / "package"
    sd = package / "WDWN1201"
    sd.mkdir(parents=True, exist_ok=False)
    shutil.copyfile(work / "app-arm/ZXVIDEO.APP", sd / "ZXVIDEO.APP")
    shutil.copyfile(sound, sd / "AY.S3M")
    for name in ("48.rom", "128-0.rom", "128-1.rom"):
        shutil.copyfile(work / "source/third_party/spectrum-rom" / name, sd / name)
    files = ("board.py", "diagnostic.patch")
    if handoff or third_group or irq_refill:
        files += ("handoff.patch", "handoff_metrics.py")
    if third_group or irq_refill:
        files += ("third_group.patch",)
    if irq_refill:
        files += ("irq_refill.patch", "wide_dma_trace.hpp", "irq_metrics.py")
    for name in files:
        shutil.copyfile(HERE / name, package / name)
    for name, frames in (("SHORT", 600), ("LONG", 30000)):
        (package / (name + ".SZX")).write_bytes(dense_snapshot(frames))
    fw = json.loads((work / "image/manifest.json").read_text())
    hashes = {p.relative_to(package).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
              for p in sorted(package.rglob("*")) if p.is_file()}
    manifest = dict(source_commit=commit, uid="E6657CD423721C35", folder="/Programs/WDWN1201",
                    build=fw["build_id"].upper(), crc=fw["firmware_integrity"]["crc32"].upper(),
                    bin_sha256=fw["bin_sha256"], uf2_sha256=fw["uf2_sha256"], sha256=hashes,
                    host_sha256={p: hashlib.sha256((ROOT / p).read_bytes()).hexdigest() for p in HOST_FILES},
                    clocks_hz=[125000000, 72000000, 24000000], spi_mode=3, short_feeds=[7, 8, 8, 7],
                    short_frames=600, long_feed=8, long_frames=30000)
    if irq_refill:
        from handoff_metrics import IRQ_ORDER
        manifest.update(experiment="irq-refill", diagnostic_feeds=[10, 10],
                        short_feeds=IRQ_ORDER, long_feed=IRQ_ORDER[1])
    elif handoff or third_group:
        from handoff_metrics import ORDER, THIRD_ORDER
        feeds = THIRD_ORDER if third_group else ORDER
        manifest.update(experiment="third-group" if third_group else "dma-handoff",
                        short_feeds=feeds, long_feed=feeds[1])
    data = (json.dumps(manifest, indent=2) + "\n").encode()
    (package / "manifest.json").write_bytes(data)
    return hashlib.sha256(data).hexdigest()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True, help="existing Pico SDK checkout")
    parser.add_argument("--output", type=Path, required=True, help="new local build directory")
    parser.add_argument("--ref", default="HEAD")
    parser.add_argument("--toolchain", type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--dma-handoff", action="store_true", help="compare early DMA start with contiguous windows")
    modes.add_argument("--third-group", action="store_true", help="publish a third block immediately after DMA start")
    modes.add_argument("--irq-refill", action="store_true", help="trace feed 10 and compare 8/11/11/8")
    args = parser.parse_args()
    output = args.output.resolve()
    digest = build(output, args.sdk.resolve(), args.ref, args.toolchain.resolve() if args.toolchain else None,
                   args.dma_handoff, args.third_group, args.irq_refill)
    subprocess.run([sys.executable, output / "package/board.py", "--sha256", digest], cwd=ROOT, check=True)
    print("Manifest SHA-256", digest)
