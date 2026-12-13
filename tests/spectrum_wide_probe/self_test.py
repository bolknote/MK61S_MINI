#!/usr/bin/env python3
"""Exercise the actual four-launch APP through the native resident ABI fixture."""
from contextlib import ExitStack, closing
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from unittest.mock import Mock, call, patch
import zlib

import capture
from fixtures import FRAMES, ORDER, dense_snapshot, paging_table, snapshot
from prepare import idle_source
from report import RECORD, V1_FIELDS, V1_RECORD, decode_trace, summarize
from resident import BANKS, COUNTERS, ERROR_COUNTERS, GRAM, MARKER, WORDS, checksum, verify_capture
from window_metrics import measure, qualifies_for_long
from lcd_windows import board, handoff_metrics, irq_metrics, latency

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT))
from tools.apps.spectrum.build_spectrum_app import SOURCES


def must_fail(check, *args):
    try:
        check(*args)
    except ValueError:
        return
    raise AssertionError("invalid input was accepted")

def fixture_digest(data):
    # Pin guest bytes, independently of the zlib version on the build host.
    h = hashlib.sha256(data[:8])
    at = 8
    while at < len(data):
        tag, size = struct.unpack_from("<4sI", data, at)
        body = data[at + 8:at + 8 + size]
        h.update(tag + (body[:3] + zlib.decompress(body[3:]) if tag == b"RAMP" else body))
        at += 8 + size
    assert at == len(data)
    return h.hexdigest()


def test_packet():
    base = dict.fromkeys((*COUNTERS.values(), *ERROR_COUNTERS.values()), 0)
    packet = bytearray(376)
    words = dict(magic=int.from_bytes(b"WSP4", "little"), build=0x445C5E9F, sys_hz=125000000,
                 lcd_hz=24000000, feed=7, strips=1500, crc=0x34129171, queued=1380,
                 mode3_bytes=29184000, chain_bytes=29184000, frame_gaps=149, frame_us=1000000,
                 close_us=80000, strip_gaps=1350, strip_us=970000, prefilled=1400,
                 m3_audio=1, m3_blocks=2700, m3_us=4100)
    struct.pack_into("<39I", packet, 0, *(words.get(k, 0) for k in WORDS))
    struct.pack_into("<16I", packet, 208, *(BANKS[0][-6:] + BANKS[1][:8] + MARKER))
    for i, row in enumerate(GRAM):
        struct.pack_into(">16H", packet, 273 + 33 * i, *row)
    struct.pack_into("<I", packet, 372, checksum(packet[:-4]))
    assert verify_capture(packet, base)["m3_blocks"] == 2700
    must_fail(verify_capture, packet[:-1], base)
    for offset in (4, 12, 208, 273, 4 * WORDS.index("late"), 4 * WORDS.index("m3_audio")):
        damaged = bytearray(packet)
        damaged[offset] ^= 1
        struct.pack_into("<I", damaged, 372, checksum(damaged[:-4]))
        must_fail(verify_capture, damaged, base)
    return bytes(packet)


def test_window_metrics(packet):
    base = dict.fromkeys((*COUNTERS.values(), *ERROR_COUNTERS.values()), 0)
    split = (1350, 0, 2700, 4050, 5400, 6750, 8100, 1000, 1200, 1300, 1500, 740, 27000)
    for i in range(len(split)):
        base[f"LCD_SPLIT{i}"] = 0xffffff00  # Timing counters can wrap during a run.

    def sample(feed, frames=600, continued=None, proof=None, m3_blocks=None, window_total=None,
               measure_run=measure):
        data = bytearray(packet)
        struct.pack_into("<I", data, 4 * WORDS.index("feed"), feed)
        if m3_blocks is not None:
            struct.pack_into("<I", data, 4 * WORDS.index("m3_blocks"), m3_blocks)
        values = list(split)
        if continued is not None:
            values[11] = continued
        if window_total is not None:
            values[12] = window_total
        for i, value in enumerate(values):
            struct.pack_into("<I", data, (39 + i) * 4, (base[f"LCD_SPLIT{i}"] + value) & 0xffffffff)
        data[371] = (feed == 8) if proof is None else proof
        struct.pack_into("<I", data, 372, checksum(data[:-4]))
        return measure_run(data, base, build=0x445C5E9F, feed=feed, frames=frames)

    a = sample(7)
    b = sample(8, continued=1250)
    assert a["phases"]["lcd_window_us"] == 3 and b["continued"] == 1250
    assert sample(8, 30000, m3_blocks=120000)["guest_frames"] == 30000
    must_fail(lambda: sample(8, 30000))
    must_fail(lambda: sample(8, proof=0))
    must_fail(lambda: sample(7, proof=1))
    must_fail(lambda: sample(7, continued=751))
    must_fail(lambda: sample(8, window_total=26999))
    assert not qualifies_for_long([a, b, b, a])
    faster = dict(b, interstrip_us=a["interstrip_us"] - 50, strip_equivalent_fps=a["strip_equivalent_fps"] + 0.1)
    assert qualifies_for_long([a, faster, faster, a])
    assert not qualifies_for_long([a, faster, b, a])
    assert not qualifies_for_long([a, faster, a, faster])

    def handoff(feed, proof, continued=1330, frames=600, blocks=None):
        return sample(feed, frames=frames, continued=continued, proof=proof, m3_blocks=blocks,
                      measure_run=handoff_metrics.measure)

    control, trial = handoff(8, 1), handoff(9, 3)
    assert control["dma_adoptions"] == 0 and trial["dma_adoptions"] == split[9]
    assert handoff(9, 3, frames=30000, blocks=120000)["guest_frames"] == 30000
    for feed, flags in ((8, 3), (9, 0), (9, 1), (9, 2)):
        must_fail(lambda: handoff(feed, flags))
    must_fail(lambda: handoff(9, 3, continued=100))
    must_fail(lambda: handoff(9, 3, frames=30000, blocks=2400))
    fast = dict(trial, interstrip_us=control["interstrip_us"] - 50,
                strip_equivalent_fps=control["strip_equivalent_fps"] + 0.1)
    assert handoff_metrics.qualifies_for_long([control, fast, fast, control])
    for change in (dict(interstrip_us=control["interstrip_us"]), dict(dma_adoptions=0),
                   dict(strip_equivalent_fps=control["strip_equivalent_fps"])):
        assert not handoff_metrics.qualifies_for_long([control, fast, dict(fast, **change), control])

    must_fail(lambda: handoff(10, 7))
    base["LCD_CHAIN_STALLS"] = 0
    triple = handoff(10, 7)
    assert triple["dma_adoptions"] == split[9] and triple["dma_restarts"] == 0
    assert handoff(10, 7, frames=30000, blocks=120000)["guest_frames"] == 30000
    must_fail(lambda: handoff(10, 3))
    control = handoff(8, 1)
    triple.update(interstrip_us=control["interstrip_us"] - 30,
                  strip_equivalent_fps=control["strip_equivalent_fps"] + 0.1)
    paired = [control, triple, triple, control]
    assert handoff_metrics.qualifies_for_long(paired, handoff_metrics.THIRD_ORDER)
    for i in range(4):
        failed = paired.copy()
        failed[i] = dict(failed[i], dma_restarts=1)
        assert not handoff_metrics.qualifies_for_long(failed, handoff_metrics.THIRD_ORDER)
    # One late restart, even if the early counter is still zero, must reject
    # both a candidate and a control. This case also exercises counter wrap.
    base["LCD_CHAIN_STALLS"] = 0xffffffff
    must_fail(lambda: handoff(10, 7))
    must_fail(lambda: handoff(8, 1))

    base["LCD_CHAIN_STALLS"] = 0
    refill = handoff(11, 15)
    must_fail(lambda: handoff(11, 7))
    assert handoff(11, 15, frames=30000, blocks=120000)["guest_frames"] == 30000
    def trace(feed, rendered=0):
        blob = bytearray(irq_metrics.TRACE_BYTES)
        struct.pack_into("<4s3I", blob, 0, b"WDQ1", 15000, rendered, 51 if rendered else 0)
        struct.pack_into("<I", blob, len(blob)-4, checksum(blob[:-4]))
        return irq_metrics.inspect(blob, packet, base, feed)

    must_fail(trace, 11)
    must_fail(trace, 8, 1)
    trial = dict(refill, **trace(11, 12500))
    trial.update(interstrip_us=control["interstrip_us"] - 30,
                 strip_equivalent_fps=control["strip_equivalent_fps"] + 0.1)
    control.update(trace(8))
    paired = [control, trial, trial, control]
    gate = handoff_metrics.qualifies_for_long
    assert gate(paired, handoff_metrics.IRQ_ORDER)
    for i in range(4):
        for key in ("dma_restarts", "irq_nulls", "early_stalls", "irq_verified", "irq_rendered"):
            failed = paired.copy()
            failed[i] = dict(failed[i], **{key: not failed[i][key]})
            assert not gate(failed, handoff_metrics.IRQ_ORDER)

    a = dict(trial, app="control", interframe_us=9200, strip_equivalent_fps=12.8)
    b = dict(trial, app="candidate", interframe_us=6500, strip_equivalent_fps=13.2)
    paired = [a, b, b, dict(a, interframe_us=8000, strip_equivalent_fps=13.0)]
    gate = handoff_metrics.frame_qualifies
    assert gate(paired) and not gate(paired[:-1])
    for i in range(4):
        for key in ("dma_restarts", "irq_nulls", "irq_restarts", "early_stalls", "irq_verified",
                    "irq_rendered", "dma_adoptions", "app", "guest_frames", "feed"):
            failed = paired.copy()
            failed[i] = dict(failed[i], **{key: not failed[i][key]})
            assert not gate(failed)
        failed = paired.copy()
        failed[i] = dict(failed[i], rejection="CRC")
        assert not gate(failed)
    for i in (1, 2):
        for key in ("interframe_us", "strip_equivalent_fps"):
            failed = paired.copy()
            failed[i] = dict(failed[i], **{key: paired[3][key]})
            assert not gate(failed)


def test_irq_trace(packet):
    base = {"LCD_CHAIN_STALLS": 0xffffffff, "LCD_WIDE_EARLY_STALLS": 0xffffffff}
    blob = bytearray(irq_metrics.TRACE_BYTES)
    struct.pack_into("<4s6I", blob, 0, b"WDQ1", 15000, 0, 0, 1, 1, 0)
    struct.pack_into("<I", blob, 28 + 6*4, 1)
    struct.pack_into("<6I", blob, 92, 0xfffffff0, 6, 250, 3, 3, 400)
    def parse(data):
        struct.pack_into("<I", data, len(data)-4, checksum(data[:-4]))
        return irq_metrics.inspect(data, packet, base, 10)
    result = parse(blob)
    assert result["stop_sites"] == {"m3": 1}
    assert result["stop_events"] == [dict(at_us=0xfffffff0, site="m3", scope_us=250,
                                           audio="engine", group=4, restart_us=400)]
    for offset in (0, 16, 20, 24, 28, 96, 104, 108):
        damaged = bytearray(blob)
        damaged[offset] ^= 0x80
        must_fail(parse, damaged)
    must_fail(irq_metrics.inspect, blob[:-1], packet, base, 10)
    blob[-1] ^= 1
    must_fail(irq_metrics.inspect, blob, packet, base, 10)


def test_post_marker_exit():
    m = dict(build="1234ABCD", crc="DEADBEEF")
    status = "BUILD=1234ABCD EXPECTED=DEADBEEF ACTUAL=DEADBEEF FIRMWARE_CRC=valid USB_DISK=0"
    idle = status + " RUNTIME=NONE SERVICE=CLOSED UI=CALCULATOR RUN=0"
    app = status + " RUNTIME=APP PATH=[" + board.APP + "]"
    with patch.object(board, "time"), patch.object(board, "hil") as hil, ExitStack() as ports:
        clean = Mock()
        clean.status.return_value = idle
        assert board.finish_record(ports, clean, m, 30, True) == (clean, idle, 0)
        assert clean.method_calls[0] == call.send(b"\x1e\x90")
        clean.status.assert_called_once()

        # A saved report was followed by two disconnects, one while the
        # APP was still running and one while returning to the browser.
        first = ports.enter_context(closing(Mock()))
        first.send.side_effect = OSError("CDC disconnected")
        second, third = Mock(), Mock()
        second.status.return_value = app
        second.send.side_effect = OSError("CDC disconnected")
        third.status.side_effect = [status + " RUNTIME=NONE SERVICE=BROWSER", idle]
        hil.Serial.side_effect = [second, third]
        assert board.finish_record(ports, first, m, 30, True) == (third, idle, 2)
        first.close.assert_called_once()
        second.close.assert_called_once()
        assert second.method_calls[0] == call.status()
        second.send.assert_called_once_with(b"\x1e\x90")
        third.send.assert_not_called()
        assert hil.wait_usb_identity.call_count == 2
        hil.identity.assert_called_once_with(third)

        # Neither an unverified response nor a reconnect authorizes F10
        # in another APP.
        foreign = Mock()
        foreign.status.return_value = app.replace(board.APP, "/Programs/OTHER.APP")
        must_fail(board.finish_record, ports, foreign, m, 30, False)
        foreign.send.assert_not_called()
    third.close.assert_called_once()


def test_app_comparison(folder):
    # The resident samples one fixed pathname. Verify both transitions, the
    # re-upload for the long run, and the final idle selector independently.
    payloads = {board.app_source("candidate"): b"B", "SHORT.SZX": b"short", "LONG.SZX": b"long"}
    for name in board.NAMES:
        payloads["WDWN1201/" + name] = name.encode()
    (folder / "WDWN1201").mkdir()
    for name, data in payloads.items():
        (folder / name).write_bytes(data)
    m = dict(experiment="frame-prefetch", short_apps=handoff_metrics.FRAME_APPS, long_app="candidate",
             build="1234ABCD", crc="DEADBEEF", sha256={k: board.sha256(v) for k, v in payloads.items()})
    idle = ("BUILD=1234ABCD EXPECTED=DEADBEEF ACTUAL=DEADBEEF FIRMWARE_CRC=valid USB_DISK=0 "
            "RUNTIME=NONE SERVICE=CLOSED UI=CALCULATOR RUN=0 LCD_WIDE_FEED=8 "
            "PANEL_INIT=1 KBD=OK SD=OK SLEEP=0 PSRAM=OK MODE=QPI BYTES=8388608 SYS_HZ=125000000 SECTORS=1")
    for stop in (False, True):
        uploaded, launches = {}, []

        def upload(port, path, data, fault):
            uploaded[path] = data
            return {"sha256": board.sha256(data)}

        def run_one(port, manifest, feed, frames, name, out, *, finish, app):
            assert feed == 11 and uploaded[board.APP] == payloads[board.app_source(app)]
            assert uploaded[board.SNAP] == (b"short" if frames == 600 else b"long")
            launches.append((app, frames))
            return dict(app=app, feed=feed, guest_frames=frames, irq_verified=True, irq_rendered=1,
                        dma_adoptions=1, dma_restarts=int(stop and name == "short-4"), early_stalls=0,
                        irq_nulls=0, irq_restarts=0, interframe_us=6 if app == "candidate" else 9,
                        strip_equivalent_fps=13 if app == "candidate" else 12)

        out = folder / ("stop" if stop else "pass")
        with patch.dict(sys.modules, handoff_metrics=handoff_metrics), patch.object(board, "HERE", folder), \
                patch.object(board, "hil") as hil, patch.object(board, "run_one", run_one), \
                patch.object(board, "select") as select, patch.object(board, "entries", side_effect=[{b"WDWN1201/"}, set()]):
            port = hil.Serial.return_value
            port.status.return_value = idle
            hil.upload.side_effect = upload
            hil.create_owned.side_effect = lambda p, path, owned, output: owned.append(path)
            with patch.object(board, "print", create=True):
                board.run(m, "mock", out, 970, True)
            select.assert_called_once_with(port, 8)
            port.close.assert_called_once()
            assert json.loads((out / "released.json").read_text())["cleanup"]
        expected = [(a, 600) for a in handoff_metrics.FRAME_APPS]
        assert launches == expected + ([] if stop else [("candidate", 30000)])


def test_bank_recordings():
    # Both actual experiments passed the timing checks. In each, a tie with
    # the faster control ruled out a long run despite an improved mean FPS.
    for suffix in ("", "-tail"):
        path = ROOT / "doc/measurements" / f"picocalc-spectrum-wide-bank{suffix}-20261213.json"
        report = json.loads(path.read_text())
        ages = latency.decode(bytes.fromhex(report["wbg4_hex"]), idle=True)
        assert ages == report["latency_runs"] and latency.qualifies(ages)
        rows = report["runs"]
        assert len(rows) == 8 and not report["long_run"] and not report["strict_short_gate"]
        for row in rows:
            packet = bytes.fromhex(row["wsp4_hex"])
            base = row["baseline"]
            metrics = handoff_metrics.measure(packet, base, build=int(report["build"], 16), feed=11, frames=600)
            metrics.update(irq_metrics.inspect(bytes.fromhex(row["wdq1_hex"]), packet, base, 11))
            assert all(row[k] == v for k, v in metrics.items())
            assert row["strict_pass"] and not row["stop_events"]
        assert [row["app"] for row in rows[4:]] == list(handoff_metrics.FRAME_APPS)
        assert report["short_fps_gain_percent"] > 0 and not handoff_metrics.frame_qualifies(rows[4:])


def test_capture_slot(output, packet, trace):
    output.mkdir()
    port = Mock(data=bytearray())
    base = {key: 0 for key in (*COUNTERS.values(), *ERROR_COUNTERS.values())}
    del base["PSRAM_ERRORS"], base["LCD_COLOR_FRAMES"]
    port.status.return_value = ("RUNTIME=NONE LCD_WIDE_FEED=7\nPSRAM=OK ERRORS=0\n" +
                                " ".join(f"{key}={value}" for key, value in base.items()))
    replies = iter((b"SP STATE=PLAYING", b"WSP_BUSY", packet, b"WIDE trace saved"))

    def reply(predicate, timeout):
        data = next(replies)
        assert predicate(data)
        return data

    port.wait.side_effect = reply
    with patch.object(capture, "time") as clock, patch.object(capture.hil, "leave_app"), \
            patch.object(capture.hil, "download", return_value=trace):
        clock.monotonic.side_effect = (0, 14)
        result = capture.run_slot(port, output, 1)
    assert result["m3_max_us"] == 4100 and (output / "TRACE.BIN").read_bytes() == trace
    assert [c.args[0] for c in port.send.call_args_list][-3:] == [b"\x07", b"\x07", b"\x1e\x90"]


def exercise(folder, packet, compare_bank_age=False, compare_pair=False, compare_idle=False):
    flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
    if os.getenv("MK61_TEST_SANITIZERS") == "1":
        flags.extend(["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
    if compare_pair:
        flags.append("-DSPECTRUM_WIDE_COMPARE_PAIR")
        if compare_idle:
            flags.append("-DSPECTRUM_WIDE_COMPARE_IDLE")
    elif compare_bank_age:
        flags.append("-DSPECTRUM_WIDE_COMPARE_BANK_AGE")
    cc = os.environ.get("CC", "clang")
    subprocess.run([cc, *flags, str(HERE / "trace_test.c"), "-o", str(folder / "trace_test")], check=True)
    subprocess.run([str(folder / "trace_test")], check=True)
    sources = [ROOT / s for s in SOURCES[1:] if not s.endswith(("/ui.c", ".S"))]
    if compare_idle:
        candidate = idle_source(folder)
        flags.extend(["-I" + str(folder), "-I" + str((ROOT / SOURCES[0]).parent)])
        # Also exercise a flip during the DMA, writes, FLASH and failed fences
        # in the uninstrumented APP with the video-only service fixture.
        subprocess.run([cc, *flags, f'-DSPECTRUM_APP_MAIN_SOURCE="{candidate.name}"',
                        "-I" + str(ROOT / "sdk/portable/include"), "-I" + str(ROOT / "code"),
                        str(ROOT / "tests/spectrum_app_self_test.c"), *map(str, sources),
                        "-o", str(folder / "candidate")], check=True)
        subprocess.run([str(folder / "candidate"), "--video-only"], check=True)
    subprocess.run([cc, *flags, "-DSPECTRUM_APP_PROFILE=3", "-DZ80_NO_WAIT_STATES", "-DSPECTRUM_WIDE_PROBE_HOST",
                    '-DSPECTRUM_APP_MAIN_SOURCE="spectrum_wide_probe/app.c"', "-I" + str(ROOT / "sdk/portable/include"),
                    "-I" + str(ROOT / "code"), str(ROOT / "tests/spectrum_app_self_test.c"), *map(str, sources),
                    "-o", str(folder / "app")], check=True)
    for name in ("48.rom", "128-0.rom", "128-1.rom"):
        shutil.copyfile(ROOT / "third_party/spectrum-rom" / name, folder / name)
    for alternate, name, switches, digest in (
            (False, "REPEAT", 300, "0b651c91fc77bd1075b5dec2497957585413d84060a1ab4a3b56b0b7abe8218a"),
            (True, "ALTERN", 599, "74422854cca10a83e6b70f02d961354d070ad8d613e486b0a1d0e5ced6aa8923")):
        table = paging_table(alternate)
        assert len(table) == FRAMES and sum(a != b for a, b in zip(table, table[1:])) == switches
        data = snapshot(alternate)
        assert fixture_digest(data) == digest
        (folder / (name + ".SZX")).write_bytes(data)
    path = folder / "TRACE.BIN"
    record = (latency.IDLE_RECORD if compare_idle else latency.RECORD) if compare_pair else RECORD
    empty = bytes(record.size * len(ORDER))
    if compare_pair:
        (folder / "RUN.SZX").write_bytes(dense_snapshot(FRAMES))
    path.write_bytes(empty)

    def launch(expected, **env):
        out = subprocess.check_output([str(folder / "app"), str(folder)], env={**os.environ, **env})
        assert out.decode().strip() == "WIDE " + expected, out

    launch("fixture interrupted", WIDE_INTERRUPT="1")
    assert path.read_bytes() == empty
    ay_control = None
    for i in range(len(ORDER)):
        before = path.read_bytes()
        launch("trace saved")
        after = path.read_bytes()
        size = record.size
        assert after[:i * size] == before[:i * size]
        if compare_pair:
            samples = latency.decode(after, i+1, idle=compare_idle)
        else:
            assert len(decode_trace(after, i + 1, compare_bank_age)) == i + 1
        if compare_bank_age or compare_pair:
            events = (folder / "ay-events.txt").read_bytes()
            assert len(events.splitlines()) == 1210
            if ay_control is None:
                ay_control = events
            assert events == ay_control
            panel = (folder / "panel.idx4").read_bytes()
            pixels = panel[8*160:312*160]
            stride = 32 * 160
            assert tuple(zlib.crc32(pixels[i:i+stride]) for i in range(0, len(pixels), stride)) == BANKS[1][:8] + MARKER
        if i == 0 and not compare_pair:
            test_capture_slot(folder / "capture", packet, after)
    valid = path.read_bytes()
    if compare_pair:
        assert samples[0] == samples[3] and samples[1] == samples[2]
        assert latency.qualifies(samples) and not latency.qualifies(samples[:-1])
        for i in range(3):
            bad = [dict(s, totals_us=s["totals_us"].copy()) for s in samples]
            bad[1]["totals_us"][i] += 100000000
            assert not latency.qualifies(bad)
        if compare_idle:
            assert samples[1]["staged"] >= samples[1]["reused"] > 0
            bad = [dict(s) for s in samples]
            bad[2]["mean_after_bank_us"] = bad[0]["mean_after_bank_us"]
            assert not latency.qualifies(bad)
            must_fail(latency.decode, valid)
        def verify(raw, n=4):
            return latency.decode(raw, n, idle=compare_idle)
        must_fail(verify, valid[:-1])
        must_fail(verify, valid, 3)
        damaged = bytearray(valid)
        damaged[-2] ^= 1
        must_fail(verify, damaged)
        launch("four runs recorded")
        return samples
    runs = decode_trace(valid, compare_bank_age=compare_bank_age)
    assert all(r["capture_us"] for r in runs)
    if compare_bank_age:
        assert all(r["two_frame_samples"] > 0 for r in runs if r["bank_age_limit"] == 2)
        assert runs[0] == runs[3] and runs[1] == runs[2]
        assert len(summarize(runs, True)) == 2
    else:
        assert all(r["read_us"] for r in runs)
        assert set(summarize(runs)) == set(ORDER)
        old_trace = bytearray()
        for i, run in enumerate(runs, 1):
            raw = V1_RECORD.pack(b"WBG1", i, *(run[k] for k in V1_FIELDS), 0)
            old_trace += raw[:-4] + struct.pack("<I", checksum(raw[:-4]))
        assert decode_trace(old_trace) == [{k: run[k] for k in V1_FIELDS} for run in runs]
        must_fail(decode_trace, old_trace, 4, True)
    launch("four runs recorded")
    assert path.read_bytes() == valid
    for bad in (valid[:-1], valid[RECORD.size:2 * RECORD.size] + valid[RECORD.size:],
                bytes(RECORD.size) + valid[RECORD.size:]):
        must_fail(decode_trace, bad)
        path.write_bytes(bad)
        launch("missing TRACE.BIN" if len(bad) != len(valid) else "invalid trace record")
        assert path.read_bytes() == bad
    # Distinguish an accounting error from a damaged wire checksum.
    damaged = bytearray(valid)
    damaged[8 + 4 * 3] ^= 1  # finished
    struct.pack_into("<I", damaged, RECORD.size - 4, checksum(damaged[:RECORD.size - 4]))
    must_fail(decode_trace, damaged, len(ORDER), compare_bank_age)
    path.write_bytes(valid)
    return runs


if __name__ == "__main__":
    for frames, expected in ((600, "4f3dc0f0c0e0f76000271b8c8ac64e18a1a6c4339206ac975e94690c91ad3028"),
                             (30000, "f617c1d84a7d42a7da89702e175b3be208902fde622a040bc7246f27746b1098")):
        assert fixture_digest(dense_snapshot(frames)) == expected
    packet = test_packet()
    test_window_metrics(packet)
    test_irq_trace(packet)
    test_post_marker_exit()
    test_bank_recordings()
    with tempfile.TemporaryDirectory(prefix="spectrum-wide-apps-") as tmp:
        test_app_comparison(Path(tmp))
    for compare, paired, idle in ((False, False, False), (True, False, False),
                                  (False, True, False), (False, True, True)):
        with tempfile.TemporaryDirectory(prefix="spectrum-wide-") as tmp:
            exercise(Path(tmp), packet, compare, paired, idle)
    print("Wide bank cadence and retention, LCD window comparison, GRAM pixels, AY events and WSP4 verification PASS")
