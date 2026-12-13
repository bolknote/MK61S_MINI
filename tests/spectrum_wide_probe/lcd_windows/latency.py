"""Age of the same dense frames at three points in the two-slot LCD queue."""
import struct

from resident import checksum

ORDER = (0, 1, 1, 0)
RECORD = struct.Struct("<4s38I")
TRACE_BYTES = RECORD.size * len(ORDER)
POINTS = ("first", "second", "last")


def decode(data, completed=4):
    if len(data) != TRACE_BYTES or not 1 <= completed <= 4 or any(data[completed * RECORD.size:]):
        raise ValueError("unexpected latency log size or next record")
    runs = []
    for i, policy in enumerate(ORDER[:completed]):
        raw = data[i*RECORD.size:(i+1)*RECORD.size]
        magic, slot, *fields, check = RECORD.unpack(raw)
        if magic != b"WBG3" or slot != i+1 or checksum(raw[:-4]) != check:
            raise ValueError("missing or corrupted Wide latency sample")
        frames, elapsed, switches, finished, samples, unmatched, errors = fields[:7]
        limit, two_old = fields[23:25]
        pairing, paired, count, *times = fields[27:]
        totals, maxima = times[:3], times[3:]
        if (not 595 <= frames <= 601 or abs(elapsed - frames * 20480) > frames * 410 or
                abs(switches - frames / 2) > 5 or finished != 1 or unmatched or errors or
                limit != 2 or not 0 < two_old <= samples or pairing != policy or
                bool(paired) != bool(policy) or paired > (count+1)//2 or
                not 0 < count <= samples <= count+1 or
                not 0 < totals[0] <= totals[1] <= totals[2] or
                not 0 < maxima[0] <= maxima[1] <= maxima[2] or
                any(not peak <= total <= peak*count for peak, total in zip(maxima, totals))):
            raise ValueError("incomplete or inconsistent Wide latency measurement")
        runs.append(dict(pairing=pairing, paired=paired, count=count, two_old=two_old,
                         totals_us=totals, maxima_us=maxima, mean_us=[x/count for x in totals]))
    return runs


def averages(runs, mode):
    group = [r for r in runs if r["pairing"] == mode]
    return [sum(r["totals_us"][i] for r in group)/sum(r["count"] for r in group)
            for i in range(len(POINTS))]


def qualifies(runs):
    return (tuple(r["pairing"] for r in runs) == ORDER and
            all(b <= a for a, b in zip(averages(runs, 0), averages(runs, 1))))
