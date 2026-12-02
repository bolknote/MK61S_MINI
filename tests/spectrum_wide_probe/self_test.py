#!/usr/bin/env python3
"""Exercise the actual four-launch APP through the native resident ABI fixture."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from unittest.mock import Mock, patch
import zlib

import capture
from fixtures import FRAMES, ORDER, paging_table, snapshot
from report import RECORD, decode_trace, summarize
from resident import BANKS, COUNTERS, ERROR_COUNTERS, GRAM, MARKER, WORDS, checksum, verify_capture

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


def exercise(folder, packet):
    flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
    if os.getenv("MK61_TEST_SANITIZERS") == "1":
        flags.extend(["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
    cc = os.environ.get("CC", "clang")
    subprocess.run([cc, *flags, str(HERE / "trace_test.c"), "-o", str(folder / "trace_test")], check=True)
    subprocess.run([str(folder / "trace_test")], check=True)
    sources = [ROOT / s for s in SOURCES[1:] if not s.endswith(("/ui.c", ".S"))]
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
    empty = bytes(RECORD.size * len(ORDER))
    path.write_bytes(empty)

    def launch(expected, **env):
        out = subprocess.check_output([str(folder / "app"), str(folder)], env={**os.environ, **env})
        assert out.decode().strip() == "WIDE " + expected, out

    launch("fixture interrupted", WIDE_INTERRUPT="1")
    assert path.read_bytes() == empty
    for i in range(len(ORDER)):
        before = path.read_bytes()
        launch("trace saved")
        after = path.read_bytes()
        assert after[:i * RECORD.size] == before[:i * RECORD.size]
        assert len(decode_trace(after, i + 1)) == i + 1
        if i == 0:
            test_capture_slot(folder / "capture", packet, after)
    valid = path.read_bytes()
    runs = decode_trace(valid)
    assert all(r["read_us"] and r["capture_us"] for r in runs)
    assert set(summarize(runs)) == set(ORDER)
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
    must_fail(decode_trace, damaged)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="spectrum-wide-") as tmp:
        exercise(Path(tmp), test_packet())
    print("Wide A/B/B/A APP, 600 guest frames per run, first-strip accounting and WSP4 verification PASS")
