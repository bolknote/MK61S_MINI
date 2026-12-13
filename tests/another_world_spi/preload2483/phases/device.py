"""Run the 125/24 MHz operation trace only for the approved package and resident."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import time

from timeline import breakdown, events, signature, split

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("preload82", HERE.parents[1] / "preload2482/device.py")
device = importlib.util.module_from_spec(loader)
loader.loader.exec_module(device)
root = Path(".build/aw2483-phases")
game = Path(".build/game-library/sd/Games/Another World")
files = {device.PROBE: root / "arm" / device.PROBE, device.RETAIL: game / "ANOTHER.APP",
         "AWPS82.BIN": game / "AWSTORM.BIN", "AWPE82.BIN": game / "AWEXIT.BIN"}
sha = device.hil.sha
firmware = Path(".build/wide-window-qualified-20261202")
scripts = [HERE / name for name in ("build.py", "device.py", "profile.h", "timeline.py")]
scripts.extend(Path(m.__file__) for m in (device, device.board, device.hil))


def check_firmware():
    info = json.loads((firmware / "image/manifest.json").read_text())
    assert info["build_id"].upper() == "6E5BD82E" and info["firmware_integrity"]["crc32"].upper() == "DFA2C8C0"
    assert sha(firmware / "image/mk61s-picocalc-pico-h.bin") == info["bin_sha256"]
    for name in ("loadable_app_api.h", "loadable_app_services.h"):
        assert sha(firmware / "source/code" / name) == sha(Path("code") / name)
    for name in ("native_app.cpp", "hardware.cpp"):
        source = (firmware / "source/ports/picocalc" / name).read_text()
        assert "MK61_COLOR_PAGE_SPARE" in source and "MK61_COLOR_PAGE_REBASE" in source
    return info["bin_sha256"]


def qualified_memory(status):
    line = next((s for s in status.splitlines() if s.startswith("PSRAM=")), "")
    fields = dict(token.split("=", 1) for token in line.split() if "=" in token)
    expected = {"PSRAM": "OK", "MODE": "QPI", "QPI_FALLBACKS": "0", "ERRORS": "0",
                "BYTES": "8388608", "SPI_HZ": "16666666", "TAIL_TIMEOUTS": "0"}
    return all(fields.get(k) == v for k, v in expected.items())


def ready(spec):
    hil = device.hil
    hil.PORT = device.uid_port()
    hil.wait_usb_identity(5)
    port = hil.Serial(time.monotonic() + 20)
    try:
        counts = []
        for _ in range(2):
            status = port.status()
            hil.readiness(status, *spec["firmware"])
            if not qualified_memory(status):
                raise ValueError("the reference requires PSRAM in QPI mode")
            assert "PANEL_INIT=1" in status and "SYS_HZ=125000000" in status
            counts.append(re.findall(r"\bI2C_(?:ABORTS|TIMEOUTS)=\d+", status))
            time.sleep(.3)
        assert len(counts[0]) == 2 and counts[0] == counts[1]
        print(hil.UID, hil.PORT, "QPI, keyboard, LCD and SD ready", flush=True)
    finally:
        port.close()


def measure(log, variant, spec, host=False):
    if not host:
        device.check_ack(log, spec["apps"][device.PROBE])
    assert "PRE FIRST 4FC268F0" in log.splitlines() and "PRE PATH 1 0" in log.splitlines()
    assert re.search(rf"(?m)^PRE BOOT {int(variant == 'B')} 1 1 1 125000000 24000000 1 \d+$", log)
    end = re.search(r"(?m)^PRE END 3 25 128000 (\d+) (\d+) 0 14824B77$", log)
    assert end and "4294967295" not in end.groups()
    raw = re.search(r"(?m)^RAW (\d+) (\d+)$", log)
    assert raw and int(raw[1]) == (10 if variant == "B" else 0)
    assert re.search(r"(?m)^SNAP 2482 ", log)
    layouts = [i for i in (0, 1) if signature(log) == signature((root / f"host-{variant}-{i}.txt").read_text())]
    assert len(layouts) == 1
    row = dict(variant=variant, layout=layouts[0], pcm_underruns=(int(end[2]) - int(end[1])) % 2**32,
               direct_reads=int(raw[1]), direct_us=int(raw[2]))
    previous = None
    for n, _, _, stamp, _, _ in events(log):
        if previous and n == previous[0] + 1:
            row[f"to_{n}_us"] = (stamp - previous[1]) % 2**32
        previous = n, stamp
    for n, seq in split(log).items():
        result = breakdown(n, seq)
        assert result["total_us"] == row[f"to_{n}_us"]
        row[f"cs_low_{n}_us"] = result["cs_low_us"]
    return row


def main():
    if not __debug__:
        raise RuntimeError("validation requires Python assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("verify", "run"))
    cli.add_argument("--sha")
    args = cli.parse_args()
    spec = dict(uid=device.hil.UID, seconds=720, series=device.ORDER, clocks=[125000000, 24000000],
                psram="QPI 16666666 Hz with no fallback",
                firmware=["6E5BD82E", "DFA2C8C0"], bin_sha256=check_firmware(),
                experiment="A packed, B direct strips. Profile 2482->2483 and 2484->2485 with SM0/SM1.",
                config_name=device.CFG, config={v: device.digest(v.encode()) for v in "AB"},
                files={n: dict(sha256=sha(p), bytes=p.stat().st_size) for n, p in files.items()},
                apps={n: device.app_identity(files[n]) for n in (device.PROBE, device.RETAIL)},
                scripts={str(p.relative_to(Path.cwd())): sha(p) for p in scripts})
    assert 41353 <= spec["apps"][device.PROBE]["memory"] <= 41356
    for mode in "AB":
        for layout in (0, 1):
            log = (root / f"host-{mode}-{layout}.txt").read_text()
            assert measure(log, mode, spec, host=True)["layout"] == layout
    blob = (json.dumps(spec, indent=2) + "\n").encode()
    manifest = root / "manifest.json"
    if args.action == "verify":
        manifest.write_bytes(blob)
        print("PASS", device.digest(blob), spec["files"])
    else:
        assert args.sha == device.digest(blob) and manifest.read_bytes() == blob
        ready(spec)
        device.measure = measure
        device.run(files, spec, root / ("qpi-" + spec["firmware"][0]), *spec["firmware"])


if __name__ == "__main__":
    main()
