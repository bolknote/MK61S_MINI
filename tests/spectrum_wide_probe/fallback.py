#!/usr/bin/env python3
"""Prepare the pinned Wide resident offline, or install it during a hardware window."""
import argparse
from contextlib import closing
import errno
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

from capture import BUILD, CRC, hil, missing_wsp4_record

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "dev/lib"), str(ROOT / "ports/picocalc")]
from seal_picocalc import LIMIT, verify
from uf2 import validate

UID = "E6657CD423721C35"
NATIVE = (UID, 0xcafe, 0x4003)
BOOTSEL = ("E0C9125B0D9B", 0x2e8a, 3)
STEM = "mk61s-picocalc-pico-h"
UF2, BIN = STEM + ".uf2", STEM + ".bin"
PINS = {UF2: "6e85694f64fe66d7eefaab8fa9c49d0fb22c74de5b36536efa58d935bfeb86c0",
        BIN: "944521e70d01e0aabe89a7a6f63465eba07f57d84a4405d8dd46536901b3c74b",
        "picotool": "5663fbca81c3388725d4c02fed2f2da8bf167b0d9f782a3ac9e3d1f52b7a10eb",
        "libusb-1.0.0.dylib": "b3d0c88bcb04fe61e4f56bc304a31fef56e19ee5ec2edaebd0fce44afb2b9237"}
TARGET = (BUILD, CRC)
BUNDLE = ROOT / ".build/spectrum-wide-probe/fallback"


def check_files(paths):
    data = {}
    for name, digest in PINS.items():
        data[name] = paths[name].read_bytes()
        if hashlib.sha256(data[name]).hexdigest() != digest:
            raise ValueError(f"{name}: wrong SHA-256")
    validate(data[UF2], data[BIN])
    footer = verify(data[BIN], 932812)
    if footer["crc32"].upper() != CRC or (len(data[BIN]) + 255) // 256 * 256 > LIMIT:
        raise ValueError("firmware CRC or Flash bounds mismatch")
    return {"uid": UID, "build": BUILD, "crc": CRC, "bin_bytes": len(data[BIN]),
            "uf2_bytes": len(data[UF2]), "footer": footer, "sha256": PINS}


def prepare(image, tools, bundle):
    bundle.mkdir(parents=True, exist_ok=True)
    # Each published file has one allowed digest. A simultaneous prepare
    # cannot truncate an image already open for verification or flashing.
    with tempfile.TemporaryDirectory(dir=bundle) as tmp:
        stage = Path(tmp)
        for name in PINS:
            shutil.copy2((image if name in (UF2, BIN) else tools) / name, stage / name)
        report = check_files({n: stage / n for n in PINS})
        (stage / "proof.json").write_text(json.dumps(report, indent=2) + "\n")
        for name in (*PINS, "proof.json"):
            (stage / name).replace(bundle / name)
    return report


def idle_tuple(status):
    fields = set(status.split())
    if not {"RUNTIME=NONE", "SERVICE=CLOSED", "UI=CALCULATOR", "RUN=0", "USB_DISK=0",
            "FIRMWARE_CRC=valid"} <= fields:
        raise ValueError("native session is active, incomplete or has an unverified CRC")
    def word(key):
        hits = re.findall(rf"(?<!\S){key}=([0-9A-Fa-f]{{8}})(?=\s|$)", status)
        if len(hits) != 1:
            raise ValueError(f"missing or ambiguous native {key}")
        return hits[0].upper()
    crc = word("EXPECTED")
    if crc != word("ACTUAL"):
        raise ValueError("native Flash CRC mismatch")
    return word("BUILD"), crc


def wide_status(status):
    # This idle status is emitted by the exact WSP4 build. Ctrl-G is handled
    # in the foreground service pump, so silence at the calculator is normal.
    return all(re.search(rf"\b{k}=\d+\b", status) for k in
               ("LCD_SPLIT0", "LCD_SPLIT12", "LCD_WIDE_FEED", "LCD_WIDE_CLOSE_US"))


def choose(status, handed, missing=None):
    current = idle_tuple(status)
    if current != handed:
        raise ValueError(f"handoff {handed} differs from running firmware {current}")
    if current != TARGET:
        return "different resident"
    if missing is None:
        return None  # The actual WSP4 packet is requested at the final marker.
    boot = re.search(r"\bBOOTS=(\d+)\b", status)
    if not boot or missing != missing_wsp4_record(int(boot[1])):
        raise ValueError("missing WSP4 evidence does not match the live boot and owned fixture")
    return "no WSP4 at the final marker on a responsive CDC link"


def flash_id(info):
    return [v.upper() for v in re.findall(r"(?mi)^\s*flash id:[ \t]*0x([a-f0-9]+)[ \t]*$", info)]


def install(bundle, handed, output, missing=None):
    from hil_pow_classic import connect, locate
    proof = check_files({name: bundle / name for name in PINS})
    output.mkdir(parents=True, exist_ok=False)
    (output / "image.json").write_text(json.dumps(proof, indent=2) + "\n")
    location = locate(*NATIVE)["locationID"]
    with closing(connect(*NATIVE, location, 8)) as port:
        reason = choose(port.status(), handed, missing)
        port.commands()
        hil.identity(port)
        port.send(b"\x1e")
        # Verify the handoff again after the UID query, in raw terminal mode.
        status = port.status()
        if choose(status, handed, missing) != reason or "TERMINAL=RAW" not in status.split():
            raise ValueError("native state changed before BOOTSEL")
        if not reason:
            return {"action": "reused", "uid": UID, "build": BUILD, "crc": CRC, "location": location}
        port.send(b"!")
        try:
            port.wait(lambda b: b"Entering RP2040 USB BOOTSEL" in b, 3)
        except TimeoutError:
            pass  # The ROM identity at the same USB location is authoritative.
        except OSError as exc:
            if exc.errno not in (errno.ENXIO, errno.EIO) and str(exc) != "CDC disconnected":
                raise

    def pico(*args):
        try:
            return subprocess.run([str(bundle / "picotool"), *map(str, args), "--ser", UID], check=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90,
                                  env=dict(os.environ, DYLD_LIBRARY_PATH=str(bundle))).stdout
        except subprocess.CalledProcessError as exc:
            (output / (args[0] + "-failed.txt")).write_text(exc.stdout or "")
            raise

    end = time.monotonic() + 20
    while True:
        try:
            locate(*BOOTSEL, location)
            info = pico("info", "-a")
            break
        except (ValueError, subprocess.CalledProcessError):
            if time.monotonic() >= end:
                raise TimeoutError("BOOTSEL did not appear at the verified Pico USB location")
            time.sleep(.15)
    if flash_id(info) != [UID]:
        raise ValueError("BOOTSEL Flash ID mismatch")
    (output / "load.txt").write_text(pico("load", "-v", bundle / UF2))
    (output / "verify.txt").write_text(pico("verify", bundle / BIN))
    pico("reboot")
    with closing(connect(*NATIVE, location, 25)) as port:
        end = time.monotonic() + 15
        while True:
            try:
                status = port.status()
            except TimeoutError:
                status = ""
            if "FIRMWARE_CRC=valid" in status.split() and wide_status(status):
                if idle_tuple(status) != TARGET:
                    raise ValueError("post-write native build or CRC mismatch")
                break
            if time.monotonic() >= end:
                raise ValueError("post-write native CRC or Wide status unavailable")
            time.sleep(.25)
        port.commands()
        hil.identity(port)
        port.send(b"\x1e")
    return {"action": "installed", "uid": UID, "reason": reason, "previous": handed, "build": BUILD,
            "crc": CRC, "location": location, "picotool_verify": True}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    subs = ap.add_subparsers(dest="action", required=True)
    offline = subs.add_parser("prepare", help="local files only")
    offline.add_argument("--image", type=Path, default=ROOT / ".build/wide-windows-20261201/image")
    offline.add_argument("--tools", type=Path, default=ROOT / ".build/wide-spi3-20261121/tool")
    live = subs.add_parser("ensure", help="use only in the allocated hardware window")
    for p in (offline, live):
        p.add_argument("--bundle", type=Path, default=BUNDLE)
    live.add_argument("--from-build", required=True)
    live.add_argument("--from-crc", required=True)
    live.add_argument("--wsp4-failure", type=Path, help="wsp4-missing.json from the same boot, if present")
    live.add_argument("--output", type=Path, required=True)
    args = ap.parse_args()
    if args.action == "prepare":
        result = prepare(args.image, args.tools, args.bundle)
    else:
        handed = (args.from_build.upper(), args.from_crc.upper())
        if any(not re.fullmatch(r"[0-9A-F]{8}", v) for v in handed):
            ap.error("expected eight hex digits for the handoff build and CRC")
        missing = json.loads(args.wsp4_failure.read_text()) if args.wsp4_failure else None
        result = install(args.bundle.resolve(), handed, args.output, missing)
        (args.output / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
