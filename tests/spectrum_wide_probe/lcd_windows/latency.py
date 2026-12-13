"""Age of the same dense frames at three points in the two-slot LCD queue."""
import struct

from resident import checksum

ORDER = (0, 1, 1, 0)
RECORD = struct.Struct("<4s38I")
TRACE_BYTES = RECORD.size * len(ORDER)
IDLE_RECORD = struct.Struct("<4s43I")
POINTS = ("first", "second", "last")


def decode(data, completed=4, *, idle=False):
    record = IDLE_RECORD if idle else RECORD
    if len(data) != record.size*len(ORDER) or not 1 <= completed <= 4 or any(data[completed * record.size:]):
        raise ValueError("unexpected latency log size or next record")
    runs = []
    for i, policy in enumerate(ORDER[:completed]):
        raw = data[i*record.size:(i+1)*record.size]
        magic, slot, *fields, check = record.unpack(raw)
        if magic != (b"WBG4" if idle else b"WBG3") or slot != i+1 or checksum(raw[:-4]) != check:
            raise ValueError("missing or corrupted Wide latency sample")
        frames, elapsed, switches, finished, samples, unmatched, errors = fields[:7]
        limit, two_old = fields[23:25]
        pairing, paired, count, *times = fields[27:36]
        totals, maxima = times[:3], times[3:]
        if (not 595 <= frames <= 601 or abs(elapsed - frames * 20480) > frames * 410 or
                abs(switches - frames / 2) > 5 or finished != 1 or unmatched or errors or
                limit != 2 or not 0 < two_old <= samples or pairing != (1 if idle else policy) or
                bool(paired) != bool(pairing) or paired > (count+1)//2 or
                not 0 < count <= samples <= count+1 or
                not 0 < totals[0] <= totals[1] <= totals[2] or
                not 0 < maxima[0] <= maxima[1] <= maxima[2] or
                any(not peak <= total <= peak*count for peak, total in zip(maxima, totals))):
            raise ValueError("incomplete or inconsistent Wide latency measurement")
        runs.append(dict(pairing=pairing, paired=paired, count=count, two_old=two_old,
                         totals_us=totals, maxima_us=maxima, mean_us=[x/count for x in totals]))
        if idle:
            enabled, staged, reused, waits, after = fields[36:]
            total, bank = fields[11:13]
            if (enabled != policy or not 0 < waits <= samples or not 0 < bank < total or
                    not 0 < after <= total-bank or reused > staged or staged > frames or
                    bool(staged) != bool(enabled) or bool(reused) != bool(enabled)):
                raise ValueError("missing or inconsistent Wide bank timing")
            runs[-1].update(idle=enabled, staged=staged, reused=reused, waits=waits, samples=samples,
                            bank_us=bank, after_bank_us=after, mean_bank_us=bank/samples,
                            mean_after_bank_us=after/waits)
    return runs


def averages(runs, mode):
    group = [r for r in runs if r.get("idle", r["pairing"]) == mode]
    return [sum(r["totals_us"][i] for r in group)/sum(r["count"] for r in group)
            for i in range(len(POINTS))]


def qualifies(runs):
    if tuple(r.get("idle", r["pairing"]) for r in runs) != ORDER:
        return False
    if any("idle" in r for r in runs):
        if not all("idle" in r for r in runs):
            return False
        a, b, c, d = (r["mean_after_bank_us"] for r in runs)
        if max(b, c) >= min(a, d):
            return False
    return all(b <= a for a, b in zip(averages(runs, 0), averages(runs, 1)))
