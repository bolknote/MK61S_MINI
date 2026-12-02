#!/usr/bin/env python3
"""Run four Wide captures in an allocated PicoCalc window on resident 445C5E9F."""
import argparse
from contextlib import closing
import hashlib
import json
from pathlib import Path
import re
import sys
import time

from fixtures import BANK_AGE_LIMITS, FRAMES, ORDER
from report import RECORD, V1_RECORD, decode_trace
from resident import COUNTERS, ERROR_COUNTERS, PACKET_BYTES, verify_capture

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import hil_mk61_ai as hil

FOLDER = "/Programs/WDWN1201"
APP = FOLDER + "/ZXVIDEO.APP"
BUILD, CRC = "445C5E9F", "4585BB8B"
FILES = {"48.rom", "128-0.rom", "128-1.rom", "AY.S3M", "ZXVIDEO.APP", "REPEAT.SZX", "ALTERN.SZX", "TRACE.BIN"}

def resident_state(status):
    fields = set(status.split())
    if not {f"BUILD={BUILD}", f"EXPECTED={CRC}", f"ACTUAL={CRC}", "FIRMWARE_CRC=valid", "USB_DISK=0"} <= fields:
        raise ValueError("unexpected PicoCalc resident or active USB disk")
    return fields


def check_idle(status):
    if not {"RUNTIME=NONE", "SERVICE=CLOSED", "UI=CALCULATOR", "RUN=0"} <= resident_state(status):
        raise ValueError("PicoCalc has an active session")


def entries(port, folder):
    cmd = f'ls "{folder}"'
    return {row.split(b"\t")[-1].upper() for row in hil.listing_rows(port.command(cmd), cmd)}


def release(port, output):
    fields = resident_state(port.status())
    if "RUNTIME=APP" in fields and f"PATH=[{APP}]" in fields:
        port.send(b"\x1e\x90")
    elif "RUNTIME=NONE" not in fields:
        raise ValueError("unexpected foreground APP during cleanup")
    hil.leave_app(port)
    port.command("fsput cancel")
    # Keep any trace that reached SD even if USB dropped after F10.
    if b"WDWN1201/" in entries(port, "/Programs"):
        if b"TRACE.BIN" in entries(port, FOLDER):
            (output / "TRACE.BIN").write_bytes(hil.download(port, FOLDER + "/TRACE.BIN"))
        port.command(f'rm -r "{FOLDER}"', 30)
        if b"WDWN1201/" in entries(port, "/Programs"):
            raise ValueError("temporary Wide directory still on SD")
    port.send(b"\x1e")
    check_idle(port.status())


def baseline(status):
    values = {}
    for key in (*COUNTERS.values(), *ERROR_COUNTERS.values()):
        pattern = r"^PSRAM=[^\n]*?\bERRORS=(\d+)" if key == "PSRAM_ERRORS" else rf"\b{key}=(\d+)\b"
        match = re.search(pattern, status, re.M)
        if match is None and key != "LCD_COLOR_FRAMES":
            raise ValueError(f"idle status missing {key}")
        values[key] = int(match[1]) if match else 0  # no history before the first LCD frame
    return values


def capture_packet(port, output):
    for attempt in range(4):
        port.data.clear()
        port.send(b"\x07")
        try:
            raw = port.wait(lambda b: b"WSP_BUSY" in b or
                            (b"WSP4" in b and len(b) >= b.index(b"WSP4") + PACKET_BYTES), 3)
        except TimeoutError:
            if attempt == 0 and not port.data:
                evidence = wsp4_failure(port)
                if evidence:
                    (output / "wsp4-missing.json").write_text(json.dumps(evidence) + "\n")
            raise
        at = raw.find(b"WSP4")
        if at >= 0:
            return raw[at:at + PACKET_BYTES]
        time.sleep(0.2)
    raise ValueError("final Wide frame did not reach GRAM")


def missing_wsp4_record(boots):
    return {"uid": hil.UID, "build": BUILD, "crc": CRC, "boots": boots, "app": APP,
            "marker": "34129171", "silent_requests": 2, "live_status_replies": 3}


def wsp4_failure(port):
    """Distinguish a missing handler from a late frame or a broken CDC link."""
    required = {f"BUILD={BUILD}", f"EXPECTED={CRC}", f"ACTUAL={CRC}", "FIRMWARE_CRC=valid",
                "TERMINAL=RAW", "RUNTIME=APP", f"PATH=[{APP}]", "LCD_FRAME_CRC=34129171"}
    boots = []
    for i in range(3):
        state = port.status()
        match = re.search(r"\bBOOTS=(\d+)\b", state)
        if not required <= set(state.split()) or not match:
            return None
        boots.append(int(match[1]))
        if i == 2:
            break
        port.data.clear()
        port.send(b"\x07")
        try:
            port.wait(lambda b: b"WSP" in b, 2)
            return None  # Even WSP_BUSY or a partial WSP4 proves the handler spoke.
        except TimeoutError:
            if port.data:
                return None  # Unexpected or truncated bytes are not proof of silence.
    if len(set(boots)) != 1:
        return None
    return missing_wsp4_record(boots[0])


def run_slot(port, output, number, compare_bank_age=False):
    status = port.status()
    if "RUNTIME=NONE" not in status or "LCD_WIDE_FEED=7" not in status:
        raise ValueError("expected an idle resident in wide-feed7")
    base = baseline(status)
    (output / f"{number}-base.json").write_text(json.dumps(base) + "\n")
    port.commands()
    port.data.clear()
    port.send(f'run "{APP}"\r'.encode())
    port.send(b"\x1e")
    port.wait(lambda b: b"SP STATE=PLAYING" in b, 25)
    stop = time.monotonic() + FRAMES * 0.02048 + 0.3
    while time.monotonic() < stop:
        port.pump(0.06)
        if b"SP STATE=PAUSED" in port.data:
            raise ValueError("Wide fixture closed before its final frame")
    packet = capture_packet(port, output)
    (output / f"{number}-packet.bin").write_bytes(packet)
    result = verify_capture(packet, base)
    port.send(b"\x1e\x90")
    port.wait(lambda b: b"WIDE trace saved" in b, 5)
    hil.leave_app(port)
    trace = hil.download(port, FOLDER + "/TRACE.BIN")
    (output / "TRACE.BIN").write_bytes(trace)
    decode_trace(trace, number, compare_bank_age)
    return result


def run(package, output):
    manifest = json.loads((package / "manifest.json").read_text())
    limits = tuple(manifest.get("bank_age_limits", (1,)*4))
    compare_bank_age = limits == BANK_AGE_LIMITS
    order = ("REPEAT",)*4 if compare_bank_age else ORDER
    if (set(manifest["sha256"]) != FILES or tuple(manifest["order"]) != order or
            limits not in ((1,)*4, BANK_AGE_LIMITS) or
            (manifest["resident_build"], manifest["resident_crc"]) != (BUILD, CRC)):
        raise ValueError("wrong Wide package")
    payloads = {name: (package / "WDWN1201" / name).read_bytes() for name in sorted(FILES)}
    if any(hashlib.sha256(data).hexdigest() != manifest["sha256"][name] for name, data in payloads.items()):
        raise ValueError("local Wide package hash mismatch")
    layouts = (RECORD,) if compare_bank_age else (RECORD, V1_RECORD)
    if not any(payloads["TRACE.BIN"] == bytes(layout.size * len(order)) for layout in layouts):
        raise ValueError("Wide package already contains measurements")
    output.mkdir(parents=True, exist_ok=False)
    hil.wait_usb_identity()
    owned = []
    with closing(hil.Serial(time.monotonic() + 300)) as port:
        check_idle(port.status())
        port.commands()
        hil.identity(port)
        try:
            hil.create_owned(port, FOLDER, owned, output)
            for name, data in payloads.items():
                hil.upload(port, FOLDER + "/" + name, data)
            if b"LCD_WIDE_FEED=7" not in port.command("display wide-feed7"):
                raise ValueError("could not select wide-feed7")
            for n, fixture in enumerate(order, 1):
                result = run_slot(port, output, n, compare_bank_age)
                print(n, fixture, json.dumps(result), flush=True)
        finally:
            if owned:
                try:
                    release(port, output)
                except (OSError, TimeoutError):
                    port.close()
                    hil.wait_usb_identity(15)
                    with closing(hil.Serial(time.monotonic() + 40)) as cleanup:
                        release(cleanup, output)
            else:
                port.send(b"\x1e")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="macOS CDC callout for the test PicoCalc")
    parser.add_argument("package", type=Path, help="output directory of prepare.py")
    parser.add_argument("output", type=Path, help="new directory for the four measurements")
    args = parser.parse_args()
    hil.PORT = args.port
    run(args.package, args.output)
