"""Decode the foreground boundaries and independent CS counters of the two flips."""
from typing import NamedTuple

EDGE, RELEASE, VM_WAIT, READY, REBASED, SELECT_BEGIN, SELECT_END, REQUEST, ACCEPT, TIMER_BEGIN, TIMER_END, SHOW_BEGIN, SHOWN = range(1, 14)


class Point(NamedTuple):
    tag: int
    time: int
    arg: int
    selected: int
    reads: int
    writes: int
    pumps: int
    bands: int
    copies: int
    polygons: int


def delta(end, start):
    return (end - start + 2**31) % 2**32 - 2**31


def events(log):
    return [tuple(map(int, line.split()[2:])) for line in log.splitlines() if line.startswith("PRE F ")]


def signature(log):
    return [(n, slices, kind, v, h) for n, slices, kind, stamp, v, h in events(log)]


def split(log):
    frames = {n: (stamp, h) for n, _, _, stamp, _, h in events(log)}
    points = [Point(*map(int, s.split()[1:])) for s in log.splitlines() if s.startswith("OP ")]
    groups = {}
    for frame in (2483, 2485):
        seq = points[:next(i for i, p in enumerate(points) if p.tag == SHOWN) + 1]
        points = points[len(seq):]
        assert seq[0].arg == frames[frame - 1][0] and seq[-1].arg == frames[frame][0]
        sizes = [p.arg for p in seq if p.tag == REQUEST]
        assert sum(sizes) == frames[frame][1]
        tags = [EDGE, RELEASE, VM_WAIT, READY]
        if frame == 2483:
            assert sizes[:2] == [51200, 25600] and len(sizes) > 2
            tags += [REBASED, REQUEST, ACCEPT, REQUEST, ACCEPT]
            sizes = sizes[2:]
        else:
            assert sizes == [51200, 51200, 25600]
        tags += [SELECT_BEGIN, SELECT_END] + [REQUEST, ACCEPT] * len(sizes)
        tags += [TIMER_BEGIN, TIMER_END, SHOW_BEGIN, SHOWN]
        assert [p.tag for p in seq] == tags
        for a, b in zip(seq, seq[1:]):
            assert 0 <= delta(b.time, a.time) < 500000
            if b.tag == ACCEPT:
                assert 0 <= delta(b.arg, a.time) <= delta(b.time, a.time)
        groups[frame] = seq
    assert not points
    return groups


def breakdown(frame, seq):
    """Wall-clock components partition the interval. Other counters overlap."""
    by_tag = {p.tag: p for p in seq}
    first, last = seq[0], seq[-1]
    requests = [p for p in seq if p.tag == REQUEST]
    select = by_tag[SELECT_END]
    ready = by_tag[READY]
    timer, wake = by_tag[TIMER_BEGIN], by_tag[TIMER_END]
    show = by_tag[SHOW_BEGIN]
    main = requests[2] if frame == 2483 else requests[0]
    start = requests[0].time
    wall = dict(
        prior_tail=delta(by_tag[RELEASE].time, first.arg),
        vm=delta(by_tag[VM_WAIT].time, by_tag[RELEASE].time),
        front_page=delta(ready.time, by_tag[VM_WAIT].time),
        setup=delta(start, ready.time),
        load120=delta(select.time, start) if frame == 2483 else 0,
        diff=delta(main.time, select.time) if frame == 2483 else 0,
        send=delta(timer.time, main.time),
        timer=delta(wake.time, timer.time),
        drain=delta(show.time, wake.time),
        flip=delta(last.arg, show.time),
    )
    total = delta(last.arg, first.arg)
    assert sum(wall.values()) == total and 0 < total < 500000
    row = {"frame": frame, "total_us": total, **{k + "_us": v for k, v in wall.items()}}
    for field in Point._fields[4:]:
        row[field + "_us"] = delta(getattr(last, field), getattr(first, field))
    row.update(
        cs_low_us=round(delta(last.selected, first.selected) * 2 / 125, 3),
        payload_bytes=sum(p.arg for p in requests),
        prior_band_us=delta(by_tag[RELEASE].bands, first.bands),
        prior_write_us=delta(by_tag[RELEASE].writes, first.writes),
        vm_reads_us=delta(by_tag[VM_WAIT].reads, by_tag[RELEASE].reads),
        vm_writes_us=delta(by_tag[VM_WAIT].writes, by_tag[RELEASE].writes),
        diff_reads_us=delta(main.reads, select.reads) if frame == 2483 else 0,
        select_busy_us=delta(select.time, by_tag[SELECT_BEGIN].time),
        first120_cs_us=delta(select.arg, start) if frame == 2483 else 0,
        end_pixels_us=delta(show.arg, first.arg),
        show_after_pixels_us=delta(last.arg, show.arg),
        timer_slack_ms=delta(timer.arg, 0),
        accepted_calls_us=sum(delta(p.time, p.arg) for p in seq if p.tag == ACCEPT),
        retries_us=sum(delta(b.arg, a.time) for a, b in zip(seq, seq[1:]) if b.tag == ACCEPT),
        concurrent_band_us=delta(show.bands, requests[0].bands),
        concurrent_pump_us=delta(show.pumps, requests[0].pumps),
    )
    return row
