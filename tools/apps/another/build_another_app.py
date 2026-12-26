#!/usr/bin/env python3
"""Build the Another World interpreter without distributing game data."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from tools.firmware.picocalc.build_picocalc import compiler_bin
from tools.apps.another.prepare_storm import prepare
from dev.tools.explorer_icons import copy_icon

SOURCES = ["main.c", "assets.c", "prepared.c", "video.c", "display.c", "display_compact.c", "display_pages.c", "vm.c", "audio.c", "text.c",
           "display_storm.cpp"]


PLAN_SIGNATURE = b"AWP1"
PLAN_BYTES = 672


def text_resource(toolchain, directory):
    """Extract the exact tables used by the native tools, without running target code."""
    directory.mkdir(parents=True, exist_ok=True)
    suffix = ".exe" if os.name == "nt" else ""
    obj = directory / "text-tables.o"
    subprocess.run([toolchain / ("arm-none-eabi-gcc" + suffix), "-std=c11", "-Os", "-mcpu=cortex-m0plus",
                    "-mthumb", "-fdata-sections", "-DAW_EXPORT_PLAN",
                    "-include", ROOT / "examples/portable-apps/ANOTHER/display_plan.h",
                    "-c", ROOT / "examples/portable-apps/ANOTHER/text.c",
                    "-o", obj], check=True)
    data = bytearray()
    for symbol in ("aw_plan", "aw_font", "packed_strings"):
        path = directory / (symbol + ".bin")
        subprocess.run([toolchain / ("arm-none-eabi-objcopy" + suffix), "-O", "binary", "-j",
                        ".rodata." + symbol, obj, path], check=True)
        section = path.read_bytes()
        if not section or (symbol == "aw_font" and len(section) != 96 * 8):
            raise ValueError(f"invalid text section {symbol}")
        if symbol == "aw_plan" and (len(section) != PLAN_BYTES or not section.startswith(PLAN_SIGNATURE)):
            raise ValueError("invalid render plan")
        data.extend(section)
    return bytes(data)


def text_defines(data):
    # Earlier host fixtures contain only the original font and records.
    plan = PLAN_BYTES if data.startswith(PLAN_SIGNATURE) else 0
    if not plan + 96 * 8 + 4 <= len(data) <= 4096:
        raise ValueError("text tables must fit a single SD read")
    checksum = 2166136261
    for value in data:
        checksum = ((checksum ^ value) * 16777619) & 0xFFFFFFFF
    return (f"AW_TEXT_HASH=0x{checksum:08x}u", f"AW_TEXT_BYTES={len(data)}u", f"AW_PLAN_BYTES={plan}u")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--toolchain", type=Path)
    parser.add_argument("--build-dir", type=Path, default=ROOT / ".build/another-app")
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".build/game-library/sd/Games/Another World")
    args = parser.parse_args()
    src = ROOT / "examples/portable-apps/ANOTHER"
    toolchain = compiler_bin(args.toolchain)
    tables = text_resource(toolchain, args.build_dir)
    command = [sys.executable, str(ROOT / "tools/apps/portable/build_portable_app.py"),
               "--target", "picocalc-pico-h", "--shared-runtime", "--compact-thumb", "--name", "ANOTHER",
               "--arm-toolchain-bin", str(toolchain), "--output-dir", str(args.build_dir),
               "--source", str(ROOT / "code/zx0.cpp")]
    for definition in text_defines(tables):
        command += ["--define", definition]
    for name in SOURCES:
        command += ["--source", str(src / name)]
    command += ["--source", str(ROOT / "sdk/portable/rp2040_divide.S")]
    subprocess.run(command, check=True)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    (args.build_dir / "AWTEXT.BIN").write_bytes(tables)
    shutil.copy2(args.build_dir / "AWTEXT.BIN", args.output_dir / "AWTEXT.BIN")
    shutil.copy2(args.build_dir / "ANOTHER.APP", args.output_dir / "ANOTHER.APP")
    shutil.copy2(src / "README.md", args.output_dir / "manual.md")
    (args.output_dir / "Play.txt").write_text("ANOTHER.APP\n", encoding="ascii")
    if not any(path.name.casefold() == "autoexec.wbmp" for path in args.output_dir.iterdir()):
        copy_icon("another-world", args.output_dir / "autoexec.wbmp")
    shutil.copy2(ROOT / "LICENSE", args.output_dir / "COPYING.txt")
    shutil.copy2(ROOT / "third_party/rp2040-softfloat/LICENSE.TXT", args.output_dir / "RP2040-LICENSE.txt")
    shutil.copy2(ROOT / "tools/apps/packer/third_party/zx0/LICENSE", args.output_dir / "ZX0-LICENSE.txt")
    report = json.loads((args.build_dir / "ANOTHER.json").read_text())
    report["text_sha256"] = hashlib.sha256(tables).hexdigest()
    if cache := prepare(args.output_dir):
        report["storm_cache_sha256"] = hashlib.sha256(cache.read_bytes()).hexdigest()
        exit_cache = args.output_dir / "AWEXIT.BIN"
        if exit_cache.is_file():
            report["exit_cache_sha256"] = hashlib.sha256(exit_cache.read_bytes()).hexdigest()
    report["app_sha256"] = hashlib.sha256((args.output_dir / "ANOTHER.APP").read_bytes()).hexdigest()
    report["game_data_included"] = False
    report["hardware_verified"] = False
    (args.build_dir / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")
    print("Another World APP: " + str(args.output_dir / "ANOTHER.APP"))
    print("Required display plan, font and text: " + str(args.output_dir / "AWTEXT.BIN"))


if __name__ == "__main__":
    main()
