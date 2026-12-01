"""Verify and run the six 125 MHz measurements on the assigned PicoCalc."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import time

import timeline

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
import hil_mk61_ai as hil

GAME = "/Games/Another World"
APP = "AWWIN.APP"
CFG = "AWWIN.CFG"
ORDER = "ABBAAB"
BUILD, CRC = "CBF90897", "5435C85E"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def manifest(directory, cache):
    files = {APP: directory / "arm" / APP, "AWX2451.BIN": cache, "AWG2451.BIN": directory / "AWG2451.BIN"}
    image = files[APP].read_bytes()
    return {
        "uid": hil.UID, "firmware": [BUILD, CRC], "cpu_hz": 125000000, "spi_hz": 24000000,
        "series": ORDER, "directory": GAME, "leads_ms": [4, 20], "seconds": 600,
        "files": {name: {"size": path.stat().st_size, "sha256": hil.sha(path)} for name, path in files.items()},
        "config": {v: digest(v.encode()) for v in "AB"},
        "app_crc": f"{struct.unpack_from('<I', image, 52)[0]:08X}",
        "app_memory": struct.unpack_from("<I", image, 32)[0],
        "runner_sha256": hil.sha(__file__), "transport_sha256": hil.sha(hil.__file__),
    }


def analyze(raw, variant, spec, host=False):
    log = raw.replace("\r", "")
    lines = log.splitlines()
    for token in ("EXIT FIRST 4FC268F0", "TUNE BOOT 1 1 1 125000000 24000000 1",
                  "EXIT MODE 1 125000000 24000000 0", "TUNE SET 4 20 1"):
        if lines.count(token) != 1:
            raise ValueError(f"{variant}: missing {token}")
    expected = "0 0 25 8526 4" if variant == "A" else "1 1 0 0 4"
    if "WINDOW AB " + expected not in lines:
        raise ValueError("wrong variant, fallback, snapshot or display geometry")
    queue = re.search(r"^QUEUE52 (\d+) (\d+) (\d+) (\d+)$", log, re.M)
    if not queue or list(map(int, (queue[1], queue[3]))) != [int(variant == "B")] * 2:
        raise ValueError("missing deferred rectangle or unexpected queue use")
    if host:
        log += "\nAPP_FLOW_RESULT=0\n"  # The host harness calls the entry point directly.
    else:
        ack = f"APP_RESULT=0 CRC={spec['app_crc']} MEMORY={spec['app_memory']}"
        if lines.count(ack) != 1 or lines.count("APP_FLOW_RESULT=0") != 1:
            raise ValueError("application identity or completion mismatch")
    _, rows = timeline.read(log)
    events = [tuple(map(int, line.split()[2:])) for line in lines if line.startswith("EXIT F ")]
    expected_events = [(n, 2, 1 if n < 2452 else 2, rows[n][-1], size)
                       for n, size in zip(range(2449, 2454), (0, 0, 76800, 4664, 27976))]
    if events != expected_events:
        raise ValueError("unexpected physical SPI event or payload")
    row = {"variant": variant}
    for n in range(2450, 2454):
        row[f"to_{n}_us"] = timeline.delta(rows[n][-1], rows[n - 1][-1])
    deadline, released, ready, wait, done, submit, first, last = rows[2453]
    row.update(in_tolerance=38000 <= row["to_2453_us"] <= 42000,
               queued_at_vm_return=int(queue[2]), queue_retries=int(queue[4]),
               vm_start_before_2452_done_us=timeline.delta(rows[2452][-1], released),
               vm_2453_us=timeline.delta(ready, released), prepare_2453_us=timeline.delta(wait, ready),
               wait_2453_us=timeline.delta(done, wait), submit_to_cs_us=timeline.delta(first, submit),
               first_to_last_cs_us=timeline.delta(last, first), deadline_error_us=timeline.delta(last, deadline))
    return row


def state(port):
    for _ in range(4):
        report = port.status()
        fields = {}
        for key, value in re.findall(r"(?<![A-Z_])([A-Z_]+)=([^\s]+)", report):
            fields.setdefault(key, value)
        required = {"BUILD", "ACTUAL", "EXPECTED", "FIRMWARE_CRC", "RUNTIME", "SERVICE", "UI", "USB_DISK"}
        if required <= fields.keys():
            if [fields[k] for k in ("BUILD", "ACTUAL", "EXPECTED", "FIRMWARE_CRC", "USB_DISK")] != [
                    BUILD, CRC, CRC, "valid", "0"]:
                raise ValueError("firmware or disk ownership changed")
            return {k: fields[k] for k in sorted(required)}
        time.sleep(.15)
    raise ValueError("incomplete board status")


def idle(port, after_own_run=False):
    report = state(port)
    if after_own_run:
        if ((report["UI"], report["SERVICE"], report["RUNTIME"]) == ("CALCULATOR", "BROWSER", "NONE") or
                report["RUNTIME"] == "APP" and f"PATH=[{GAME}/{APP}]" in port.status()):
            hil.leave_app(port)
            report = state(port)
        if (report["UI"], report["SERVICE"], report["RUNTIME"]) == ("MENU", "CLOSED", "NONE"):
            port.send(b"\x1e\t")
            time.sleep(.28)
            report = state(port)
    if (report["UI"], report["SERVICE"], report["RUNTIME"]) != ("CALCULATOR", "CLOSED", "NONE"):
        raise ValueError(f"unexpected foreground {report}")
    return report


def listing(port):
    cmd = f'ls "{GAME}"'
    return {row.split(b"\t")[-1].decode().upper() for row in hil.listing_rows(port.command(cmd), cmd)}


def run(port_path, directory, cache, out, spec):
    until = time.monotonic() + 580
    names = set(spec["files"]) | {CFG}
    files = {APP: directory / "arm" / APP, "AWX2451.BIN": cache, "AWG2451.BIN": directory / "AWG2451.BIN"}
    out.mkdir(parents=True, exist_ok=False)
    hil.PORT = port_path
    hil.wait_usb_identity(5)
    port = hil.Serial(until - 40)
    owned, rows, uploads = set(), [], {}
    started = False

    def put(name, data):
        owned.add(name)
        uploads[name if name != CFG else f"{name}-{data.decode()}"] = hil.upload(port, f"{GAME}/{name}", data)

    def remove(name):
        port.command(f'rm "{GAME}/{name}"')
        if name in listing(port):
            raise ValueError(f"cleanup failed for {name}")
        owned.discard(name)

    try:
        idle(port)
        port.commands()
        hil.identity(port)
        before = listing(port)
        if before & names or not {"MEMLIST.BIN", "BANK01", "ANOTHER.APP"} <= before:
            raise ValueError("wrong folder or colliding temporary file")
        for name, path in files.items():
            data = path.read_bytes()
            if digest(data) != spec["files"][name]["sha256"]:
                raise ValueError("local payload changed")
            put(name, data)
        previous = None
        for index, variant in enumerate(ORDER, 1):
            if port.deadline - time.monotonic() < 85:
                raise TimeoutError("insufficient window remaining for another full run")
            if previous != variant:
                if previous:
                    remove(CFG)
                put(CFG, variant.encode())
                previous = variant
            print(f"Run {index}/6 {variant}", flush=True)
            port.data.clear()
            started = True
            port.send(f'open "{GAME}/{APP}"\r'.encode())
            try:
                port.wait(lambda b: re.search(rb"(?m)^APP_FLOW_RESULT=[^\r\n]+[\r\n]", b) or
                          b"EXIT FAIL" in b or b"@MKC:ERROR" in b, 85)
            finally:
                raw = bytes(port.data).replace(b"\r", b"")
                (out / f"{index}-{variant}.txt").write_bytes(raw)
            result = analyze(raw.decode("ascii", "replace"), variant, spec)
            rows.append({"run": index, **result})
            with (out / "runs.csv").open("w", newline="") as stream:
                writer = csv.DictWriter(stream, fieldnames=rows[0], lineterminator="\n")
                writer.writeheader()
                writer.writerows(rows)
            print("Controller intervals, us", [result[f"to_{n}_us"] for n in range(2450, 2454)], flush=True)
            idle(port, after_own_run=True)
            started = False
            port.commands()
    finally:
        try:
            port.deadline = until
            if owned:
                idle(port, after_own_run=started)
                port.commands()
                port.command("fsput cancel")
                for name in sorted(owned & listing(port)):
                    remove(name)
                if names & listing(port):
                    raise ValueError("temporary files remain")
                (out / "uploads.json").write_text(json.dumps(uploads, indent=2) + "\n")
                port.send(b"\x1e")
                final = idle(port)
                (out / "cleanup.json").write_text(json.dumps(final, indent=2) + "\n")
                print("Verified cleanup, CALCULATOR/SERVICE=CLOSED", flush=True)
        finally:
            port.close()


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("verify", "run"))
    cli.add_argument("--package", required=True, type=Path)
    cli.add_argument("--cache", required=True, type=Path)
    cli.add_argument("--manifest-sha")
    cli.add_argument("--port")
    cli.add_argument("--output", type=Path)
    args = cli.parse_args()
    directory = args.package.resolve()
    spec = manifest(directory, args.cache)
    blob = json.dumps(spec, indent=2).encode() + b"\n"
    if args.action == "verify":
        for variant in "AB":
            for swapped in (0, 1):
                analyze((directory / f"host-{variant}-{swapped}.txt").read_text(), variant, spec, host=True)
        (directory / "manifest.json").write_bytes(blob)
        print(blob.decode(), digest(blob))
    elif not args.port or not args.output or digest(blob) != args.manifest_sha or (directory / "manifest.json").read_bytes() != blob:
        cli.error("run requires the verified manifest SHA, port, and output directory")
    else:
        run(args.port, directory, args.cache, args.output, spec)
