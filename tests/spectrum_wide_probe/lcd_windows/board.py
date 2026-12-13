"""Verify the Wide package offline, or measure it on the already-installed resident."""
import argparse
from contextlib import ExitStack, closing
from functools import partial
import hashlib
import json
from pathlib import Path
import re
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = next(parent for parent in (*HERE.parents, Path.cwd(), *Path.cwd().parents)
            if (parent / "tests/spectrum_wide_probe/resident.py").is_file())
sys.path[:0] = [str(ROOT / "tests"), str(ROOT / "tests/spectrum_wide_probe"),
                str(ROOT / "dev/lib"), str(ROOT / "ports/picocalc")]
import hil_mk61_ai as hil
from capture import baseline, entries
from resident import PACKET_BYTES
from seal_picocalc import verify
from uf2 import validate
from window_metrics import ORDER, measure, qualifies_for_long

FOLDER = "/Programs/WDWN1201"
APP = FOLDER + "/ZXVIDEO.APP"
SNAP = FOLDER + "/RUN.SZX"
NAMES = ("ZXVIDEO.APP", "AY.S3M", "48.rom", "128-0.rom", "128-1.rom")
HOST_FILES = ("tests/hil_mk61_ai.py", "tests/spectrum_wide_probe/capture.py",
              "tests/spectrum_wide_probe/fixtures.py", "tests/spectrum_wide_probe/resident.py",
              "tests/spectrum_wide_probe/window_metrics.py")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def comparison(m):
    if "experiment" not in m:
        return ORDER, measure, qualifies_for_long
    if m["experiment"] == "dma-handoff":
        import handoff_metrics
        return handoff_metrics.ORDER, handoff_metrics.measure, handoff_metrics.qualifies_for_long
    if m["experiment"] == "third-group":
        from handoff_metrics import THIRD_ORDER, measure as handoff_measure, qualifies_for_long as handoff_gate
        return THIRD_ORDER, handoff_measure, partial(handoff_gate, order=THIRD_ORDER)
    if m["experiment"] == "irq-refill":
        from handoff_metrics import IRQ_ORDER, measure as handoff_measure, qualifies_for_long as handoff_gate
        return IRQ_ORDER, handoff_measure, partial(handoff_gate, order=IRQ_ORDER)
    if m["experiment"] == "frame-prefetch":
        from handoff_metrics import FRAME_ORDER, measure as handoff_measure, frame_qualifies
        return FRAME_ORDER, handoff_measure, frame_qualifies
    raise ValueError("unrecognized Wide experiment")


def verify_package(digest):
    raw = (HERE / "manifest.json").read_bytes()
    if sha256(raw) != digest:
        raise ValueError("manifest hash mismatch")
    m = json.loads(raw)
    expected = {"WDWN1201/" + n for n in NAMES} | {"SHORT.SZX", "LONG.SZX", "board.py", "diagnostic.patch"}
    if "experiment" in m:
        expected.update(("handoff.patch", "handoff_metrics.py"))
    if m.get("experiment") in ("third-group", "irq-refill", "frame-prefetch"):
        expected.add("third_group.patch")
    if m.get("experiment") in ("irq-refill", "frame-prefetch"):
        expected.update(("irq_refill.patch", "wide_dma_trace.hpp", "irq_metrics.py"))
    if m.get("experiment") == "frame-prefetch":
        from handoff_metrics import FRAME_APPS
        expected.add("CANDIDATE.APP")
        if m.get("latency"):
            from latency import IDLE_RECORD, ORDER as AGE_ORDER, TRACE_BYTES
            expected.update(("LATENCY.APP", "latency.py", "TRACE.BIN"))
            size = IDLE_RECORD.size*len(AGE_ORDER) if m["latency"] == "idle" else TRACE_BYTES
            if m["latency"] not in (True, "idle") or (HERE / "TRACE.BIN").read_bytes() != bytes(size):
                raise ValueError("latency log must be fresh")
        if (tuple(m["short_apps"]) != FRAME_APPS or m["long_app"] != "candidate" or
                m["sha256"]["CANDIDATE.APP"] == m["sha256"]["WDWN1201/ZXVIDEO.APP"]):
            raise ValueError("unexpected Wide APP comparison")
    elif "short_apps" in m or "long_app" in m or "latency" in m:
        raise ValueError("unexpected APP replacement")
    if m.get("experiment") == "irq-refill":
        if m.get("diagnostic_feeds") != [10, 10]:
            raise ValueError("unexpected reproduction sequence")
    elif "diagnostic_feeds" in m:
        raise ValueError("unexpected diagnostic sequence")
    if set(m["sha256"]) != expected:
        raise ValueError("wrong file list")
    for name in sorted(expected):
        if sha256((HERE / name).read_bytes()) != m["sha256"][name]:
            raise ValueError("changed package file " + name)
    if {name: sha256((ROOT / name).read_bytes()) for name in HOST_FILES} != m["host_sha256"]:
        raise ValueError("host measurement code differs from the prepared package")
    order, _, _ = comparison(m)
    if (m["uid"] != hil.UID or m["folder"] != FOLDER or tuple(m["short_feeds"]) != order or
            m["clocks_hz"] != [125000000, 72000000, 24000000] or m["spi_mode"] != 3 or
            (m["short_frames"], m["long_frames"], m["long_feed"]) != (600, 30000, order[1])):
        raise ValueError("wrong Wide package or test clocks")
    image = HERE.parent / "image/mk61s-picocalc-pico-h.bin"
    binary, uf2 = image.read_bytes(), image.with_suffix(".uf2").read_bytes()
    meta = json.loads((image.parent / "manifest.json").read_text())
    if (sha256(uf2) != m["uf2_sha256"] or sha256(binary) != m["bin_sha256"] or
            meta["build_id"].upper() != m["build"] or
            verify(binary, meta["firmware_integrity"]["footer_offset"])["crc32"].upper() != m["crc"]):
        raise ValueError("resident build, CRC, BIN or UF2 hash mismatch")
    validate(uf2, binary)
    return m


def identity(status, m, idle=False):
    expected = {"BUILD=" + m["build"], "FIRMWARE_CRC=valid", "EXPECTED=" + m["crc"],
                "ACTUAL=" + m["crc"], "USB_DISK=0"}
    if idle:
        expected.update(("UI=CALCULATOR", "SERVICE=CLOSED", "RUNTIME=NONE", "RUN=0"))
    if not expected <= set(status.split()):
        raise ValueError("unexpected resident or foreground state")


def select(port, feed):
    if f"LCD_WIDE_FEED={feed}".encode() not in port.command(f"display wide-feed{feed}"):
        raise ValueError("resident rejected window policy")


def wait_until(port, deadline):
    while time.monotonic() < deadline:
        port.pump(min(.15, max(.001, deadline - time.monotonic())))
        if b"SP STATE=PAUSED" in port.data:
            raise ValueError("guest paused during measurement")


def packet(port, trace_bytes=0):
    size = PACKET_BYTES + trace_bytes
    port.data.clear()
    port.send(b"\x07")
    data = port.wait(lambda b: b"WSP_BUSY" in b or
                     (b"WSP4" in b and len(b) >= b.index(b"WSP4") + size), 3)
    i = data.find(b"WSP4")
    return data[i:i + size] if i >= 0 else None


def back_to_calculator(port, m, *, verified=False):
    # A fresh, verified WSP4 is emitted only by this APP at the final marker.
    # Send F10 before requesting the much longer native status while audio
    # is live. An unverified packet or reconnected CDC needs an ownership check.
    if not verified:
        status = port.status()
        identity(status, m)
        words = set(status.split())
        verified = "RUNTIME=APP" in words and f"PATH=[{APP}]" in words
        if not verified and "RUNTIME=NONE" not in words:
            raise ValueError("another APP owns the foreground")
    if verified:
        port.send(b"\x1e\x90")
        time.sleep(.45)
    hil.leave_app(port)
    idle = port.status()
    identity(idle, m, idle=True)
    port.commands()
    return idle


def finish_record(ports, port, m, deadline, verified):
    # Only exit may be retried. Never replay a measured run after a CDC drop.
    for attempt in range(3):
        try:
            if attempt:
                hil.wait_usb_identity(8)
                port = ports.enter_context(closing(hil.Serial(deadline)))
            idle = back_to_calculator(port, m, verified=verified and not attempt)
            if attempt:
                hil.identity(port)
            return port, idle, attempt
        except (OSError, TimeoutError):
            port.close()
            if attempt == 2:
                raise


def run_one(port, m, feed, frames, name, out, *, finish=None, app=None):
    select(port, feed)
    status = port.status()
    identity(status, m, idle=True)
    base = baseline(status)
    irq = m.get("experiment") in ("irq-refill", "frame-prefetch")
    if irq:
        import irq_metrics
    trace_bytes = irq_metrics.TRACE_BYTES if irq else 0
    if irq or m.get("experiment") == "third-group":
        base["LCD_CHAIN_STALLS"] = int(re.search(r"\bLCD_CHAIN_STALLS=(\d+)\b", status)[1])
    for i in range(13):
        base[f"LCD_SPLIT{i}"] = int(re.search(rf"\bLCD_SPLIT{i}=(\d+)\b", status)[1])
    (out / (name + "-base.json")).write_text(json.dumps(base) + "\n")
    port.commands()
    port.send(f'run "{APP}"\r'.encode())
    port.send(b"\x1e")
    if app != "latency":
        time.sleep(2)
        status = port.status()
        identity(status, m)
        if not {"RUNTIME=APP", f"PATH=[{APP}]"} <= set(status.split()):
            raise ValueError("stock ZXVIDEO did not start")
        port.send(b"o")
        time.sleep(1.15)
        port.data.clear()
        port.send(b"\r")
    port.wait(lambda b: b"SP STATE=PLAYING" in b, 25)
    start = time.monotonic()
    duration = frames * .02048
    tolerance = max(1.0, duration * .02)
    wait_until(port, start + duration - tolerance)
    if packet(port, trace_bytes) is not None:
        raise ValueError("final marker arrived ahead of the guest timing window")
    wait_until(port, start + duration)
    record = packet(port, trace_bytes)
    while record is None and time.monotonic() < start + duration + tolerance:
        time.sleep(.08)
        record = packet(port, trace_bytes)
    elapsed = time.monotonic() - start
    if record is None or elapsed > duration + tolerance:
        raise ValueError("missing final marker within the guest timing window")
    record, trace = record[:PACKET_BYTES], record[PACKET_BYTES:]
    (out / (name + "-packet.bin")).write_bytes(record)
    if irq:
        (out / (name + "-irq.bin")).write_bytes(trace)
    _, measure_run, _ = comparison(m)
    stats = dict(feed=feed, guest_frames=frames)
    if app is not None:
        stats.update(app=app, app_sha256=m["sha256"][app_source(app)])
    try:
        if irq:
            stats.update(irq_metrics.inspect(trace, record, base, feed))
            if feed == 10:
                # Only the two unscored reproduction runs may have stops.
                measure_run = partial(measure_run, diagnose_stalls=True)
                stats["diagnostic"] = True
        stats.update(measure_run(record, base, build=int(m["build"], 16), feed=feed, frames=frames))
    except ValueError as exc:
        # Keep the second pair in the same SD session on a rejected short
        # measurement. A transport or timing failure still stops the series.
        if (not irq and m.get("experiment") != "third-group") or frames != 600:
            raise
        stats["rejection"] = str(exc)
    stats["final_marker_s"] = elapsed
    (out / (name + ".json")).write_text(json.dumps(stats, indent=2) + "\n")
    verified = "rejection" not in stats
    if finish is None:
        back_to_calculator(port, m, verified=verified)
    else:
        finish(name, verified)
    print(name, json.dumps(stats), flush=True)
    return stats


def app_source(app):
    return {"control": "WDWN1201/ZXVIDEO.APP", "candidate": "CANDIDATE.APP", "latency": "LATENCY.APP"}[app]


def run(m, port_name, out, seconds, allow_long):
    order, _, qualifies = comparison(m)
    compare_apps = m.get("experiment") == "frame-prefetch"
    restore = 8 if compare_apps else order[0]
    out.mkdir(parents=True, exist_ok=False)
    hil.PORT = port_name
    deadline = time.monotonic() + seconds
    hil.wait_usb_identity(10)
    owned = []
    with ExitStack() as ports:
        port = ports.enter_context(closing(hil.Serial(deadline)))
        status = port.status()
        identity(status, m, idle=True)
        port.commands()
        hil.identity(port)
        if compare_apps:
            if "POWER_MODE=SLEEP_USB" in status.split():
                port.send(b"\x1e")
                time.sleep(.8)
                status = port.status()
                identity(status, m, idle=True)
                port.commands()
            required = {"PANEL_INIT=1", "KBD=OK", "SD=OK", "SLEEP=0", "PSRAM=OK", "MODE=QPI",
                        "BYTES=8388608", "SYS_HZ=125000000", "LCD_WIDE_FEED=8"}
            if not required <= set(status.split()) or not re.search(r"\bSECTORS=[1-9]\d*", status):
                raise ValueError("Wide resident, SD or panel is not ready")

        def finish(name, verified):
            nonlocal port
            port, idle, reconnects = finish_record(ports, port, m, deadline, verified)
            # Keep post-marker audio transitions separate from in-run deltas.
            after = dict(cdc_reconnects=reconnects, m3_fallbacks=baseline(idle)["M3_FALLBACKS"])
            (out / (name + "-exit.json")).write_text(json.dumps(after) + "\n")

        def cleanup(p):
            back_to_calculator(p, m)
            p.command("fsput cancel")
            select(p, restore)
            if b"WDWN1201/" in entries(p, "/Programs"):
                p.command(f'rm -r "{FOLDER}"', 30)
            if b"WDWN1201/" in entries(p, "/Programs"):
                raise ValueError("temporary directory still exists")
            p.send(b"\x1e")
            final = p.status()
            identity(final, m, idle=True)
            if f"LCD_WIDE_FEED={restore}" not in final.split():
                raise ValueError("Wide selector was not restored")
            (out / "released.json").write_text(json.dumps(dict(cleanup=True, feed=restore, build=m["build"])) + "\n")

        def upload(path, source):
            receipt = hil.upload(port, path, source.read_bytes(), out / "upload-error.txt")
            if receipt["sha256"] != m["sha256"][source.relative_to(HERE).as_posix()]:
                raise ValueError("SD readback mismatch for " + path)

        # WSP4 is bound to the exact path of ZXVIDEO.APP. Change the
        # verified file only after F10, within our own temporary directory.
        active = "latency" if m.get("latency") else "control"

        def switch(app):
            nonlocal active
            if app != active:
                port.command(f'rm "{APP}"')
                upload(APP, HERE / app_source(app))
                active = app

        try:
            hil.create_owned(port, FOLDER, owned, out)
            for name in NAMES:
                source = app_source(active) if name == "ZXVIDEO.APP" else "WDWN1201/" + name
                upload(FOLDER + "/" + name, HERE / source)
            upload(SNAP, HERE / "SHORT.SZX")
            probes = [run_one(port, m, feed, 600, f"probe-{n}", out, finish=finish)
                      for n, feed in enumerate(m.get("diagnostic_feeds", ()), 1)]
            timely = True
            if active == "latency":
                import latency
                idle = m["latency"] == "idle"
                record = latency.IDLE_RECORD if idle else latency.RECORD
                trace = FOLDER + "/TRACE.BIN"
                upload(trace, HERE / "TRACE.BIN")
                previous = b""
                for n, feed in enumerate(order, 1):
                    probes.append(run_one(port, m, feed, 600, f"age-{n}", out, finish=finish, app=active))
                    data = hil.download(port, trace)
                    (out / "TRACE.BIN").write_bytes(data)
                    if not data.startswith(previous):
                        raise ValueError("previous latency records changed")
                    ages = latency.decode(data, n, idle=idle)
                    previous = data[:n*record.size]
                    print("Age", n, ages[-1], flush=True)
                timely = latency.qualifies(ages)
                (out / "latency.json").write_text(json.dumps(dict(timely=timely, runs=ages), indent=2) + "\n")
                port.command(f'rm "{trace}"')
            short = []
            for n, feed in enumerate(order, 1):
                if compare_apps:
                    switch(m["short_apps"][n-1])
                short.append(run_one(port, m, feed, 600, f"short-{n}", out, finish=finish,
                                     app=active if compare_apps else None))
            eligible = timely and all("rejection" not in stats for stats in probes + short) and qualifies(short)
            (out / "gate.json").write_text(json.dumps(dict(eligible=eligible, long_allowed=allow_long)) + "\n")
            if not (eligible and allow_long):
                return
            if deadline - time.monotonic() < 660:
                raise TimeoutError("remaining window cannot fit 30,000 frames and cleanup")
            if compare_apps:
                switch(m["long_app"])
            port.command(f'rm "{SNAP}"')
            upload(SNAP, HERE / "LONG.SZX")
            print("Short comparison PASS. Starting 30,000 guest frames.", flush=True)
            run_one(port, m, order[1], 30000, "long", out, finish=finish, app=active if compare_apps else None)
        finally:
            if owned:
                try:
                    cleanup(port)
                except (OSError, TimeoutError):
                    port.close()
                    hil.wait_usb_identity(8)
                    with closing(hil.Serial(deadline)) as recovered:
                        cleanup(recovered)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sha256", required=True, help="agreed SHA-256 of manifest.json")
    parser.add_argument("--port", help="use only in the allocated hardware window")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--seconds", type=int, default=960)
    parser.add_argument("--allow-long", action="store_true")
    a = parser.parse_args()
    m = verify_package(a.sha256)
    if a.port:
        if a.output is None or not 1 <= a.seconds <= 1080:
            parser.error("physical measurement needs an output directory and a bounded window")
        run(m, a.port, a.output, a.seconds, a.allow_long)
    else:
        print("Offline package, UF2 payload and firmware CRC PASS", m["build"], m["crc"])
