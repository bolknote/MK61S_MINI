"""Verify the six device transcripts and compare controller timestamps in microseconds."""
import argparse
from pathlib import Path
import re


def records(log, label, count):
    pattern = r"^EXIT " + label + (r" (\d+)" * count) + "$"
    return [tuple(map(int, row)) for row in re.findall(pattern, log, re.M)]


def signed_us(start, finish):
    return ((finish - start + 0x80000000) & 0xffffffff) - 0x80000000


def parse(log, mode, host=False):
    log = log.replace("\r", "")
    if "EXIT FAIL" in log or "EXIT FIRST 4FC268F0" not in log:
        raise ValueError("wrong initial state")
    profile = records(log, "MODE", 4)
    if len(profile) != 1 or profile[0][:3] != (mode, 125000000, 24000000):
        raise ValueError("wrong A/B mode or clocks")
    end = records(log, "END", 3)
    if len(end) != 1 or end[0][0] == 0xffffffff or end[0][0] != end[0][1] or end[0][2]:
        raise ValueError("PCM or CS timestamp failed")
    frames = records(log, "F", 5)
    expected_events = [(n, 2, 1 if n <= 2451 else 2) for n in range(2449, 2454)]
    if [frame[:3] for frame in frames] != expected_events:
        raise ValueError(f"wrong DOS cadence or event: {frames}")
    work = records(log, "WORK", 5)
    if len(work) != 1 or bool(work[0][0]) != bool(mode):
        raise ValueError("candidate did not exercise the scheduled black frame")
    if [frame[4] for frame in frames] != [0, 0, 128000, 4664, 27976]:
        raise ValueError("unexpected LCD submission geometry")
    intervals = [signed_us(a[3], b[3]) for a, b in zip(frames, frames[1:])]
    if not host and (max(intervals) > 1000000 or min(intervals) <= 0 or "APP_FLOW_RESULT=0" not in log):
        raise ValueError("incomplete run")
    return profile[0][3], intervals, frames


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("logs", nargs=6, type=Path, help="A/B/B/A/A/B device transcripts")
    backgrounds = set()
    for path, mode in zip(cli.parse_args().logs, (0, 1, 1, 0, 0, 1)):
        log = path.read_text()
        background, intervals, frames = parse(log, mode)
        backgrounds.add(background)
        hits = sum(38000 <= dt <= 42000 for dt in intervals)
        schedule, vm_wait, present, first_rect, last_accept = records(log, "WORK", 5)[0]
        black, next_image = frames[1][3], frames[2][3]
        print(f"{path.name} 2449–2453 {intervals} ({hits}/4 on time)")
        print("  2451, relative to black latch (us):",
              f"VM wait {signed_us(black, vm_wait)}, present {signed_us(black, present)},",
              f"first submission {signed_us(black, first_rect)}, last accepted {signed_us(black, last_accept)},",
              f"displayed {signed_us(black, next_image)}")
        if schedule:
            print(f"  black scheduled {signed_us(schedule, black)} us before its latch")
    if len(backgrounds) != 1:
        raise ValueError("allocation layout changed between runs")
