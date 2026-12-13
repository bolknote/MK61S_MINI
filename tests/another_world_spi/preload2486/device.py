"""Verify the paced visible writes locally, or run one approved 125/24 MHz window."""
import argparse
import importlib.util
import json
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location("aw85_device", HERE.parent / "preload2485/device.py")
prior = importlib.util.module_from_spec(loader)
loader.loader.exec_module(prior)
device, phases, sha = prior.device, prior.phases, prior.sha
root = Path(".build/aw2486/probe")
frames = (2452, 2453, *range(2472, 2495))
leads = [1, 5, 5, 5, 6, 4, 6, 5, 3, 3, 0, 0, 0, 0, 4, 3, 3, 0, 0, 4, 4, 2, 2]
calibrated_leads = [3, 8, 9, 8, 9, 8, 9, 7, 6, 5, 0, 0, 0, 0, 5, 5, 5, 0, 0, 7, 7, 5, 5]


def reference(mode, side):
    return (root / f"host-{mode}-{side}.txt").read_text()


def measure(log, variant, spec, host=False, *, path=(3, 1), expected_leads=None):
    if not host:
        device.check_ack(log, spec["apps"][device.PROBE])
    assert "PRE FIRST 4FC268F0" in log.splitlines() and f"PRE PATH {path[0]} {path[1]}" in log.splitlines()
    assert re.search(rf"(?m)^PRE BOOT {int(variant == 'B')} 1 1 1 125000000 24000000 1 \d+$", log)
    end = re.search(r"(?m)^PRE END 3 25 128000 (\d+) (\d+) 0 5CE7BC6F$", log)
    assert end and "4294967295" not in end.groups()
    sig = phases.signature(log)
    assert tuple(s[0] for s in sig) == frames and all(s[1] == 2 for s in sig)
    layouts = [i for i in (0, 1) if sig == phases.signature(reference("A", i))]
    assert len(layouts) == 1, (sig, layouts)
    pace = [tuple(map(int, line.split()[1:])) for line in log.splitlines() if line.startswith("PACE ")]
    assert tuple(r[0] for r in pace) == frames[2:]
    expected = (leads, calibrated_leads) if spec.get("calibrated") else ([0] * len(leads), leads)
    assert [r[1] for r in pace] == (expected_leads or expected[int(variant == "B")])
    row = dict(variant=variant, layout=layouts[0], moves=path[0], pcm_underruns=(int(end[2]) - int(end[1])) % 2**32)
    previous = None
    for n, _, kind, stamp, visible, _ in phases.events(log):
        assert kind == (2 if visible else 1)
        if previous and n == previous[0] + 1:
            interval = (stamp - previous[1]) % 2**32
            assert 0 < interval < 1_000_000
            row[f"to_{n}_us"] = interval
        if n >= 2472:
            _, lead, wait, after, cs = pace[n - 2472]
            assert visible or not lead
            assert wait < 1_000_000 and after < 1_000_000
            if n > 2472 and not host:
                active = (cs - previous[2]) % 2**32 * 2 / 125
                assert 0 < active <= interval + 3, (n, active, interval)
        else:
            cs = None
        previous = n, stamp, cs
    return row


def main():
    global root
    if not __debug__:
        raise RuntimeError("run with assertions")
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("verify", "run"))
    cli.add_argument("--calibrated", action="store_true")
    cli.add_argument("--sha")
    args = cli.parse_args()
    if args.calibrated:
        root = root.with_name("calibrated")
    fw, binary = prior.resident(Path(".build/aw2485"), True)
    assert fw == ["415FC519", "32FEFDF0"]
    files = {**phases.files, device.PROBE: root / "arm" / device.PROBE}
    scripts = [HERE / "build.py", HERE / "device.py", HERE.parent / "preload2485/build.py"]
    scripts += [Path(m.__file__) for m in (prior, phases, device, device.board, device.hil)]
    scripts.append(prior.PHASES / "timeline.py")
    spec = dict(uid=device.hil.UID, seconds=720, series=device.ORDER, clocks=[125000000, 24000000],
                firmware=fw, bin_sha256=binary, frames=frames,
                experiment="3 moves with early prefixes. A waits to start visible writes. B leads by up to 6 ms.",
                config_name=device.CFG, config={v: device.digest(v.encode()) for v in "AB"},
                files={n: dict(sha256=sha(p), bytes=p.stat().st_size) for n, p in files.items()},
                apps={n: device.app_identity(files[n]) for n in (device.PROBE, device.RETAIL)},
                scripts={str(p.relative_to(Path.cwd())): sha(p) for p in scripts},
                traces={p.name: sha(p) for p in sorted(root.glob("host-*.txt"))})
    if args.calibrated:
        spec.update(calibrated=True, experiment="3 moves with early prefixes. A leads by up to 6 ms. "
                    "B estimates post-wait latency from bytes and rectangle count, capped at 9 ms.")
    assert 41353 <= spec["apps"][device.PROBE]["memory"] <= 41356
    for mode in "AB":
        for side in (0, 1):
            row = measure(reference(mode, side), mode, spec, host=True)
            assert row["layout"] == side and not row["pcm_underruns"]
    blob = (json.dumps(spec, indent=2) + "\n").encode()
    manifest = root / f"manifest-{fw[0]}.json"
    if args.action == "verify":
        manifest.write_bytes(blob)
        print("PASS", fw, device.digest(blob), spec["files"])
    else:
        assert args.sha == device.digest(blob) and manifest.read_bytes() == blob
        prior.ready(fw)
        device.measure = measure
        device.run(files, spec, root / ("board-" + fw[0]), *fw)


if __name__ == "__main__":
    main()
