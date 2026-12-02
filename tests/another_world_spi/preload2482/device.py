"""Verify the display experiment offline or run the granted ABBAAB series."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "storm_exit/gram/tune"))
import window_ab as board

hil = board.hil
GAME = board.GAME
RETAIL, PROBE, CFG = "AWRET82.APP", "AWP2482.APP", "AW2482.CFG"
ORDER = "ABBAAB"
SEEN = (2452, 2453, *range(2478, 2487))
VISIBLE = (4664, 27976, 12224, 11564, 5504, 7912, 0, 0, 0, 0, 8784)
FLOW = re.compile(rb"(?m)^APP_FLOW_RESULT=[^\r\n]+[\r\n]")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def app_identity(path):
    data = path.read_bytes()
    return {"crc": f"{struct.unpack_from('<I', data, 52)[0]:08X}",
            "memory": struct.unpack_from("<I", data, 32)[0]}


def check_ack(raw, app):
    line = f"APP_RESULT=0 CRC={app['crc']} MEMORY={app['memory']}"
    if raw.splitlines().count(line) != 1 or raw.splitlines().count("APP_FLOW_RESULT=0") != 1:
        raise ValueError(f"missing APP completion or identity: {line}")


def measure(log, variant, spec, host=False):
    lines = log.splitlines()
    candidate = variant == "B"
    mode = int(candidate)
    if ("PRE FIRST 4FC268F0" not in lines or
            not re.search(rf"(?m)^PRE BOOT {mode} 1 1 1 125000000 24000000 1 \d+$", log)):
        raise ValueError("unexpected first frame, clock, pages, cache, or PIO")
    path = re.search(r"(?m)^PRE PATH ([01]) \1$", log)
    end = re.search(r"(?m)^PRE END (\d+) (\d+) (\d+) (\d+) (\d+) 0 14824B77$", log)
    if not path or not end or list(map(int, end.groups()[:3])) != ([3, 25, 128000] if candidate else [0, 0, 0]):
        raise ValueError("incomplete preload, invalid CS timestamps or wrong end frame")
    if not host:
        check_ack(log, spec["apps"][PROBE])
    hidden = (0, 0, 0, 40960, 40960, 46080, 12964, 128000, 5000, 128000, 0) if candidate else (
        0, 0, 0, 0, 0, 0, 128000, 128000, 5000, 128000, 0)
    events = [tuple(map(int, line.split()[2:])) for line in lines if line.startswith("PRE F ")]
    if len(events) != len(SEEN):
        raise ValueError("missing or duplicate frame")
    pcm_start, pcm_end = map(int, end.groups()[3:])
    if 0xffffffff in (pcm_start, pcm_end):
        raise ValueError("no PCM status available for the measured scene")
    row = {"variant": variant, "spare": int(path[1]), "pcm_underruns": (pcm_end - pcm_start) % 2**32}
    for (n, slices, kind, stamp, vb, hb), frame, visible, staged in zip(events, SEEN, VISIBLE, hidden):
        if (n, slices, kind, vb, hb) != (frame, 2, 1 if 2482 <= n <= 2485 else 2, visible, staged):
            raise ValueError(f"unexpected display transaction at {frame}: {n, slices, kind, vb, hb}")
        if n not in (2452, 2478):
            delta = (stamp - previous) % 2**32
            if not 0 < delta < 1_000_000:
                raise ValueError(f"invalid interval at {n}: {delta}")
            row[f"to_{n}_us"] = delta
        previous = stamp
    return row


def fixture(directory, game):
    files = {RETAIL: game / "ANOTHER.APP", PROBE: directory / "arm" / PROBE,
             "AWPS82.BIN": game / "AWSTORM.BIN", "AWPE82.BIN": game / "AWEXIT.BIN"}
    spec = {"uid": hil.UID, "seconds": 720, "clock": [125000000, 24000000], "series": ORDER,
            "frames": SEEN, "directory": GAME, "retail_smoke": "single Escape on installed game resources",
            "files": {name: {"bytes": path.stat().st_size, "sha256": hil.sha(path)} for name, path in files.items()},
            "apps": {name: app_identity(files[name]) for name in (PROBE, RETAIL)},
            "config": {mode: digest(mode.encode()) for mode in "AB"}, "config_name": CFG,
            "scripts": {Path(f).name: hil.sha(f) for f in (Path(__file__), Path(board.__file__), Path(hil.__file__),
                                                             HERE / "build.py", HERE / "preload.h", HERE / "meter.h")}}
    if spec["apps"][PROBE]["memory"] != spec["apps"][RETAIL]["memory"]:
        raise ValueError("different SRAM allowance")
    for variant in "AB":
        for side in (0, 1):
            for legacy in (False, True):
                suffix = "-legacy" if legacy else ""
                row = measure((directory / f"host-{variant}-{side}{suffix}.txt").read_text(), variant, spec, host=True)
                if row["spare"] == legacy:
                    raise ValueError("host replay used the wrong display driver")
    return files, spec


def uid_port():
    def walk(node):
        yield node
        for child in node.get("IORegistryEntryChildren", []):
            yield from walk(child)
    data = subprocess.check_output(
        ["/usr/sbin/ioreg", "-a", "-r", "-c", "IOUSBHostDevice", "-l", "-w", "0"], timeout=8)
    roots = plistlib.loads(data) if data.strip() else []
    ports = {entry["IOCalloutDevice"] for root in roots for dev in walk(root) if dev.get("USB Serial Number") == hil.UID
             for entry in walk(dev) if entry.get("IOCalloutDevice", "").startswith("/dev/cu.usbmodem")}
    if len(ports) != 1:
        raise RuntimeError(f"expected exactly one native CDC port for {hil.UID}, found {sorted(ports)}")
    return ports.pop()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n")


def write_host_traffic(directory):
    traffic = []
    for mode in "AB":
        log = (directory / f"host-{mode}-0.txt").read_text()
        rows = (line.split() for line in log.splitlines() if line.startswith("PRE F "))
        traffic.append({int(row[2]): (int(row[6]), int(row[7])) for row in rows})
    a, b = traffic
    with (directory / "host-traffic.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(["frame", "stock_visible_bytes", "stock_hidden_bytes", "preload_visible_bytes",
                         "preload_hidden_bytes", "stock_min_pixel_spi_ms_at_24mhz", "preload_min_pixel_spi_ms_at_24mhz"])
        for n in SEEN:
            writer.writerow([n, *a[n], *b[n], f"{sum(a[n])/3000:.3f}", f"{sum(b[n])/3000:.3f}"])


def smoke(port, out, spec):
    launch = f'open "{GAME}/{RETAIL}"\r'.encode()
    port.data.clear()
    port.send(launch)
    reports = []
    counts = []
    until = time.monotonic() + 46
    while time.monotonic() < until:
        time.sleep(1.0)
        report = port.status()
        reports.append(report)
        if "RUNTIME=APP" not in report or f"PATH=[{GAME}/{RETAIL}]" not in report:
            continue
        frames = re.search(r"\bLCD_COLOR_FRAMES=(\d+)\b", report)
        if "SYS_HZ=125000000" in report and frames and int(frames[1]):
            counts.append(int(frames[1]))
        if len(counts) >= 2 and counts[-1] > counts[0]:
            break
    (out / "retail-status.txt").write_text("\n".join(reports))
    if len(counts) < 2 or counts[-1] <= counts[0]:
        raise ValueError("retail foreground or advancing color submissions not confirmed")
    port.data.clear()
    port.send(b"\x1e\x1b")
    try:
        port.wait(FLOW.search, 15)
    finally:
        raw = bytes(port.data).replace(b"\r", b"").decode("ascii", "replace")
        (out / "retail-exit.txt").write_text(raw)
    check_ack(raw, spec["apps"][RETAIL])
    print(f"Retail control: LCD submissions {counts[0]} -> {counts[-1]}, one Escape.", flush=True)


def run(files, spec, out, build, crc):
    until = time.monotonic() + spec["seconds"]
    board.BUILD, board.CRC = build, crc
    hil.PORT = uid_port()
    hil.wait_usb_identity(5)
    out.mkdir(parents=True, exist_ok=False)
    owned, uploads, results = set(), {}, []
    port = hil.Serial(until - 40)
    names = set(files) | {CFG}
    started = False

    def put(name, data):
        owned.add(name)
        key = name if name != CFG else f"{name}-{data.decode()}"
        uploads[key] = hil.upload(port, f"{GAME}/{name}", data)

    def remove(name):
        port.command(f'rm "{GAME}/{name}"')
        if name in board.listing(port):
            raise ValueError(f"failed to remove owned {name}")
        owned.discard(name)

    try:
        initial = board.idle(port)
        port.commands()
        hil.identity(port)
        before = board.listing(port)
        if names & before or not {"BANK01", "MEMLIST.BIN", "ANOTHER.APP"} <= before:
            raise ValueError("temporary path collision or missing game folder")
        write_json(out / "board.json", {"initial": initial, "uid": hil.UID, "port": hil.PORT,
                   "stock_caches": {n: digest(hil.download(port, f"{GAME}/{n}")) if n in before else None
                                    for n in ("AWSTORM.BIN", "AWEXIT.BIN")}})
        for name, file in files.items():
            data = file.read_bytes()
            if digest(data) != spec["files"][name]["sha256"]:
                raise ValueError(f"local payload changed: {name}")
            put(name, data)
        board.APP = RETAIL
        started = True
        smoke(port, out, spec)
        board.idle(port, after_own_run=True)
        started = False
        port.commands()
        previous = None
        board.APP = PROBE
        for index, variant in enumerate(ORDER, 1):
            if port.deadline - time.monotonic() < 90:
                raise TimeoutError("window insufficient for next launch")
            if variant != previous:
                if previous:
                    remove(CFG)
                put(CFG, variant.encode())
                previous = variant
            print(f"{index}/6 {variant}", flush=True)
            started = True
            port.data.clear()
            port.send(f'open "{GAME}/{PROBE}"\r'.encode())
            try:
                port.wait(lambda data: FLOW.search(data) or b"PRE FAIL" in data or b"@MKC:ERROR" in data, 85)
            finally:
                raw = bytes(port.data).replace(b"\r", b"").decode("ascii", "replace")
                (out / f"{index}-{variant}.txt").write_text(raw)
            row = measure(raw, variant, spec)
            results.append({"run": index, **row})
            with (out / "runs.csv").open("w", newline="") as stream:
                writer = csv.DictWriter(stream, fieldnames=results[0], lineterminator="\n")
                writer.writeheader()
                writer.writerows(results)
            print(row, flush=True)
            board.idle(port, after_own_run=True)
            started = False
            port.commands()
    finally:
        try:
            port.deadline = until
            if owned:
                board.idle(port, after_own_run=started)
                port.commands()
                port.command("fsput cancel")
                for name in sorted(owned & board.listing(port)):
                    remove(name)
                if names & board.listing(port):
                    raise ValueError("temporary files remain")
                write_json(out / "uploads.json", uploads)
                port.send(b"\x1e")
                write_json(out / "cleanup.json", board.idle(port))
                print("Verified cleanup, CALCULATOR/SERVICE=CLOSED", flush=True)
        finally:
            port.close()


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("verify", "run"))
    cli.add_argument("--package", type=Path, default=Path(".build/aw2482"))
    cli.add_argument("--game", type=Path, default=Path(".build/game-library/sd/Games/Another World"))
    cli.add_argument("--build")
    cli.add_argument("--crc")
    cli.add_argument("--manifest-sha")
    cli.add_argument("--output", type=Path)
    args = cli.parse_args()
    files, spec = fixture(args.package, args.game)
    blob = json.dumps(spec, indent=2).encode() + b"\n"
    manifest = args.package / "manifest.json"
    if args.action == "verify":
        manifest.write_bytes(blob)
        write_host_traffic(args.package)
        print(blob.decode(), digest(blob))
    elif not (args.output and re.fullmatch("[0-9A-F]{8}", args.build or "") and
              re.fullmatch("[0-9A-F]{8}", args.crc or "") and digest(blob) == args.manifest_sha and
              manifest.read_bytes() == blob):
        cli.error("run needs the granted build/CRC, verified manifest SHA, and a fresh output directory")
    else:
        run(files, spec, args.output, args.build, args.crc)
