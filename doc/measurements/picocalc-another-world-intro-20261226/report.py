"""Recompute frame intervals from the PicoCalc's service timestamps (microseconds)."""

import argparse
import csv
from collections import Counter
import gzip
from itertools import groupby
from pathlib import Path

RUNS = 'ABBA'
FRAMES = 2614
LIMIT = 2000


def read_trace(path):
    with gzip.open(path, 'rt', encoding='ascii', newline='') as source:
        events = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(source)]
    if len(events) != FRAMES * len(RUNS):
        raise ValueError(f'{path} incomplete recording')
    runs = []
    for i, variant in enumerate(RUNS, 1):
        block = events[FRAMES * (i - 1):FRAMES * i]
        if sum(r['target'] for r in block) != 152160000:
            raise ValueError('unexpected script duration')
        for n, row in enumerate(block):
            if row['run'] != i or row['frame'] != n or row['target'] <= 0 or row['target'] % 20000:
                raise ValueError('unexpected frame ordering or duration')
            if n and row['due'] - block[n - 1]['due'] != row['target']:
                raise ValueError(f'game clock changed at {n}')
            if i > 1 and row['target'] != runs[0][n]['target']:
                raise ValueError(f'game duration changed at {n}')
            marker = next(key for key in ('show', 'last', 'wait', 'returned') if row[key] >= 0)
            row['marker'] = marker
            stamp = row[marker]
            begin = row['first'] if marker == 'last' else stamp
            # At 2450 and 2452 the VM can resume before the deferred
            # operation. The recorder closes that event on the next entry.
            end = row['returned']
            if n in (2450, 2452):
                end = max(end, block[n + 1]['ready'])
            if not 0 <= row['ready'] <= begin <= stamp <= end:
                raise ValueError(f'invalid timestamp at {n}')
            row['stamp'] = stamp
            row['begin'] = begin
            row['phase'] = stamp - row['due']
            if n:
                for field in ('stamp', 'begin'):
                    row[field + '_dt'] = row[field] - block[n - 1][field]
                    row[field + '_err'] = row[field + '_dt'] - row['target']
        runs.append(block)
    return runs


def summary(block):
    rows = block[1:]
    errors = [r['stamp_err'] for r in rows]
    return [
        sum(r['stamp_dt'] for r in rows),
        sum(abs(e) <= LIMIT for e in errors),
        sum(abs(r['begin_err']) <= LIMIT for r in rows),
        sum(abs(r['stamp_err']) <= LIMIT for r in rows if r['target'] == 40000),
        sum(e > LIMIT for e in errors),
        sum(e < -LIMIT for e in errors),
        sum(e > 15000 for e in errors),
        sum(abs(e) for e in errors),
        max(errors),
        sum(r['front'] + r['back'] for r in block),
    ]


def interval_summary(block, first, last):
    """Include the interval from first - 1 to first, count traffic on first..last."""
    if not 1 <= first <= last < len(block):
        raise ValueError('invalid interval endpoints')
    rows = block[first:last + 1]
    return [
        sum(r['target'] for r in rows),
        sum(r['stamp_dt'] for r in rows),
        sum(abs(r['stamp_err']) <= LIMIT for r in rows),
        sum(abs(r['begin_err']) <= LIMIT for r in rows),
        sum(abs(r['stamp_err']) for r in rows),
        sum(abs(r['begin_err']) for r in rows),
        max(r['phase'] for r in rows),
        sum(r['front'] + r['back'] for r in rows),
    ]


def export(path, runs):
    with path.open('w', encoding='utf-8', newline='') as f:
        out = csv.writer(f, lineterminator='\n')
        labels = ('A1', 'B1', 'B2', 'A2')
        columns = ('stamp_dt', 'begin_dt', 'phase', 'front', 'back', 'marker')
        out.writerow(['frame', 'target_us'] +
                     [name + '_' + col for col in columns for name in labels])
        for n in range(1, FRAMES):
            out.writerow([n, runs[0][n]['target']] +
                         [run[n][field] for field in columns for run in runs])


def display_gaps(runs):
    """Measure gaps between display updates, skipping waits and hidden writes.

    An endpoint is a page switch or the final visible write of a VM step.
    Record only pairs of consecutive endpoints in each run. A different
    update schedule in another run must leave a blank, not a spurious zero.
    """
    gaps = {}
    for i, block in enumerate(runs):
        previous = None
        for event in block:
            if event['marker'] not in ('show', 'last'):
                continue
            if previous is not None:
                key = (previous['frame'], event['frame'])
                duration = event['stamp'] - previous['stamp']
                if duration <= 0:
                    raise ValueError(f'nonmonotonic display update at {key}')
                gaps.setdefault(key, [None] * len(runs))[i] = duration
            previous = event
    for (start, end), durations in sorted(gaps.items()):
        target = runs[0][end]['due'] - runs[0][start]['due']
        yield [start, end, target, *durations]


def update_gaps(path, runs, threshold=None):
    """Optionally rank only gaps longer than planned in both B runs."""
    header = ['from', 'to', 'target_us', 'A1_us', 'B1_us', 'B2_us', 'A2_us']
    rows = list(display_gaps(runs))
    if threshold is not None:
        header.append('common_overrun_us')
        ranked = []
        for row in rows:
            target, b1, b2 = row[2], row[4], row[5]
            if b1 is None or b2 is None:
                continue
            excess = min(b1, b2) - target
            if excess > threshold:
                ranked.append([*row, excess])
        rows = sorted(ranked, key=lambda row: row[-1], reverse=True)
    with path.open('w', encoding='utf-8', newline='') as f:
        out = csv.writer(f, lineterminator='\n')
        out.writerow(header)
        out.writerows(rows)
    return len(rows)


def slow_intervals(runs, threshold):
    """Rank by the smaller of the two B overruns, largest first."""
    shared = [min(x['stamp_err'], y['stamp_err']) for x, y in zip(runs[1][1:], runs[2][1:])]
    return [i + 1 for i in sorted(range(len(shared)), key=shared.__getitem__, reverse=True)
            if shared[i] > threshold]


def phases(path, runs, threshold):
    """Partition each interval exactly once, even if a page flip was queued."""
    pairs = slow_intervals(runs, threshold)
    with path.open('w', encoding='utf-8', newline='') as f:
        out = csv.writer(f, lineterminator='\n')
        out.writerow(['frame', 'run', 'target_us', 'interval_us', 'prev_tail_us', 'to_ready_us',
                      'ready_to_begin_us', 'begin_to_stamp_us', 'overlap_us', 'wait_minus_begin_us',
                      'front_bytes', 'back_bytes', 'marker'])
        for n in pairs:
            for label, run in zip(('A1', 'B1', 'B2', 'A2'), runs):
                prev, cur = run[n - 1], run[n]
                # The VM can resume while the previous update is pending.
                # Only its work after the previous marker belongs here.
                start = max(prev['stamp'], prev['returned'])
                parts = (start - prev['stamp'], cur['ready'] - start,
                         cur['begin'] - cur['ready'], cur['stamp'] - cur['begin'])
                if min(parts) < 0 or sum(parts) != cur['stamp_dt']:
                    raise ValueError(f'invalid interval boundaries at {label} frame {n}')
                overlap = start - prev['returned']
                wait = cur['wait'] - cur['begin'] if cur['wait'] >= 0 else None
                out.writerow([n, label, cur['target'], cur['stamp_dt'], *parts, overlap, wait,
                              cur['front'], cur['back'], cur['marker']])
    return len(pairs)


def stalls(path, runs, threshold):
    """Show repeatable overruns in B, with phase relative to the script clock.

    For each run, dt - target = (ready - due) + (stamp - ready) - prev_phase.
    The second term includes waiting, so it isn't a measure of SPI busy time.
    """
    pairs = slow_intervals(runs, threshold)
    with path.open('w', encoding='utf-8', newline='') as f:
        out = csv.writer(f, lineterminator='\n')
        columns = ('prev_phase_us', 'ready_minus_due_us', 'ready_to_stamp_us',
                   'front_bytes', 'back_bytes', 'marker')
        out.writerow(['frame', 'target_us', 'A1_us', 'B1_us', 'B2_us', 'A2_us'] +
                     [name + '_' + col for name in ('B1', 'B2') for col in columns])
        for n in pairs:
            row = [n, runs[0][n]['target'], *(b[n]['stamp_dt'] for b in runs)]
            for block in runs[1:3]:
                current = block[n]
                phase = block[n - 1]['phase']
                ready = current['ready'] - current['due']
                display = current['stamp'] - current['ready']
                if current['stamp_err'] != ready + display - phase:
                    raise ValueError(f'phase mismatch at {n}')
                row.extend([phase, ready, display, current['front'], current['back'], current['marker']])
            out.writerow(row)
    return len(pairs)


def delays(path, runs, threshold):
    """Find continuous stretches where both B runs are late against the game clock."""
    b1, b2 = runs[1:3]
    common = [min(x['phase'], y['phase']) for x, y in zip(b1, b2)]
    segments = []
    for late, group in groupby(range(len(common)), lambda n: common[n] > LIMIT):
        if not late:
            continue
        frames = list(group)
        peak = max(frames, key=common.__getitem__)
        if common[peak] <= threshold:
            continue
        segments.append([frames[0], frames[-1], peak, common[peak],
                         b1[peak]['phase'], b2[peak]['phase'],
                         sum(b1[n]['target'] for n in frames),
                         sum(b1[n]['front'] + b1[n]['back'] for n in frames),
                         sum(b2[n]['front'] + b2[n]['back'] for n in frames)])
    segments.sort(key=lambda row: row[3], reverse=True)
    with path.open('w', encoding='utf-8', newline='') as f:
        out = csv.writer(f, lineterminator='\n')
        out.writerow(['first', 'last', 'peak_frame', 'common_peak_us', 'B1_phase_us',
                      'B2_phase_us', 'target_sum_us', 'B1_panel_bytes', 'B2_panel_bytes'])
        out.writerows(segments)
    return len(segments)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path)
    parser.add_argument('--csv', type=Path)
    parser.add_argument('--gaps', type=Path, help='CSV of intervals between consecutive display updates')
    parser.add_argument('--slow-gaps', type=Path, help='rank gaps exceeding the target in both B runs')
    parser.add_argument('--range', nargs=2, type=int, dest='section', metavar=('FIRST', 'LAST'))
    parser.add_argument('--stalls', type=Path, help='CSV of transitions slower than planned in both B runs')
    parser.add_argument('--phases', type=Path, help='CSV of interval components for the same transitions as --stalls')
    parser.add_argument('--delays', type=Path, help='CSV of consecutive late frames with a shared peak above the threshold')
    parser.add_argument('--threshold-us', type=int, default=15000, help='strict threshold for --slow-gaps, --stalls, --phases and --delays')
    args = parser.parse_args()
    if args.threshold_us < 0:
        parser.error('threshold must be nonnegative')
    runs = read_trace(args.trace)
    print('run elapsed_us final_hits first_hits hits_40ms late early late_over_15ms sum_abs_us max_over_us panel_bytes')
    for i, run in enumerate(runs):
        print(f'{RUNS[i]}{1 + i // 2}', *summary(run))
    if args.csv:
        export(args.csv, runs)
    if args.gaps:
        print('display_pairs', update_gaps(args.gaps, runs))
    if args.slow_gaps:
        print('repeatable_display_gaps', update_gaps(args.slow_gaps, runs, args.threshold_us))
    if args.stalls:
        print('repeatable_stalls', stalls(args.stalls, runs, args.threshold_us))
    if args.phases:
        print('repeatable_phases', phases(args.phases, runs, args.threshold_us))
    if args.delays:
        print('repeatable_delays', delays(args.delays, runs, args.threshold_us))
    print('target_us', Counter(r['target'] for r in runs[0][1:]))
    if args.section:
        lo, hi = args.section
        if not 1 <= lo <= hi < FRAMES:
            parser.error('the interval ending at frame n exists for 1 <= n <= 2613')
        frames = range(lo, hi + 1)
        print('range_run target_us elapsed_us final_hits first_hits sum_abs_us first_sum_abs_us peak_phase_us panel_bytes')
        for i, run in enumerate(runs):
            print(f'{RUNS[i]}{1 + i // 2}', *interval_summary(run, lo, hi))
    else:
        frames = sorted(range(1, FRAMES),
                        key=lambda n: min(runs[i][n]['stamp_err'] for i in (1, 2)), reverse=True)[:20]
    print('frame target_us A1_us B1_us B2_us A2_us B1_front_bytes B1_back_bytes B1_marker')
    for n in frames:
        b = runs[1][n]
        print(n, b['target'], *(r[n]['stamp_dt'] for r in runs), b['front'], b['back'], b['marker'])


if __name__ == '__main__':
    main()
