"""Read an AWTUNE device transcript and break down the end of the flashes."""
import argparse
from pathlib import Path
import re


def delta(later, earlier):
    return ((later - earlier + (1 << 31)) & 0xffffffff) - (1 << 31)


def read(log):
    if "EXIT END 0 0 0" not in log or "APP_FLOW_RESULT=0" not in log:
        raise ValueError("incomplete board run or observer/PCM failure")
    config = re.findall(r"^TUNE SET (\d+) (\d+) ([01])$", log, re.M)
    if len(config) != 1:
        raise ValueError("missing lead configuration")
    leads = tuple(map(int, config[0]))
    rows = {}
    for kind in ("F", "X"):
        records = [tuple(map(int, line.split()[2:])) for line in log.splitlines() if line.startswith(f"TUNE {kind} ")]
        if [r[0] for r in records] != list(range(2449, 2454)) or any(len(r) != 5 for r in records):
            raise ValueError(f"incomplete {kind} trace")
        for frame, *values in records:
            rows.setdefault(frame, []).extend(values)
    for frame, (deadline, released, ready, wait, wait_done, submit, first, last) in rows.items():
        # The clock and PIO edge capture have independent ~1 us quantization.
        # The deferred black frame can complete after the VM proceeds to 2451.
        if delta(ready, released) < 0 or delta(wait_done, wait) < 0 or delta(first, submit) < -2 or delta(last, first) < -2:
            raise ValueError(f"inconsistent measurement for frame {frame}")
    return leads, rows


def show(log):
    (a, b, gram), rows = read(log)
    print(f"2452 lead {a} ms, 2453 lead {b} ms, spare rows {bool(gram)}")
    print("frame  VM_us  prepare_us  wait_us  submit_to_CS_us  CS_span_us  late_us  interval_us")
    prev = None
    for frame, (deadline, released, ready, wait, done, submit, first, last) in rows.items():
        interval = "-" if prev is None else str(delta(last, prev))
        print(frame, delta(ready,released), delta(wait,ready), delta(done,wait),
              delta(first,submit), delta(last,first), delta(last,deadline), interval)
        prev = last
    # The pump can perform audio/keyboard/prefetch work here. The full window
    # is only an upper bound on the VM work that could be moved earlier.
    upper = min(delta(rows[2452][4],rows[2452][3]), delta(rows[2453][2],rows[2453][1]))
    print(f"Possible VM overlap inside 2452 wait, upper bound: {max(0,upper)} us")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("transcripts", nargs="+", type=Path)
    for path in cli.parse_args().transcripts:
        print(path.name)
        show(path.read_text())
