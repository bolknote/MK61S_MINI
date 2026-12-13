#!/usr/bin/env python3
"""Build the Wide A/B/B/A SD folder locally, including the production M3 module."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

from fixtures import BANK_AGE_LIMITS, FRAMES, ORDER, snapshot
from report import RECORD

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT))
from tools.apps.spectrum.build_spectrum_app import SOURCES, build_release_sound
from tools.firmware.picocalc.build_picocalc import compiler_bin


def idle_source(folder):
    """Keep the unqualified predecode experiment out of the SD release."""
    source = folder / "wide_idle.c"
    shutil.copyfile(ROOT / SOURCES[0], source)
    subprocess.run(["patch", "-p1", "-F", "0", "-i", str(HERE / "idle_decode.patch")],
                   cwd=folder, check=True)
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / ".build/spectrum-wide-probe")
    parser.add_argument("--toolchain", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--compare-bank-age", action="store_true", help="same REPEAT input, bank ages 1/2/2/1")
    mode.add_argument("--latency-only", action="store_true", help="build LATENCY.APP for prepare_frame.py")
    mode.add_argument("--compare-idle", action="store_true", help="build WBG4 and the uninstrumented DMA tail candidate")
    args = parser.parse_args()
    build = args.output.resolve()
    sd = build / "WDWN1201"
    build.mkdir(parents=True, exist_ok=True)
    arm = build / "arm"
    command = [sys.executable, str(ROOT / "tools/apps/portable/build_portable_app.py"),
               "--target", "picocalc-pico-h", "--shared-runtime", "--optimize-size",
               "--arm-toolchain-bin", str(compiler_bin(args.toolchain)), "--name", "ZXVIDEO",
               "--define", "SPECTRUM_APP_PROFILE=3", "--define", "Z80_NO_WAIT_STATES",
               "--output-dir", str(arm)]
    def compile_app(main, options):
        args = [*options, "--source", str(main)]
        for path in SOURCES[1:]:
            args.extend(["--source", str(ROOT / path)])
        subprocess.run(args, cwd=ROOT, check=True)

    if args.compare_bank_age:
        command.extend(["--define", "SPECTRUM_WIDE_COMPARE_BANK_AGE"])
    if args.compare_idle:
        source = idle_source(build)
        command.extend(["--include", str(build), "--include", str((ROOT / SOURCES[0]).parent)])
        compile_app(source, command)
        candidate = build / "CANDIDATE.APP"
        shutil.copyfile(arm / "ZXVIDEO.APP", candidate)
        print(candidate, hashlib.sha256(candidate.read_bytes()).hexdigest())
        command.extend(["--define", "SPECTRUM_WIDE_COMPARE_IDLE"])
    elif args.latency_only:
        command.extend(["--define", "SPECTRUM_WIDE_COMPARE_PAIR"])
    compile_app(HERE / "app.c", command)
    if args.latency_only or args.compare_idle:
        target = build / "LATENCY.APP"
        shutil.copyfile(arm / "ZXVIDEO.APP", target)
        print(target, hashlib.sha256(target.read_bytes()).hexdigest())
        return
    sd.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(arm / "ZXVIDEO.APP", sd / "ZXVIDEO.APP")
    module = build_release_sound(build / "m3", args.toolchain)
    shutil.copyfile(module["package"], sd / "AY.S3M")
    for name in ("48.rom", "128-0.rom", "128-1.rom"):
        shutil.copyfile(ROOT / "third_party/spectrum-rom" / name, sd / name)
    (sd / "REPEAT.SZX").write_bytes(snapshot(False))
    (sd / "ALTERN.SZX").write_bytes(snapshot(True))
    (sd / "TRACE.BIN").write_bytes(bytes(RECORD.size * len(ORDER)))
    names = ("ZXVIDEO.APP", "AY.S3M", "48.rom", "128-0.rom", "128-1.rom", "REPEAT.SZX", "ALTERN.SZX", "TRACE.BIN")
    manifest = dict(order=("REPEAT",)*4 if args.compare_bank_age else ORDER,
                    bank_age_limits=BANK_AGE_LIMITS if args.compare_bank_age else (1,)*4,
                    guest_frames=FRAMES, rp2040_mhz=125, m3_mhz=72, spi_mhz=24,
                    resident_build="445C5E9F", resident_crc="4585BB8B", wide_feed=7,
                    app_memory_bytes=json.loads((arm / "ZXVIDEO.json").read_text())["memory_bytes"],
                    sha256={name: hashlib.sha256((sd / name).read_bytes()).hexdigest() for name in names})
    (build / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"{sd} ({manifest['app_memory_bytes']} bytes APP memory)")


if __name__ == "__main__":
    main()
